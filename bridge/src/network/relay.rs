// SPDX-License-Identifier: GPL-2.0-or-later
//! One budget and one immutable policy snapshot per tab or desktop user.
//! Only the trusted supervisor may hand in an already isolated loopback
//! stream. No public listener, endpoint override or selectable resolver.
use super::{
    Client, Grant,
    address::{Routes, valid_name},
    pump::pump,
    request::{self, Host, Request},
};
use std::io::{self, ErrorKind};
use std::net::{IpAddr, SocketAddr, TcpStream};
use std::os::unix::net::UnixStream;
use std::sync::{
    Arc,
    atomic::{AtomicUsize, Ordering},
    mpsc,
};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const PRELUDE: Duration = Duration::from_secs(3);
const DNS: Duration = Duration::from_secs(3);
const CONNECT: Duration = Duration::from_secs(10);
const IDLE: Duration = Duration::from_secs(60);

/// A private channel to the trusted name service. It must return the full
/// A/AAAA set for this absolute name, observe cancellation, and fail closed
/// on truncation. No search suffix, NSS or fallback to the host resolver.
pub trait Resolver: Send + Sync + 'static {
    fn lookup(&self, name: &str, grant: &Grant, until: Instant) -> io::Result<Vec<IpAddr>>;
}

#[derive(Default)]
struct Budget {
    active: Arc<AtomicUsize>,
    opening: Arc<AtomicUsize>,
    dns: Arc<AtomicUsize>,
}
struct Ticket(Arc<AtomicUsize>);
impl Ticket {
    fn take(count: &Arc<AtomicUsize>, max: usize) -> io::Result<Self> {
        count
            .try_update(Ordering::AcqRel, Ordering::Acquire, |v| {
                (v < max).then_some(v + 1)
            })
            .map_err(|_| ErrorKind::WouldBlock)?;
        Ok(Self(count.clone()))
    }
}
impl Drop for Ticket {
    fn drop(&mut self) {
        self.0.fetch_sub(1, Ordering::Release);
    }
}

pub struct Relay {
    routes: Routes,
    grant: Grant,
    budget: Budget,
    service: Arc<dyn Resolver>,
}

fn check(ok: bool) -> io::Result<()> {
    ok.then_some(())
        .ok_or_else(|| ErrorKind::PermissionDenied.into())
}
fn task<T: Send + 'static>(f: impl FnOnce() -> T + Send + 'static) -> io::Result<JoinHandle<T>> {
    thread::Builder::new().stack_size(128 * 1024).spawn(f)
}

impl Relay {
    /// Start inside the dedicated worker only, after installing both
    /// firewall families, pinning its route epoch and dropping privileges.
    pub fn start(
        routes: Routes,
        grant: Grant,
        service: Arc<dyn Resolver>,
    ) -> io::Result<Arc<Self>> {
        let uid = grant.uid();
        // SAFETY: read-only checks on our own process.
        check(unsafe {
            libc::getuid() == uid
                && libc::geteuid() == uid
                && libc::getgid() == uid
                && libc::getegid() == uid
                && libc::getgroups(0, std::ptr::null_mut()) == 0
                && libc::prctl(libc::PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1
        })?;
        check(grant.valid())?;
        Ok(Arc::new(Self {
            routes,
            grant,
            service,
            budget: Budget::default(),
        }))
    }

    fn lookup(&self, name: String) -> io::Result<IpAddr> {
        check(valid_name(&name) && self.grant.valid())?;
        let ticket = Ticket::take(&self.budget.dns, 2)?;
        let (tx, rx) = mpsc::sync_channel(1);
        let service = self.service.clone();
        let grant = self.grant.clone();
        let until = Instant::now() + DNS;
        // A stalled resolver keeps its own ticket until it actually stops.
        task(move || {
            let _ticket = ticket;
            if grant.valid() && Instant::now() < until {
                let _ = tx.send(service.lookup(&name, &grant, until));
            }
        })?;
        loop {
            check(self.grant.valid())?;
            let remaining = until
                .checked_duration_since(Instant::now())
                .ok_or(ErrorKind::TimedOut)?;
            match rx.recv_timeout(remaining.min(Duration::from_millis(50))) {
                Ok(set) => {
                    let answers = set?;
                    check(self.grant.valid() && answers.len() <= 64 && Instant::now() < until)?;
                    return self.routes.choose(&answers, self.grant.home);
                }
                Err(mpsc::RecvTimeoutError::Timeout) => (),
                Err(_) => return Err(ErrorKind::BrokenPipe.into()),
            }
        }
    }

    fn connect(&self, request: Request) -> io::Result<TcpStream> {
        check(self.grant.valid() && request.port != 0)?;
        let ip = match request.host {
            Host::Name(s) => self.lookup(s)?,
            Host::Address(a) => a,
        };
        check(self.routes.check(ip, self.grant.home) && self.grant.valid())?;
        let endpoint = SocketAddr::new(ip, request.port);
        let socket = TcpStream::connect_timeout(&endpoint, CONNECT)?;
        check(self.grant.valid() && socket.peer_addr()? == endpoint)?;
        Ok(socket)
    }

    fn reserve(&self, client: Client) -> io::Result<(Ticket, Ticket)> {
        check(self.grant.client == client && self.grant.valid())?;
        Ok((
            Ticket::take(&self.budget.active, 12)?,
            Ticket::take(&self.budget.opening, 4)?,
        ))
    }

    /// Only a private per-tab adapter accepted by the supervisor. Limit
    /// pending requests before creating a worker or reading any bytes.
    pub fn browser(self: &Arc<Self>, mut tab: TcpStream) -> io::Result<JoinHandle<io::Result<()>>> {
        check(tab.local_addr()?.ip().is_loopback() && tab.peer_addr()?.ip().is_loopback())?;
        let (active, opening) = self.reserve(Client::Browser)?;
        let relay = self.clone();
        task(move || {
            let _active = active;
            // Bound the entire handshake, including fragmented requests.
            let until = Instant::now() + PRELUDE;
            let req = request::read(&mut Deadline(&mut tab, until, &relay.grant))?;
            let out = relay.connect(req);
            drop(opening);
            check(relay.grant.valid())?;
            tab.set_write_timeout(Some(PRELUDE))?;
            request::reply(&mut tab, out.is_ok())?;
            let out = out?;
            let (a, b) = UnixStream::pair()?;
            let inner = relay.clone();
            let adapter = task(move || pump(tab, a, &inner.grant.revoked, IDLE))?;
            let result = pump(b, out, &relay.grant.revoked, IDLE);
            adapter.join().map_err(|_| ErrorKind::BrokenPipe)??;
            result
        })
    }

    /// A trusted SSH connector gets a private byte channel only. Home
    /// denial is reported to the caller so it can offer Desktop Settings.
    pub fn desktop(
        self: &Arc<Self>,
        app: UnixStream,
        host: &str,
        port: u16,
    ) -> io::Result<JoinHandle<io::Result<()>>> {
        let (active, opening) = self.reserve(Client::Desktop)?;
        let host = if let Ok(ip) = host.parse::<IpAddr>() {
            Host::Address(ip)
        } else {
            check(valid_name(host))?;
            Host::Name(host.to_string())
        };
        let relay = self.clone();
        task(move || {
            let _active = active;
            let socket = relay.connect(Request { host, port })?;
            drop(opening);
            pump(app, socket, &relay.grant.revoked, IDLE)
        })
    }
}

struct Deadline<'a>(&'a mut TcpStream, Instant, &'a Grant);
impl Deadline<'_> {
    fn remaining(&self) -> io::Result<Duration> {
        check(self.2.valid())?;
        self.1
            .checked_duration_since(Instant::now())
            .filter(|x| !x.is_zero())
            .ok_or_else(|| ErrorKind::TimedOut.into())
    }
}
impl io::Read for Deadline<'_> {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        self.0.set_read_timeout(Some(self.remaining()?))?;
        self.0.read(out)
    }
}
impl io::Write for Deadline<'_> {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        self.0.set_write_timeout(Some(self.remaining()?))?;
        self.0.write(bytes)
    }
    fn flush(&mut self) -> io::Result<()> {
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::network::{Consent, Dialog};

    #[test]
    fn pending_budgets_are_independent_and_released() {
        struct NoDns;
        impl Resolver for NoDns {
            fn lookup(&self, _: &str, _: &Grant, _: Instant) -> io::Result<Vec<IpAddr>> {
                panic!("a full DNS queue must not issue another query")
            }
        }
        let mut consent = Consent::default();
        consent.dialog(Dialog::FirstUse, b"A\0").unwrap();
        let own = IpAddr::from([192, 168, 1, 1]);
        let relay = Relay {
            routes: Routes::new(&[own], &[(own, 24)]).unwrap(),
            grant: consent.grant(Client::Browser).unwrap(),
            service: Arc::new(NoDns),
            budget: Budget::default(),
        };
        let mut opening = (0..4)
            .map(|_| relay.reserve(Client::Browser).unwrap())
            .collect::<Vec<_>>();
        assert!(
            matches!(relay.reserve(Client::Browser), Err(e) if e.kind()==ErrorKind::WouldBlock)
        );
        assert!(
            matches!(relay.reserve(Client::Desktop), Err(e) if e.kind()==ErrorKind::PermissionDenied)
        );
        opening.pop();
        assert!(relay.reserve(Client::Browser).is_ok());
        let _dns1 = Ticket::take(&relay.budget.dns, 2).unwrap();
        let _dns2 = Ticket::take(&relay.budget.dns, 2).unwrap();
        assert_eq!(
            relay.lookup("example.test".into()).unwrap_err().kind(),
            ErrorKind::WouldBlock
        );
        consent.invalidate();
        assert_eq!(
            relay.lookup("example.test".into()).unwrap_err().kind(),
            ErrorKind::PermissionDenied
        );
    }
}
