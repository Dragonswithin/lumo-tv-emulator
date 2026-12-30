// SPDX-License-Identifier: GPL-2.0-or-later
//! Guard owns a cache and two request channels for exactly one grant.
//! The relay inherits only the other two ends. One re-exec per cache
//! miss parses DNS as UID 26202. Its two possible peers are the pinned
//! resolver (enforced by both OUTPUT filters) and the guard (one inherited
//! socket). No names or addresses in environment, argv or diagnostics.
//!
//! Install both rulesets before Guard::start. Replace the grant and rules
//! on any route or resolver change, including loss of the default route.
mod guard;
mod packet;
mod transport;
mod wire;
mod worker;
pub use guard::Guard;
#[cfg(feature = "dns-fixture")]
pub use guard::fixture_usage;
pub use worker::worker;

use super::{
    Grant, Resolver,
    address::{Routes, valid_name},
    connect, firewall,
};
use std::fmt::Write;
use std::io::{self, ErrorKind};
use std::net::IpAddr;
use std::os::fd::{AsFd, BorrowedFd, OwnedFd};
use std::sync::{
    Mutex,
    atomic::{AtomicU32, Ordering},
};
use std::time::{Duration, Instant};

pub const UID: u32 = 26202;
const LIMIT: Duration = Duration::from_secs(3);

#[derive(Clone)]
pub struct Pinned {
    server: IpAddr,
    routes: Routes,
}

impl Pinned {
    /// Only the outer guard may choose a resolver, from the TV's trusted
    /// network configuration. A local router is eligible for DNS alone.
    pub fn new(routes: &Routes, server: IpAddr) -> io::Result<Self> {
        if !routes.families().contains(&true) || !routes.resolver(server) {
            return Err(ErrorKind::PermissionDenied.into());
        }
        Ok(Self {
            server,
            routes: routes.clone(),
        })
    }

    /// Combine the relay and resolver owner rules into one transaction.
    pub fn rules(&self, ipv6: bool) -> String {
        let mut text = firewall::rules(&self.routes, ipv6);
        text.truncate(text.strip_suffix("COMMIT\n").unwrap().len());
        text.push_str("-N LUMO-DESK-DNS\n");
        if self.server.is_ipv6() == ipv6 {
            for (protocol, matcher) in [(6, "tcp"), (17, "udp")] {
                writeln!(
                    text,
                    "-A LUMO-DESK-DNS -d {} -p {protocol} -m {matcher} --dport 53 -j RETURN",
                    self.server
                )
                .unwrap();
            }
        }
        text.push_str("-A LUMO-DESK-DNS -j DROP\n");
        writeln!(
            text,
            "-I OUTPUT 1 -m owner --uid-owner {UID} -j LUMO-DESK-DNS"
        )
        .unwrap();
        text.push_str("COMMIT\n");
        text
    }
}

#[derive(Clone, Debug)]
struct Answer {
    addresses: Vec<IpAddr>,
    ttl: u32,
    complete: bool,
}

/// Each relay has at most two DNS tickets. No socket or descriptor is
/// passed in response to a query. On cancellation send just the request
/// ID, so a later caller cannot pick up a previous caller's result.
pub struct Endpoint {
    channels: Mutex<Vec<OwnedFd>>,
    serial: AtomicU32,
}

impl Endpoint {
    pub fn new(channels: [OwnedFd; 2]) -> Self {
        Self {
            channels: Mutex::new(channels.into()),
            serial: AtomicU32::new(1),
        }
    }

    fn exchange(
        &self,
        name: &str,
        grant: &Grant,
        peer: Option<BorrowedFd<'_>>,
        until: Instant,
    ) -> io::Result<Vec<IpAddr>> {
        if !valid_name(name) || !grant.valid() || Instant::now() >= until {
            return Err(ErrorKind::PermissionDenied.into());
        }
        let channel = self
            .channels
            .lock()
            .unwrap()
            .pop()
            .ok_or(ErrorKind::WouldBlock)?;
        let id = self.serial.fetch_add(1, Ordering::Relaxed).to_be_bytes();
        let mut request = id.to_vec();
        request.extend(name.as_bytes());
        let mut cancel = false;
        let result = (|| {
            wire::send(&channel, &request)?;
            cancel = true;
            loop {
                connect::wait(channel.as_fd(), libc::POLLIN, grant, peer, until)?;
                let bytes = wire::read(&channel)?;
                if !bytes.starts_with(&id) {
                    continue;
                }
                cancel = false;
                if bytes.len() == 4 || !grant.valid() {
                    return Err(ErrorKind::PermissionDenied.into());
                }
                return Ok(wire::answer(&bytes[4..])?.addresses);
            }
        })();
        if !cancel || wire::send(&channel, &id).is_ok() {
            self.channels.lock().unwrap().push(channel);
        }
        result
    }
}

impl Resolver for Endpoint {
    fn lookup(&self, name: &str, grant: &Grant, until: Instant) -> io::Result<Vec<IpAddr>> {
        self.exchange(name, grant, None, until)
    }
    fn lookup_for(
        &self,
        name: &str,
        grant: &Grant,
        peer: BorrowedFd<'_>,
        until: Instant,
    ) -> io::Result<Vec<IpAddr>> {
        self.exchange(name, grant, Some(peer), until)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::network::{Client, Consent, Dialog};
    use std::os::unix::net::UnixStream;

    #[test]
    fn cancelled_id_and_late_reply_do_not_cross_lookups() -> io::Result<()> {
        let mut consent = Consent::default();
        consent.dialog(Dialog::FirstUse, b"A\0")?;
        let grant = consent.grant(Client::Browser)?;
        let [_idle, one] = wire::pair()?;
        let [server, two] = wire::pair()?;
        let resolver = Endpoint::new([one, two]);
        let (open, closed) = UnixStream::pair()?;
        drop(closed);
        let cancelled =
            resolver.lookup_for("cancel.test", &grant, open.as_fd(), Instant::now() + LIMIT);
        assert!(matches!(cancelled, Err(e) if e.kind() == ErrorKind::BrokenPipe));
        let request = wire::read(&server)?;
        assert_eq!(&request[4..], b"cancel.test");
        let first = wire::read(&server)?;
        assert_eq!(first, request[..4]);
        let id = u32::from_be_bytes(first.try_into().unwrap());
        let fresh = IpAddr::from([192, 0, 2, 2]);
        for (tag, addr) in [(id, IpAddr::from([192, 0, 2, 1])), (id + 1, fresh)] {
            let mut data = tag.to_be_bytes().to_vec();
            data.extend(wire::encode(&Answer {
                ttl: 10,
                addresses: vec![addr],
                complete: true,
            }));
            wire::send(&server, &data)?;
        }
        assert_eq!(
            resolver.lookup("fresh.test", &grant, Instant::now() + LIMIT)?,
            [fresh]
        );
        let last = wire::read(&server)?;
        assert_eq!(&last[..4], &(id + 1).to_be_bytes());
        assert_eq!(&last[4..], b"fresh.test");
        Ok(())
    }

    #[test]
    fn pin_only_one_numeric_resolver() {
        let own = "192.168.1.12".parse().unwrap();
        let routes = Routes::new(&[own], &[(own, 24)], [true, false]).unwrap();
        for server in [own, "127.0.0.1".parse().unwrap(), "::1".parse().unwrap()] {
            assert!(Pinned::new(&routes, server).is_err());
        }
        let p = Pinned::new(&routes, "192.168.1.1".parse().unwrap()).unwrap();
        assert_eq!(p.rules(false).matches(" --dport 53 -j RETURN").count(), 2);
        assert!(!p.rules(true).contains("--dport"));
        for family in [true, false] {
            let s = p.rules(family);
            assert_eq!(s.matches("COMMIT\n").count(), 1);
            assert!(s.contains("-A LUMO-DESK-DNS -j DROP\n"));
        }
    }
}
