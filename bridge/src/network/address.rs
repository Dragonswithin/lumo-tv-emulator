// SPDX-License-Identifier: GPL-2.0-or-later
//! Pure destination checks for the relay. The supervisor owns Internet
//! consent, snapshot freshness and the separate home grant for each client.
//! Never issue a query without consent or reuse a decision after a change.
use std::io::{self, ErrorKind};
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr};

// IANA special-purpose registries linked in study/network.md. Even globally
// reachable anycast services in these registries stay out of the relay.
// Only RFC 1918 and unique-local space can be enabled by the home switch.
pub const HOME_V4: &[(Ipv4Addr, u8)] = &[
    (Ipv4Addr::new(10, 0, 0, 0), 8),
    (Ipv4Addr::new(172, 16, 0, 0), 12),
    (Ipv4Addr::new(192, 168, 0, 0), 16),
];
pub const BLOCK_V4: &[(Ipv4Addr, u8)] = &[
    (Ipv4Addr::UNSPECIFIED, 8),
    (Ipv4Addr::new(100, 64, 0, 0), 10),
    (Ipv4Addr::new(127, 0, 0, 0), 8),
    (Ipv4Addr::new(169, 254, 0, 0), 16),
    (Ipv4Addr::new(192, 0, 0, 0), 24),
    (Ipv4Addr::new(192, 0, 2, 0), 24),
    (Ipv4Addr::new(192, 31, 196, 0), 24),
    (Ipv4Addr::new(192, 52, 193, 0), 24),
    (Ipv4Addr::new(192, 88, 99, 0), 24),
    (Ipv4Addr::new(192, 175, 48, 0), 24),
    (Ipv4Addr::new(198, 18, 0, 0), 15),
    (Ipv4Addr::new(198, 51, 100, 0), 24),
    (Ipv4Addr::new(203, 0, 113, 0), 24),
    (Ipv4Addr::new(224, 0, 0, 0), 3), // multicast, reserved and limited broadcast
];

const fn v6(a: u16, b: u16, c: u16) -> Ipv6Addr {
    Ipv6Addr::new(a, b, c, 0, 0, 0, 0, 0)
}

pub const HOME_V6: &[(Ipv6Addr, u8)] = &[(v6(0xfc00, 0, 0), 7)];
pub const BLOCK_V6: &[(Ipv6Addr, u8)] = &[
    // Outside 2000::/3 and fc00::/7. Includes mapped and compatible IPv4,
    // both standard NAT64 ranges, link-local, site-local and multicast.
    (Ipv6Addr::UNSPECIFIED, 3),
    (v6(0x4000, 0, 0), 2),
    (v6(0x8000, 0, 0), 2),
    (v6(0xc000, 0, 0), 3),
    (v6(0xe000, 0, 0), 4),
    (v6(0xf000, 0, 0), 5),
    (v6(0xf800, 0, 0), 6),
    (v6(0xfe00, 0, 0), 7),
    // Special assignments within global unicast, including Teredo and 6to4.
    (v6(0x2001, 0, 0), 23),
    (v6(0x2001, 0xdb8, 0), 32),
    (v6(0x2002, 0, 0), 16),
    (v6(0x2620, 0x004f, 0x8000), 48),
    (v6(0x3fff, 0, 0), 20),
];

fn in_networks<A: Copy + Into<IpAddr>>(addr: IpAddr, networks: &[(A, u8)]) -> bool {
    networks.iter().any(|&(base, prefix)| {
        let common = match (addr, base.into()) {
            (IpAddr::V4(a), IpAddr::V4(b)) => (a.to_bits() ^ b.to_bits()).leading_zeros(),
            (IpAddr::V6(a), IpAddr::V6(b)) => (a.to_bits() ^ b.to_bits()).leading_zeros(),
            _ => return false,
        };
        common >= u32::from(prefix)
    })
}

fn special(addr: IpAddr) -> bool {
    match addr {
        IpAddr::V4(_) => in_networks(addr, BLOCK_V4),
        IpAddr::V6(ip) => {
            // ISATAP can embed an IPv4 endpoint under an ordinary prefix.
            let s = ip.segments();
            in_networks(addr, BLOCK_V6) || (matches!(s[4], 0 | 0x0200) && s[5] == 0x5efe)
        }
    }
}

#[derive(Clone, Debug)]
pub struct Routes {
    forbidden: Vec<IpAddr>,
    connected: Vec<(IpAddr, u8)>,
    defaults: [bool; 2],
}

#[derive(PartialEq)]
enum Scope {
    Public,
    Home,
}

impl Routes {
    /// Supply every TV alias and all directly connected networks from one
    /// fresh snapshot. A prefix may accompany either a host or its network.
    /// The caller must withhold service on incomplete dumps, route changes
    /// or unaccounted translation prefixes specific to the local network.
    /// Supply default route availability as [IPv4, IPv6] from the same
    /// snapshot. Suppress the whole family when the default is missing.
    pub fn new(
        own: &[IpAddr],
        connected: &[(IpAddr, u8)],
        defaults: [bool; 2],
    ) -> io::Result<Self> {
        if own
            .iter()
            .chain(connected.iter().map(|(addr, _)| addr))
            .any(|a| {
                a.is_unspecified()
                    || a.is_multicast()
                    || *a == Ipv4Addr::BROADCAST
                    || matches!(a, IpAddr::V6(ip) if ip.to_ipv4_mapped().is_some())
            })
        {
            return Err(ErrorKind::InvalidData.into());
        }
        let mut forbidden = own.to_vec();
        for &(addr, prefix) in connected {
            // Use the TV network service's minimum prefix lengths. Never
            // accept a default route as a directly connected home network.
            match addr {
                IpAddr::V4(ip) if (8..=32).contains(&prefix) => {
                    if prefix < 31 {
                        let mask = u32::MAX << (32 - prefix);
                        let network = ip.to_bits() & mask;
                        forbidden.push(Ipv4Addr::from_bits(network).into());
                        forbidden.push(Ipv4Addr::from_bits(network | !mask).into());
                    }
                }
                IpAddr::V6(ip) if (32..=128).contains(&prefix) => {
                    if prefix < 127 {
                        // Subnet-router anycast has all host bits zero.
                        let network = ip.to_bits() & (u128::MAX << (128 - prefix));
                        forbidden.push(Ipv6Addr::from_bits(network).into());
                    }
                }
                _ => return Err(ErrorKind::InvalidData.into()),
            }
        }
        if !own.iter().any(|&a| {
            !special(a) && in_networks(a, connected) && !forbidden[own.len()..].contains(&a)
        }) {
            return Err(ErrorKind::InvalidData.into());
        }
        forbidden.sort_unstable();
        forbidden.dedup();
        Ok(Self {
            forbidden,
            connected: connected.to_vec(),
            defaults,
        })
    }

    /// Deny these hosts to both firewall identities, before any home grant.
    pub fn forbidden_hosts(&self) -> &[IpAddr] {
        &self.forbidden
    }

    pub(super) fn connected(&self) -> &[(IpAddr, u8)] {
        &self.connected
    }

    pub(super) fn families(&self) -> [bool; 2] {
        self.defaults
    }

    pub(super) fn resolver(&self, server: IpAddr) -> bool {
        self.scope(server, true).is_ok()
            && (self.reachable(server) || in_networks(server, &self.connected))
    }

    fn scope(&self, addr: IpAddr, home: bool) -> io::Result<Scope> {
        if special(addr) || self.forbidden.contains(&addr) {
            return Err(ErrorKind::PermissionDenied.into());
        }
        if in_networks(addr, &self.connected)
            || in_networks(addr, HOME_V4)
            || in_networks(addr, HOME_V6)
        {
            return home
                .then_some(Scope::Home)
                .ok_or(ErrorKind::PermissionDenied.into());
        }
        Ok(Scope::Public)
    }

    fn reachable(&self, addr: IpAddr) -> bool {
        self.defaults[usize::from(addr.is_ipv6())]
    }

    pub fn check(&self, addr: IpAddr, home: bool) -> bool {
        self.scope(addr, home).is_ok() && self.reachable(addr)
    }

    /// Require one permitted scope for the entire A and AAAA answer set.
    /// Only then filter by routes. Keep resolver order for numeric retries
    /// without another lookup.
    pub fn choose(&self, answers: &[IpAddr], home: bool) -> io::Result<Vec<IpAddr>> {
        let (&first, rest) = answers.split_first().ok_or(ErrorKind::InvalidInput)?;
        let scope = self.scope(first, home)?;
        for &addr in rest {
            if self.scope(addr, home)? != scope {
                return Err(ErrorKind::PermissionDenied.into());
            }
        }
        let mut choices = Vec::new();
        for &addr in answers {
            if self.reachable(addr) && !choices.contains(&addr) {
                choices.push(addr);
            }
        }
        if choices.is_empty() {
            return Err(ErrorKind::NetworkUnreachable.into());
        }
        Ok(choices)
    }
}

/// The resolver must send the exact absolute DNS name without search
/// suffixes. Numeric destinations use the separate binary address path.
pub fn valid_name(name: &str) -> bool {
    let Some((_, last)) = name.rsplit_once('.') else {
        return false;
    };
    name.len() <= 253
        && last.as_bytes().first().is_some_and(u8::is_ascii_alphabetic)
        && !["local", "localhost", "localdomain", "onion"]
            .iter()
            .any(|s| last.eq_ignore_ascii_case(s))
        && name.split('.').all(|label| {
            (1..=63).contains(&label.len())
                && !label.starts_with('-')
                && !label.ends_with('-')
                && label
                    .bytes()
                    .all(|ch| ch.is_ascii_alphanumeric() || ch == b'-')
        })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn ip(s: &str) -> IpAddr {
        s.parse().unwrap()
    }

    fn routes() -> Routes {
        with_defaults([true, true])
    }

    fn with_defaults(defaults: [bool; 2]) -> Routes {
        Routes::new(
            &[
                ip("10.2.3.4"),
                ip("8.9.10.83"),
                ip("2606:4700:1234::7"),
                ip("1.2.3.4"),
            ],
            &[
                (ip("10.2.3.0"), 24),
                (ip("8.9.10.83"), 26),
                (ip("2606:4700:1234::"), 64),
            ],
            defaults,
        )
        .unwrap()
    }

    #[test]
    fn home_does_not_include_the_tv_or_subnet_endpoints() {
        let routes = routes();
        for name in [
            "10.2.3.4",
            "1.2.3.4",
            "8.9.10.83",
            "8.9.10.64",
            "8.9.10.127",
            "2606:4700:1234::",
            "2606:4700:1234::7",
            "10.2.3.0",
            "10.2.3.255",
        ] {
            assert!(routes.forbidden_hosts().contains(&ip(name)), "{name}");
            assert!(!routes.check(ip(name), true), "{name}");
        }
        for name in [
            "10.5.6.7",
            "172.31.0.2",
            "192.168.0.4",
            "fd12::9",
            "8.9.10.126",
            "2606:4700:1234::8",
        ] {
            assert!(!routes.check(ip(name), false), "{name}");
            assert!(routes.check(ip(name), true), "{name}");
        }
        for name in ["8.9.10.128", "172.32.0.1", "2606:4700:1234:1::7"] {
            assert!(routes.check(ip(name), false), "{name}");
        }
    }

    #[test]
    fn reject_special_and_translated_destinations_even_at_home() {
        let routes = routes();
        for name in [
            "0.0.0.1",
            "127.5.6.7",
            "100.127.255.255",
            "169.254.1.1",
            "192.0.0.9",
            "192.31.196.1",
            "192.52.193.1",
            "192.175.48.1",
            "192.88.99.2",
            "198.19.1.1",
            "198.51.100.1",
            "203.0.113.1",
            "224.0.0.1",
            "255.255.255.255",
            "::",
            "::1",
            "::8.8.8.8",
            "::ffff:10.2.3.4",
            "64:ff9b::808:808",
            "64:ff9b:1::1",
            "2001::1",
            "2001:1ff::1",
            "2001:db8::1",
            "2002:808:808::1",
            "2620:4f:8000::1",
            "2606:4700::5efe:808:808",
            "3fff:fff::1",
            "5f00::1",
            "fe80::1",
            "fec0::1",
            "ff02::1",
        ] {
            assert!(!routes.check(ip(name), true), "{name}");
        }
    }

    #[test]
    fn refuse_mixed_or_rebound_answers() {
        let routes = routes();
        let public = ip("1.1.1.1");
        let home = ip("10.2.3.8");
        let tv = ip("1.2.3.4");
        assert_eq!(
            routes
                .choose(&[public, ip("2606:4700:4700::1111")], false)
                .unwrap(),
            [public, ip("2606:4700:4700::1111")]
        );
        assert_eq!(
            routes.choose(&[home, ip("fd00::2")], true).unwrap(),
            [home, ip("fd00::2")]
        );
        assert!(routes.choose(&[], true).is_err());
        assert!(routes.choose(&[home], false).is_err());
        for pair in [[public, home], [home, public], [public, tv], [home, tv]] {
            assert!(routes.choose(&pair, true).is_err());
        }
    }

    #[test]
    fn retain_resolver_order_across_families_without_repeating_candidates() {
        let a = ip("1.1.1.1");
        let b = ip("2606:4700:4700::1111");
        let c = ip("8.8.8.8");
        let d = ip("9.9.9.9");
        let answers = [b, c, b, a, c, d, a];
        assert_eq!(routes().choose(&answers, false).unwrap(), [b, c, a, d]);
        let v4 = with_defaults([true, false]);
        assert_eq!(v4.choose(&answers, false).unwrap(), [c, a, d]);
        assert!(v4.check(c, false));
        assert!(!v4.check(b, true));
        assert_eq!(
            v4.choose(&[b], false).unwrap_err().kind(),
            ErrorKind::NetworkUnreachable
        );
        let v6 = with_defaults([false, true]);
        assert_eq!(v6.choose(&answers, false).unwrap(), [b]);
        assert!(v6.check(b, false));
        assert!(!v6.check(a, false));
    }

    #[test]
    fn unavailable_family_cannot_hide_a_forbidden_or_mixed_answer() {
        let v4 = with_defaults([true, false]);
        let public = ip("1.1.1.1");
        for other in ["fd12::9", "2606:4700:1234::7", "::1", "::ffff:1.1.1.1"] {
            let other = ip(other);
            for answers in [[public, other], [other, public]] {
                for home in [true, false] {
                    assert_eq!(
                        v4.choose(&answers, home).unwrap_err().kind(),
                        ErrorKind::PermissionDenied
                    );
                }
            }
        }
        let home = ip("10.2.3.8");
        let public6 = ip("2606:4700:4700::1111");
        assert!(v4.choose(&[home, public6], true).is_err());
    }

    #[test]
    fn no_default_excludes_the_family_even_with_home_consent() {
        let routes = with_defaults([false, false]);
        let a = ip("10.2.3.8");
        let b = ip("2606:4700:1234::8");
        for peer in [a, b] {
            assert!(!routes.check(peer, false));
            assert!(!routes.check(peer, true));
        }
        for other in [
            "1.1.1.1",
            "fd12::9",
            "10.2.3.4",
            "10.2.3.255",
            "192.168.0.4",
        ] {
            assert!(!routes.check(ip(other), true));
            assert!(routes.choose(&[ip(other)], true).is_err());
        }
        assert!(routes.choose(&[a, ip("fd12::9"), b], true).is_err());
        assert_eq!(
            with_defaults([true, false]).choose(&[b, a], true).unwrap(),
            [a]
        );
        assert!(routes.choose(&[a, b], false).is_err());
    }

    #[test]
    fn incomplete_or_invalid_inventory_never_opens_the_relay() {
        let own = ip("10.1.1.2");
        let defaults = [true, true];
        assert!(Routes::new(&[], &[(own, 24)], defaults).is_err());
        assert!(Routes::new(&[own], &[], defaults).is_err());
        assert!(Routes::new(&[own], &[(ip("192.168.1.0"), 24)], defaults).is_err());
        for invalid in [
            (own, 0),
            (own, 33),
            (ip("::1"), 31),
            (ip("::1"), 129),
            (ip("0.0.0.0"), 24),
            (ip("ff02::1"), 64),
            (ip("::ffff:10.1.1.2"), 128),
        ] {
            assert!(Routes::new(&[own], &[(own, 24), invalid], defaults).is_err());
        }
    }

    #[test]
    fn dns_labels_cannot_be_ip_literals_or_search_names() {
        assert!(valid_name("2.A-b.example"));
        assert!(valid_name("xn--bcher-kva.example"));
        for name in [
            "",
            "printer",
            "a.LOCAL",
            "foo.localhost",
            "bad..test",
            ".a.test",
            "x.test.",
            "-bad.test",
            "bad-.test",
            "a_b.test",
            "a.test:22",
            "a.test\0",
            "bücher.test",
            "[::1]",
            "127.0.0.1",
            "127.1",
            "0177.01",
            "127.0x1",
            "0x7f000001",
        ] {
            assert!(!valid_name(name), "{name}");
        }
        assert!(!valid_name(&format!("{}.test", "x".repeat(64))));
    }
}
