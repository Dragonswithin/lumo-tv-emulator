// SPDX-License-Identifier: GPL-2.0-or-later
//! Generate filter rules for one fresh, isolated guest network namespace.
//! Feed each family once to its legacy restore tool with --noflush. Require
//! both commits and a separate enforcement check before starting relays.
use super::address::{BLOCK_V4, BLOCK_V6, HOME_V4, HOME_V6, Routes};
use std::fmt::Write;
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr};

pub const INTERNET_UID: u32 = 26200;
pub const HOME_UID: u32 = 26201;
const CHAINS: [(u32, &str); 2] = [
    (INTERNET_UID, "LUMO-DESK-NET"),
    (HOME_UID, "LUMO-DESK-HOME"),
];

fn network(addr: IpAddr, prefix: u8) -> IpAddr {
    // Routes validates the prefix lengths. A connected address may still
    // have host bits set. Emit the same base for every host in the subnet.
    match addr {
        IpAddr::V4(ip) => Ipv4Addr::from_bits(ip.to_bits() & (u32::MAX << (32 - prefix))).into(),
        IpAddr::V6(ip) => Ipv6Addr::from_bits(ip.to_bits() & (u128::MAX << (128 - prefix))).into(),
    }
}

pub fn rules(routes: &Routes, ipv6: bool) -> String {
    let mut text = String::from("*filter\n");
    for (uid, chain) in CHAINS {
        // Explicit creation fails on a collision. Never replace an existing
        // chain or set a policy on OUTPUT, even in a disposable namespace.
        writeln!(text, "-N {chain}").unwrap();
        let mut drop_prefix = |addr: IpAddr, prefix| {
            writeln!(text, "-A {chain} -d {addr}/{prefix} -j DROP").unwrap();
        };
        for &host in routes.forbidden_hosts() {
            if host.is_ipv6() == ipv6 {
                drop_prefix(host, if ipv6 { 128 } else { 32 });
            }
        }
        if uid == INTERNET_UID {
            for &(addr, prefix) in routes.connected() {
                if addr.is_ipv6() == ipv6 {
                    drop_prefix(network(addr, prefix), prefix);
                }
            }
        }
        if ipv6 {
            for &(addr, bits) in BLOCK_V6
                .iter()
                .chain(HOME_V6.iter().filter(|_| uid == INTERNET_UID))
            {
                drop_prefix(addr.into(), bits);
            }
            // Match the two ISATAP interface identifiers under any prefix.
            // The numeric mask selects bits 64..96 without another extension.
            for address in ["::5efe:0:0", "::200:5efe:0:0"] {
                writeln!(text, "-A {chain} -d {address}/::ffff:ffff:0:0 -j DROP").unwrap();
            }
        } else {
            for &(addr, bits) in BLOCK_V4
                .iter()
                .chain(HOME_V4.iter().filter(|_| uid == INTERNET_UID))
            {
                drop_prefix(addr.into(), bits);
            }
        }
        // Only TCP may continue through the namespace's existing rules.
        // Numeric protocol 6 also works without a guest /etc/protocols.
        writeln!(text, "-A {chain} -p 6 -j RETURN").unwrap();
        writeln!(text, "-A {chain} -j DROP").unwrap();
    }
    for (index, (uid, chain)) in CHAINS.iter().enumerate() {
        let position = index + 1;
        writeln!(
            text,
            "-I OUTPUT {position} -m owner --uid-owner {uid} -j {chain}"
        )
        .unwrap();
    }
    text.push_str("COMMIT\n");
    text
}

#[cfg(test)]
mod tests {
    use super::*;

    fn example(ipv6: bool) -> String {
        let ip = |s: &str| s.parse::<IpAddr>().unwrap();
        let a = ip("8.9.10.83");
        let b = ip("2606:4700:1234:1::7");
        let routes = Routes::new(
            &[a, b, ip("1.2.3.4"), ip("fd00::9")],
            &[(a, 26), (b, 64)],
            [true, true],
        )
        .unwrap();
        rules(&routes, ipv6)
    }

    #[test]
    fn only_two_owner_hooks_and_a_final_tcp_exception() {
        for ipv6 in [false, true] {
            let text = example(ipv6);
            let mut lines = text.lines().peekable();
            assert_eq!(lines.next(), Some("*filter"));
            for chain in ["LUMO-DESK-NET", "LUMO-DESK-HOME"] {
                assert_eq!(lines.next().unwrap(), format!("-N {chain}"));
                let prefix = format!("-A {chain} -d ");
                while let Some(line) = lines.next_if(|line| line.starts_with(&prefix)) {
                    let dst = line
                        .strip_prefix(&prefix)
                        .unwrap()
                        .strip_suffix(" -j DROP")
                        .unwrap();
                    let (addr, mask) = dst.split_once('/').unwrap();
                    assert_eq!(addr.parse::<IpAddr>().unwrap().is_ipv6(), ipv6);
                    assert!(mask.parse::<u8>().is_ok() || (ipv6 && mask == "::ffff:ffff:0:0"));
                }
                assert_eq!(lines.next().unwrap(), format!("-A {chain} -p 6 -j RETURN"));
                assert_eq!(lines.next().unwrap(), format!("-A {chain} -j DROP"));
            }
            assert!(lines.eq([
                "-I OUTPUT 1 -m owner --uid-owner 26200 -j LUMO-DESK-NET",
                "-I OUTPUT 2 -m owner --uid-owner 26201 -j LUMO-DESK-HOME",
                "COMMIT",
            ]));
        }
    }

    #[test]
    fn both_users_deny_tv_aliases_subnet_endpoints_and_special_addresses() {
        let v4 = example(false);
        let v6 = example(true);
        for (uid, chain) in CHAINS {
            let drops = |text: &str, range: &str| {
                let rule = format!("-A {chain} -d {range} -j DROP");
                text.lines().any(|line| line == rule)
            };
            for &(addr, bits) in BLOCK_V4 {
                assert!(drops(&v4, &format!("{addr}/{bits}")));
            }
            for &(addr, bits) in BLOCK_V6 {
                assert!(drops(&v6, &format!("{addr}/{bits}")));
            }
            for range in [
                "1.2.3.4/32",
                "8.9.10.83/32",
                "8.9.10.64/32",
                "8.9.10.127/32",
            ] {
                assert!(drops(&v4, range));
            }
            for range in [
                "fd00::9/128",
                "2606:4700:1234:1::7/128",
                "2606:4700:1234:1::/128",
                "::5efe:0:0/::ffff:ffff:0:0",
                "::200:5efe:0:0/::ffff:ffff:0:0",
            ] {
                assert!(drops(&v6, range));
            }
            for range in [
                "10.0.0.0/8",
                "172.16.0.0/12",
                "192.168.0.0/16",
                "8.9.10.64/26",
            ] {
                assert_eq!(drops(&v4, range), uid == INTERNET_UID);
            }
            for range in ["fc00::/7", "2606:4700:1234:1::/64"] {
                assert_eq!(drops(&v6, range), uid == INTERNET_UID);
            }
        }
    }
}
