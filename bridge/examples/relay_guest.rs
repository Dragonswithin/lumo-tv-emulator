// SPDX-License-Identifier: GPL-2.0-or-later
//! No arguments. Private offline ARM guest only.
#[path = "browse/netlab.rs"]
mod netlab;
use lumo_desktop::network::{Client, Consent, Dialog, Grant, Relay, Resolver, firewall};
use netlab::{CASES, HOME, HOME6, PUBLIC, PUBLIC6, TV, TV6, require};
use std::io::{self, ErrorKind, Read, Write};
use std::net::{IpAddr, Ipv4Addr, Shutdown, SocketAddr, TcpListener, TcpStream};
use std::os::unix::net::UnixStream;
use std::sync::{
    Arc,
    atomic::{AtomicUsize, Ordering},
};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const PORT: u16 = 16813;

fn witness(home: bool) -> io::Result<()> {
    let uid = if home {
        firewall::HOME_UID
    } else {
        firewall::INTERNET_UID
    };
    let mut listeners = Vec::new();
    for ip in CASES {
        let l = TcpListener::bind((ip, PORT))?;
        l.set_nonblocking(true)?;
        listeners.push(l);
    }
    // SAFETY: the guest proof has no other threads. The child exercises
    // only the six bound synthetic endpoints in the fresh namespace.
    let pid = unsafe { libc::fork() };
    if pid < 0 {
        return Err(io::Error::last_os_error());
    }
    if pid == 0 {
        drop(listeners);
        let mut ok = netlab::drop_identity(uid).is_ok();
        if ok {
            for (n, ip) in CASES.into_iter().enumerate() {
                let addr = SocketAddr::new(ip, PORT);
                let allowed = n % 3 == 0 || home && n % 3 == 1;
                let connected =
                    TcpStream::connect_timeout(&addr, Duration::from_millis(220)).is_ok();
                ok &= connected == allowed;
            }
        }
        // SAFETY: finish the isolated child, never enter the outer path.
        unsafe { libc::_exit(i32::from(!ok)) }
    }
    let mut status = 0;
    // SAFETY: wait only for the direct child above.
    require(unsafe { libc::waitpid(pid, &mut status, 0) } == pid)?;
    let mut arrivals = [false; 6];
    for (n, l) in listeners.iter().enumerate() {
        arrivals[n] = match l.accept() {
            Ok(_) => true,
            Err(e) if e.kind() == ErrorKind::WouldBlock => false,
            Err(e) => return Err(e),
        }
    }
    println!(
        "owner={uid} ipv4={:?} ipv6={:?} status={status}",
        &arrivals[..3],
        &arrivals[3..]
    );
    require(status == 0 && arrivals == [true, home, false, true, home, false])
}

// The guest watchdog must outlast the relay's ten-second connect budget.
const WAIT: Duration = Duration::from_secs(12);
type Job = JoinHandle<io::Result<()>>;
type Live<T> = (T, TcpStream, Job);
type Pending = (TcpStream, Job);

#[derive(Default)]
struct Dns {
    queries: AtomicUsize,
    rebound: AtomicUsize,
}

impl Resolver for Dns {
    fn lookup(&self, name: &str, grant: &Grant, until: Instant) -> io::Result<Vec<IpAddr>> {
        self.queries.fetch_add(1, Ordering::SeqCst);
        require(grant.valid() && Instant::now() < until)?;
        Ok(match name {
            "public.test" => vec![PUBLIC6, PUBLIC],
            "dual.test" => vec![netlab::SILENT, PUBLIC],
            "home.test" => vec![HOME6],
            "mixed.test" => vec![PUBLIC, HOME],
            "change.test" if self.rebound.fetch_add(1, Ordering::SeqCst) == 0 => vec![PUBLIC],
            "change.test" => vec![TV6],
            _ => return Err(ErrorKind::InvalidInput.into()),
        })
    }
}

fn finish(job: Job) -> io::Result<()> {
    let until = Instant::now() + WAIT;
    while !job.is_finished() {
        if Instant::now() >= until {
            return Err(ErrorKind::TimedOut.into());
        }
        thread::sleep(Duration::from_millis(2));
    }
    job.join()
        .map_err(|_| io::Error::other("guest relay panicked"))?
}

fn denied(job: Job) -> io::Result<()> {
    require(matches!(finish(job), Err(e) if e.kind() == ErrorKind::PermissionDenied))
}

fn exchange(app: &mut (impl Read + Write), peer: &mut TcpStream) -> io::Result<()> {
    let mut byte = [0];
    app.write_all(b"Q")?;
    peer.read_exact(&mut byte)?;
    require(byte == *b"Q")?;
    peer.write_all(b"R")?;
    app.read_exact(&mut byte)?;
    require(byte == *b"R")
}

fn no_arrivals(counts: &[usize; 6]) -> io::Result<()> {
    require(*counts == [0; 6])
}

struct Lab {
    port: u16,
    listeners: Vec<TcpListener>,
    adapters: Vec<(TcpStream, TcpStream)>,
}

impl Lab {
    fn new(port: u16) -> io::Result<Self> {
        let mut listeners = Vec::new();
        for ip in CASES {
            let listener = TcpListener::bind((ip, port))?;
            listener.set_nonblocking(true)?;
            listeners.push(listener);
        }
        // The adapter sockets belong to the supervisor. Finish all local
        // handshakes before the relay UID becomes subject to its filter.
        let local = TcpListener::bind((Ipv4Addr::LOCALHOST, 0))?;
        let mut adapters = Vec::new();
        for _ in 0..20 {
            let client = TcpStream::connect_timeout(&local.local_addr()?, WAIT)?;
            client.set_read_timeout(Some(WAIT))?;
            client.set_write_timeout(Some(WAIT))?;
            adapters.push((client, local.accept()?.0));
        }
        Ok(Self {
            port,
            listeners,
            adapters,
        })
    }

    fn quiet(&self) -> io::Result<()> {
        let mut counts = [0; 6];
        for (n, listener) in self.listeners.iter().enumerate() {
            match listener.accept() {
                Ok(_) => counts[n] += 1,
                Err(e) if e.kind() == ErrorKind::WouldBlock => (),
                Err(e) => return Err(e),
            }
        }
        no_arrivals(&counts)
    }

    // Only a successful exchange consumes an expected arrival. Every
    // denial requires the policy error and all six queues to be empty.
    fn check<T: Read + Write>(
        &self,
        mut app: T,
        job: Job,
        expected: Option<IpAddr>,
        live: &mut Vec<Live<T>>,
    ) -> io::Result<()> {
        if let Some(ip) = expected {
            let index = CASES
                .iter()
                .position(|&a| a == ip)
                .ok_or(ErrorKind::InvalidInput)?;
            let until = Instant::now() + WAIT;
            let mut peer = loop {
                match self.listeners[index].accept() {
                    Ok((peer, _)) => break peer,
                    Err(e) if e.kind() == ErrorKind::WouldBlock && Instant::now() < until => {
                        thread::sleep(Duration::from_millis(2));
                    }
                    Err(e) => return Err(e),
                }
            };
            peer.set_read_timeout(Some(WAIT))?;
            peer.set_write_timeout(Some(WAIT))?;
            exchange(&mut app, &mut peer)?;
            live.push((app, peer, job));
        } else {
            denied(job)?;
        }
        self.quiet()
    }

    fn request(&mut self, relay: &Arc<Relay>, name: &str) -> io::Result<Pending> {
        let (mut client, adapter) = self.adapters.pop().ok_or(ErrorKind::UnexpectedEof)?;
        let job = relay.browser(adapter)?;
        let mut request = vec![5, 1, 0, 5, 1, 0];
        if let Ok(ip) = name.parse::<Ipv4Addr>() {
            request.push(1);
            request.extend(ip.octets());
        } else {
            request.extend([3, name.len() as u8]);
            request.extend(name.as_bytes());
        }
        request.extend(self.port.to_be_bytes());
        client.write_all(&request)?;
        Ok((client, job))
    }

    fn queued(&self, (client, job): &Pending) -> io::Result<usize> {
        // Leave both endpoints open across a scheduling interval. Only the
        // two-byte method negotiation may precede admission to a slot.
        thread::sleep(Duration::from_millis(100));
        let mut bytes = [0; 12];
        client.set_nonblocking(true)?;
        let peek = client.peek(&mut bytes);
        client.set_nonblocking(false)?;
        let greeting = match peek {
            Ok(n) if n > 0 && [5, 0].starts_with(&bytes[..n]) => n,
            Err(e) if e.kind() == ErrorKind::WouldBlock => 0,
            _ => return Err(ErrorKind::InvalidData.into()),
        };
        require(!job.is_finished())?;
        self.quiet()?;
        Ok(greeting)
    }

    fn reply(
        &self,
        (mut client, job): Pending,
        expected: Option<IpAddr>,
        live: &mut Vec<Live<TcpStream>>,
    ) -> io::Result<()> {
        let mut reply = [0; 12];
        client.read_exact(&mut reply)?;
        require(
            reply
                == [
                    5,
                    0,
                    5,
                    u8::from(expected.is_none()),
                    0,
                    1,
                    0,
                    0,
                    0,
                    0,
                    0,
                    0,
                ],
        )?;
        self.check(client, job, expected, live)
    }

    fn tab(
        &mut self,
        relay: &Arc<Relay>,
        name: &str,
        expected: Option<IpAddr>,
        live: &mut Vec<Live<TcpStream>>,
    ) -> io::Result<()> {
        let pending = self.request(relay, name)?;
        self.reply(pending, expected, live)
    }

    fn desktop(
        &self,
        relay: &Arc<Relay>,
        host: &str,
        expected: Option<IpAddr>,
        live: &mut Vec<Live<UnixStream>>,
    ) -> io::Result<()> {
        let (app, channel) = UnixStream::pair()?;
        app.set_read_timeout(Some(WAIT))?;
        app.set_write_timeout(Some(WAIT))?;
        self.check(
            app,
            relay.desktop(channel, host, self.port)?,
            expected,
            live,
        )
    }
}

fn closed<T: Read>(streams: Vec<Live<T>>) -> io::Result<()> {
    for (mut app, mut peer, job) in streams {
        denied(job)?;
        require(app.read(&mut [0])? == 0 && peer.read(&mut [0])? == 0)?;
    }
    Ok(())
}

fn actor(home: bool) -> io::Result<()> {
    let mut lab = Lab::new(PORT + 1 + u16::from(home))?;
    let uid = if home {
        firewall::HOME_UID
    } else {
        firewall::INTERNET_UID
    };
    netlab::drop_identity(uid)?;
    let dns = Arc::new(Dns::default());
    let mut consent = Consent::default();
    let start =
        |c: &Consent, client| Relay::start(netlab::routes()?, c.grant(client)?, dns.clone());
    require(
        start(&consent, Client::Desktop).is_err() && start(&consent, Client::Browser).is_err(),
    )?;
    require(dns.queries.load(Ordering::SeqCst) == 0)?;
    lab.quiet()?;
    require(no_arrivals(&[0, 0, 1, 0, 0, 0]).is_err())?;
    consent.dialog(Dialog::FirstUse, b"A\0")?;
    if home {
        consent.dialog(Dialog::Settings, &[b'S', 7])?;
    }
    let tab = start(&consent, Client::Browser)?;
    let other = start(&consent, Client::Browser)?;
    let desktop = start(&consent, Client::Desktop)?;
    let (mut tabs, mut apps) = (Vec::new(), Vec::new());
    lab.tab(&tab, &TV.to_string(), None, &mut tabs)?;
    lab.desktop(&desktop, &TV6.to_string(), None, &mut apps)?;
    lab.desktop(&desktop, &HOME.to_string(), home.then_some(HOME), &mut apps)?;
    lab.tab(&tab, "home.test", home.then_some(HOME6), &mut tabs)?;
    lab.tab(&tab, "mixed.test", None, &mut tabs)?;
    lab.tab(&tab, "change.test", Some(PUBLIC), &mut tabs)?;
    lab.tab(&tab, "change.test", None, &mut tabs)?;
    require(dns.rebound.load(Ordering::SeqCst) == 2)?;

    // The first synthetic destination silently drops SYNs. Use the next
    // address from that same lookup within the original connect budget.
    let before = dns.queries.load(Ordering::SeqCst);
    let timer = Instant::now();
    lab.tab(&tab, "dual.test", Some(PUBLIC), &mut tabs)?;
    let retry = timer.elapsed();
    require(
        (Duration::from_secs(4)..Duration::from_secs(10)).contains(&retry)
            && dns.queries.load(Ordering::SeqCst) == before + 1,
    )?;

    // Hold the entire per-tab stream budget open through both timings.
    while tabs.len() < 12 {
        lab.tab(&tab, &PUBLIC.to_string(), Some(PUBLIC), &mut tabs)?;
    }
    let mut cancelled = lab.request(&tab, &PUBLIC.to_string())?;
    let greeting = lab.queued(&cancelled)?;
    // Consume an early method reply so an ordinary close sends a FIN.
    cancelled.0.read_exact(&mut [0; 2][..greeting])?;
    drop(cancelled.0);
    require(matches!(finish(cancelled.1), Err(e) if matches!(
        e.kind(), ErrorKind::BrokenPipe | ErrorKind::ConnectionAborted
    )))?;
    lab.quiet()?;
    let waiting = lab.request(&tab, &PUBLIC.to_string())?;
    lab.queued(&waiting)?;
    let timer = Instant::now();
    lab.tab(&other, "public.test", Some(PUBLIC6), &mut tabs)?;
    let tab_us = timer.elapsed().as_micros();
    let timer = Instant::now();
    lab.desktop(&desktop, "public.test", Some(PUBLIC6), &mut apps)?;
    let desktop_us = timer.elapsed().as_micros();
    require(tabs.iter().all(|(_, _, job)| !job.is_finished()))?;
    require(!waiting.1.is_finished())?;

    // A normal half-close in each direction releases one original slot.
    let (app, peer, job) = tabs.remove(0);
    app.shutdown(Shutdown::Write)?;
    peer.shutdown(Shutdown::Write)?;
    finish(job)?;
    lab.reply(waiting, Some(PUBLIC), &mut tabs)?;
    require(tabs.len() == 13)?;

    let queries = dns.queries.load(Ordering::SeqCst);
    require(queries == 7)?;
    // Toggle only the SSH home bit. Both browser relays must still carry
    // data after every previously granted desktop channel has closed.
    consent.dialog(Dialog::Settings, &[b'S', if home { 3 } else { 5 }])?;
    closed(apps)?;
    require(
        matches!(desktop.desktop(UnixStream::pair()?.1, "public.test", lab.port),
        Err(e) if e.kind() == ErrorKind::PermissionDenied),
    )?;
    for (app, peer, job) in &mut tabs {
        require(!job.is_finished())?;
        exchange(app, peer)?;
    }
    consent.dialog(Dialog::Settings, b"S\0")?;
    closed(tabs)?;
    let (_idle, extra) = lab.adapters.pop().ok_or(ErrorKind::UnexpectedEof)?;
    require(matches!(tab.browser(extra), Err(e) if e.kind() == ErrorKind::PermissionDenied))?;
    require(dns.queries.load(Ordering::SeqCst) == queries)?;
    lab.quiet()?;
    println!(
        "relay uid={uid} off_queries=0 dns={queries} forbidden=0 negative_control=passed revoked=yes slots=12 other_tab_us={tab_us} desktop_us={desktop_us} queue_cancelled=yes queue_served=yes ssh_only_revoked=yes retry_ms={}",
        retry.as_millis()
    );
    io::stdout().flush()
}

fn exercise(home: bool) -> io::Result<()> {
    // SAFETY: only this single-threaded guest driver forks. All relay
    // threads and synthetic peers live and exit inside the child.
    let pid = unsafe { libc::fork() };
    if pid < 0 {
        return Err(io::Error::last_os_error());
    }
    if pid == 0 {
        let result = actor(home);
        if let Err(e) = &result {
            eprintln!("relay home={home} failed: {e}");
        }
        // SAFETY: the child can never continue into the supervisor.
        unsafe { libc::_exit(i32::from(result.is_err())) }
    }
    let mut status = 0;
    // SAFETY: reap only the actor just created.
    require(unsafe { libc::waitpid(pid, &mut status, 0) } == pid && status == 0)
}

fn main() -> io::Result<()> {
    require(std::env::args_os().len() == 1)?;
    netlab::setup()?;
    witness(false)?;
    witness(true)?;
    exercise(false)?;
    exercise(true)
}
