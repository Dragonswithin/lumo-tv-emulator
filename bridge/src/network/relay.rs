// SPDX-License-Identifier: GPL-2.0-or-later
//! One budget and one immutable policy snapshot per tab or desktop user.
//! Only the trusted supervisor may hand in an already isolated loopback
//! stream. No public listener, endpoint override or selectable resolver.
use super::{
    Client, Grant,
    address::{Routes, valid_name},
    connect,
    pump::{BrowserStream, pump},
    queue::{Queue, Ticket},
    request::{self, Host, Request},
};
use std::io::{self, ErrorKind};
use std::net::{IpAddr, TcpStream};
use std::os::fd::{AsFd, BorrowedFd};
use std::os::unix::net::UnixStream;
use std::sync::{Arc, mpsc};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const PRELUDE: Duration = Duration::from_secs(3);
const DNS: Duration = Duration::from_secs(3);
const QUEUE: Duration = Duration::from_secs(15);
const BROWSER_IDLE: Duration = Duration::from_secs(300);

/// A private channel to the trusted name service. It must return the full
/// set from every answering family for this absolute name. Reject incomplete
/// packets. No search suffix, NSS or fallback to the host resolver.
pub trait Resolver: Send + Sync + 'static {
    fn lookup(&self, name: &str, grant: &Grant, until: Instant) -> io::Result<Vec<IpAddr>>;

    fn lookup_for(
        &self,
        name: &str,
        grant: &Grant,
        _peer: BorrowedFd<'_>,
        until: Instant,
    ) -> io::Result<Vec<IpAddr>> {
        self.lookup(name, grant, until)
    }
}

struct Budget {
    sockets: Arc<Queue>,
    dns: Arc<Queue>,
}
impl Budget {
    fn new(client: Client) -> Self {
        let (streams, opening) = match client {
            Client::Browser => (32, 6),
            Client::Desktop => (12, 4),
        };
        Self {
            sockets: Queue::new(streams, opening, 48),
            dns: Queue::new(2, 2, opening),
        }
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
            budget: Budget::new(grant.client),
            grant,
            service,
        }))
    }

    fn lookup(
        &self,
        name: String,
        peer: BorrowedFd<'_>,
        queued_until: Instant,
    ) -> io::Result<Vec<IpAddr>> {
        check(valid_name(&name) && self.grant.valid())?;
        let mut ticket = self.budget.dns.enter()?;
        ticket.wait(&self.grant, peer, queued_until)?;
        let (tx, rx) = mpsc::sync_channel(1);
        let (watch, wake) = UnixStream::pair()?;
        let service = self.service.clone();
        let grant = self.grant.clone();
        let client = peer.try_clone_to_owned()?;
        let until = Instant::now() + DNS;
        // A stalled resolver keeps its ticket until it actually stops.
        // The socket becomes readable on completion, including panic.
        task(move || {
            let _ticket = ticket;
            if grant.valid() && Instant::now() < until {
                let _ = tx.send(service.lookup_for(&name, &grant, client.as_fd(), until));
            }
            drop(wake);
        })?;
        connect::wait(watch.as_fd(), libc::POLLIN, &self.grant, Some(peer), until)?;
        let answers = rx.try_recv().map_err(|_| ErrorKind::BrokenPipe)??;
        check(self.grant.valid() && answers.len() <= 64)?;
        self.routes.choose(&answers, self.grant.home)
    }

    fn connect(&self, req: Request, peer: BorrowedFd<'_>, until: Instant) -> io::Result<TcpStream> {
        check(self.grant.valid() && req.port != 0)?;
        let candidates = match req.host {
            Host::Name(s) => self.lookup(s, peer, until)?,
            Host::Address(a) => self.routes.choose(&[a], self.grant.home)?,
        };
        connect::open(&candidates, req.port, &self.grant, peer)
    }

    fn reserve(&self, client: Client) -> io::Result<Ticket> {
        check(self.grant.client == client && self.grant.valid())?;
        self.budget.sockets.enter()
    }

    /// The FIFO reserves in accept order before the client sends any bytes.
    /// Only an exhausted waiting list takes the bounded refusal path here.
    pub fn browser(self: &Arc<Self>, mut tab: TcpStream) -> io::Result<JoinHandle<io::Result<()>>> {
        check(tab.local_addr()?.ip().is_loopback() && tab.peer_addr()?.ip().is_loopback())?;
        let now = Instant::now();
        let mut ticket = match self.reserve(Client::Browser) {
            Ok(t) => t,
            Err(e) if e.kind() == ErrorKind::WouldBlock => {
                // No extra waiter, thread or unbounded refusal queue.
                let mut prelude = Deadline(&mut tab, now + PRELUDE, &self.grant);
                request::read(&mut prelude)?;
                request::reply(&mut prelude, false)?;
                return Err(e);
            }
            Err(e) => return Err(e),
        };
        let relay = self.clone();
        task(move || {
            let req = request::read(&mut Deadline(&mut tab, now + PRELUDE, &relay.grant))?;
            let out = ticket
                .wait(&relay.grant, tab.as_fd(), now + QUEUE)
                .and_then(|()| relay.connect(req, tab.as_fd(), now + QUEUE));
            check(relay.grant.valid())?;
            if let Err(e) = &out
                && e.kind() == ErrorKind::BrokenPipe
            {
                return Err(ErrorKind::BrokenPipe.into());
            }
            request::reply(
                &mut Deadline(&mut tab, Instant::now() + PRELUDE, &relay.grant),
                out.is_ok(),
            )?;
            let out = out?;
            let (a, b) = UnixStream::pair()?;
            let stream = Arc::new(BrowserStream::new([
                tab.into(),
                a.into(),
                b.into(),
                out.into(),
            ]));
            ticket.browser_connected(stream.clone());
            let inner = relay.clone();
            let frontend = stream.clone();
            let adapter = task(move || frontend.run(0, inner.grant.cancellation(), BROWSER_IDLE))?;
            let result = stream.run(1, relay.grant.cancellation(), BROWSER_IDLE);
            adapter.join().map_err(|_| ErrorKind::BrokenPipe)??;
            result
        })
    }

    /// A trusted SSH connector gets only the private byte channel.
    pub fn desktop(
        self: &Arc<Self>,
        app: UnixStream,
        host: &str,
        port: u16,
    ) -> io::Result<JoinHandle<io::Result<()>>> {
        let until = Instant::now() + QUEUE;
        let mut ticket = self.reserve(Client::Desktop)?;
        let host = if let Ok(ip) = host.parse::<IpAddr>() {
            Host::Address(ip)
        } else {
            check(valid_name(host))?;
            Host::Name(host.to_string())
        };
        let relay = self.clone();
        task(move || {
            ticket.wait(&relay.grant, app.as_fd(), until)?;
            let socket = relay.connect(Request { host, port }, app.as_fd(), until)?;
            connect::keepalive(&socket)?;
            ticket.connected();
            pump(app, socket, relay.grant.cancellation(), None)
        })
    }
}

struct Deadline<'a>(&'a mut TcpStream, Instant, &'a Grant);
impl io::Read for Deadline<'_> {
    fn read(&mut self, out: &mut [u8]) -> io::Result<usize> {
        connect::wait(self.0.as_fd(), libc::POLLIN, self.2, None, self.1)?;
        self.0.read(out)
    }
}
impl io::Write for Deadline<'_> {
    fn write(&mut self, bytes: &[u8]) -> io::Result<usize> {
        connect::wait(self.0.as_fd(), libc::POLLOUT, self.2, None, self.1)?;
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
    use std::io::{Read, Write};
    use std::mem::size_of;
    use std::net::{Ipv4Addr, TcpListener};
    use std::os::fd::AsRawFd;

    type Gate = mpsc::Sender<()>;
    struct Names(mpsc::Sender<Gate>);

    impl Resolver for Names {
        fn lookup(&self, _: &str, _: &Grant, until: Instant) -> io::Result<Vec<IpAddr>> {
            let (release, gate) = mpsc::channel();
            self.0.send(release).unwrap();
            gate.recv_timeout(until.saturating_duration_since(Instant::now()))
                .map_err(|_| ErrorKind::TimedOut)?;
            Ok(vec![IpAddr::from([11, 24, 36, 49])])
        }
    }

    fn fixture() -> (Consent, Arc<Relay>, mpsc::Receiver<Gate>) {
        let mut consent = Consent::default();
        consent.dialog(Dialog::FirstUse, b"A\0").unwrap();
        let tv = IpAddr::from([192, 168, 81, 10]);
        let (service, started) = mpsc::channel();
        let relay = Relay {
            routes: Routes::new(&[tv], &[(tv, 24)], [true, false]).unwrap(),
            grant: consent.grant(Client::Browser).unwrap(),
            service: Arc::new(Names(service)),
            budget: Budget {
                sockets: Queue::new(1, 1, 1),
                ..Budget::new(Client::Browser)
            },
        };
        (consent, Arc::new(relay), started)
    }

    fn tcp_pair() -> (TcpStream, TcpStream) {
        let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
        let client = TcpStream::connect(listener.local_addr().unwrap()).unwrap();
        let (tab, peer) = listener.accept().unwrap();
        assert_eq!(peer, client.local_addr().unwrap());
        client.set_read_timeout(Some(PRELUDE)).unwrap();
        (client, tab)
    }

    fn request_pair() -> (TcpStream, TcpStream) {
        let (mut client, tab) = tcp_pair();
        // Supply the entire prelude before the synchronous overflow path.
        client
            .write_all(&[5, 1, 0, 5, 1, 0, 1, 127, 0, 0, 1, 0, 80])
            .unwrap();
        (client, tab)
    }

    #[test]
    fn overflow_replies_to_both_socks_frames() {
        let (_consent, relay, _started) = fixture();
        let _active = relay.reserve(Client::Browser).unwrap();
        let _queued = relay.reserve(Client::Browser).unwrap();
        let (mut client, tab) = request_pair();
        assert!(matches!(relay.browser(tab), Err(e) if e.kind() == ErrorKind::WouldBlock));
        let mut reply = Vec::new();
        client.read_to_end(&mut reply).unwrap();
        assert_eq!(reply, [5, 0, 5, 1, 0, 1, 0, 0, 0, 0, 0, 0]);
    }

    #[test]
    fn disconnect_returns_queued_slot_while_active_is_busy() {
        let (_consent, relay, _started) = fixture();
        let _active = relay.reserve(Client::Browser).unwrap();
        let (mut client, tab) = request_pair();
        let worker = relay.browser(tab).unwrap();
        let mut method = [0; 2];
        client.read_exact(&mut method).unwrap();
        assert_eq!(method, [5, 0]);
        assert!(
            matches!(relay.reserve(Client::Browser), Err(e) if e.kind() == ErrorKind::WouldBlock)
        );
        drop(client);
        assert_eq!(
            worker.join().unwrap().unwrap_err().kind(),
            ErrorKind::BrokenPipe
        );
        let _replacement = relay.reserve(Client::Browser).unwrap();
    }

    #[test]
    fn third_lookup_waits_then_succeeds() {
        let (_consent, relay, started) = fixture();
        let (peer, _client) = UnixStream::pair().unwrap();
        let lookup = |name: &'static str| {
            let relay = relay.clone();
            let peer = peer.try_clone().unwrap();
            thread::spawn(move || relay.lookup(name.into(), peer.as_fd(), Instant::now() + QUEUE))
        };
        let first = lookup("first.test");
        let release_first = started.recv_timeout(DNS).unwrap();
        let second = lookup("second.test");
        let release_second = started.recv_timeout(DNS).unwrap();
        let third = lookup("third.test");

        // The budget owns one reference and each admitted ticket owns one.
        // Wait for admission before checking the remaining FIFO capacity.
        let dns = &relay.budget.dns;
        let until = Instant::now() + DNS;
        while Arc::strong_count(dns) < 4 {
            assert!(Instant::now() < until);
            thread::yield_now();
        }
        let pending = std::array::from_fn::<_, 5, _>(|_| dns.enter().unwrap());
        assert!(matches!(dns.enter(), Err(e) if e.kind() == ErrorKind::WouldBlock));
        assert!(matches!(started.try_recv(), Err(mpsc::TryRecvError::Empty)));
        drop(pending);

        release_first.send(()).unwrap();
        started.recv_timeout(DNS).unwrap().send(()).unwrap();
        release_second.send(()).unwrap();
        for worker in [first, second, third] {
            assert_eq!(
                worker.join().unwrap().unwrap(),
                [IpAddr::from([11, 24, 36, 49])]
            );
        }
    }

    #[test]
    fn desktop_keepalive_options_reach_tcp() {
        let (socket, _peer) = tcp_pair();
        connect::keepalive(&socket).unwrap();
        for (level, option, expected) in [
            (libc::SOL_SOCKET, libc::SO_KEEPALIVE, 1),
            (libc::IPPROTO_TCP, libc::TCP_KEEPIDLE, 60),
            (libc::IPPROTO_TCP, libc::TCP_KEEPINTVL, 15),
            (libc::IPPROTO_TCP, libc::TCP_KEEPCNT, 4),
        ] {
            let mut value = 0i32;
            let mut len = size_of::<i32>() as libc::socklen_t;
            // SAFETY: the socket is live and each option returns one native integer.
            let rc = unsafe {
                libc::getsockopt(
                    socket.as_raw_fd(),
                    level,
                    option,
                    (&raw mut value).cast(),
                    &mut len,
                )
            };
            assert_eq!(rc, 0);
            assert_eq!(len as usize, size_of::<i32>());
            assert_eq!(value, expected);
        }
    }
}
