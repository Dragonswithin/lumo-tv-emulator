// SPDX-License-Identifier: GPL-2.0-or-later
//! Isolated ARM guest only. The parent drives both ends of every stream.
//! Only the dedicated relay child measures its own resident pages.
#[path = "browse/netlab.rs"]
mod netlab;

use lumo_desktop::network::{Client, Consent, Dialog, Grant, Relay, Resolver, firewall};
use netlab::{PUBLIC, require};
use std::fs::{self, File};
use std::io::{self, BufRead, BufReader, ErrorKind, Read, Write};
use std::net::{IpAddr, Ipv4Addr, TcpListener, TcpStream};
use std::os::unix::net::UnixStream;
use std::sync::{
    Arc,
    atomic::{AtomicBool, AtomicUsize, Ordering},
};
use std::thread;
use std::time::{Duration, Instant};

const STREAMS: usize = 32;
const WAIT: Duration = Duration::from_secs(5);
const BUILD: &str = match option_env!("LUMO_MEMORY_BUILD") {
    Some(s) => s,
    None => "current",
};

struct NoDns;
impl Resolver for NoDns {
    fn lookup(&self, _: &str, _: &Grant, _: Instant) -> io::Result<Vec<IpAddr>> {
        Err(ErrorKind::PermissionDenied.into())
    }
}

// Linux 3.10 can defer accounting per thread. Prefer a sum of the actual
// mapping RSS, keeping VmRSS alongside it. Reuse a single line buffer.
fn resident() -> io::Result<(i64, i64, usize, &'static str)> {
    let status = fs::read_to_string("/proc/self/status")?;
    let field = |key: &str| {
        status
            .lines()
            .find_map(|line| line.strip_prefix(key))
            .and_then(|s| s.split_whitespace().next()?.parse::<usize>().ok())
            .ok_or(ErrorKind::InvalidData)
    };
    let reported = field("VmRSS:")? as i64;
    let threads = field("Threads:")?;
    let mut maps = match File::open("/proc/self/smaps") {
        Ok(f) => BufReader::new(f),
        Err(e) if e.kind() == ErrorKind::NotFound => {
            return Ok((reported, reported, threads, "status"));
        }
        Err(e) => return Err(e),
    };
    let mut line = String::new();
    let mut total = 0;
    while maps.read_line(&mut line)? != 0 {
        if let Some(rest) = line.strip_prefix("Rss:") {
            total += rest
                .split_whitespace()
                .next()
                .and_then(|s| s.parse::<i64>().ok())
                .ok_or(ErrorKind::InvalidData)?;
        }
        line.clear();
    }
    require(total > 0)?;
    Ok((total, reported, threads, "smaps"))
}

fn worker(mut cmd: UnixStream, grant: Grant, sockets: Vec<TcpStream>) -> io::Result<()> {
    // SAFETY: the disposable child is single-threaded until the first job.
    unsafe {
        libc::signal(libc::SIGALRM, libc::SIG_DFL);
        libc::alarm(35);
    }
    require(grant.uid() == firewall::INTERNET_UID)?;
    netlab::drop_identity(grant.uid())?;
    let relay = Relay::start(netlab::routes()?, grant, Arc::new(NoDns))?;
    let mut jobs = Vec::with_capacity(STREAMS + 1);
    let mut sockets = sockets.into_iter();
    resident()?; // Warm up the measuring code and allocator before baseline.
    let (base, vm, threads, source) = resident()?;
    eprintln!(
        "memory build={BUILD} phase=base source={source} rss_kib={base} vmrss_kib={vm} threads={threads}"
    );
    loop {
        let mut op = [0];
        cmd.read_exact(&mut op)?;
        match op[0] {
            b'+' => jobs.push(relay.browser(sockets.next().ok_or(ErrorKind::InvalidInput)?)?),
            b'Q' | b'B' | b'P' | b'A' => {
                let (phase, busy, waiting) = match op[0] {
                    b'Q' => ("quiet", 0, 0),
                    b'B' => ("moving", STREAMS, 0),
                    b'P' => ("pressure", STREAMS, 1),
                    _ => ("quiet-again", 0, 0),
                };
                require(jobs.len() == STREAMS + waiting && jobs.iter().all(|j| !j.is_finished()))?;
                let (rss, vm, threads, current) = resident()?;
                require(current == source)?;
                eprintln!(
                    "memory build={BUILD} phase={phase} streams={STREAMS} busy={busy} queued={waiting} rss_kib={rss} delta_kib={} vmrss_kib={vm} threads={threads}",
                    rss - base
                );
            }
            b'C' => {
                let queued = jobs.pop().ok_or(ErrorKind::InvalidInput)?;
                require(matches!(queued.join(), Ok(Err(e)) if matches!(
                    e.kind(), ErrorKind::BrokenPipe | ErrorKind::ConnectionAborted
                )))?;
            }
            b'X' => {
                for job in jobs {
                    require(
                        matches!(job.join(), Ok(Err(e)) if e.kind() == ErrorKind::PermissionDenied),
                    )?;
                }
                return Ok(());
            }
            _ => return Err(ErrorKind::InvalidInput.into()),
        }
        cmd.write_all(&op)?;
    }
}

fn command(cmd: &mut UnixStream, op: u8) -> io::Result<()> {
    cmd.write_all(&[op])?;
    let mut ack = [0];
    cmd.read_exact(&mut ack)?;
    require(ack == [op])
}

fn request(cmd: &mut UnixStream, client: &mut TcpStream, port: u16) -> io::Result<()> {
    let IpAddr::V4(ip) = PUBLIC else {
        return Err(ErrorKind::InvalidData.into());
    };
    command(cmd, b'+')?;
    let mut packet = [5, 1, 0, 5, 1, 0, 1, 0, 0, 0, 0, 0, 0];
    packet[7..11].copy_from_slice(&ip.octets());
    packet[11..].copy_from_slice(&port.to_be_bytes());
    client.write_all(&packet)?;
    let mut method = [0; 2];
    client.read_exact(&mut method)?;
    require(method == [5, 0])
}

// One round moves 16 KiB in each direction over each stream. Different
// markers per stream, direction and round catch cross-talk and stale data.
fn traffic(
    links: &mut [(TcpStream, TcpStream)],
    rounds: &AtomicUsize,
    stop: &AtomicBool,
) -> io::Result<()> {
    let mut data = [0; 16 * 1024];
    while !stop.load(Ordering::Acquire) {
        let turn = rounds.load(Ordering::Relaxed) as u8;
        let marker = |i: usize| turn.wrapping_add(i as u8);
        for (i, (app, peer)) in links.iter_mut().enumerate() {
            data.fill(marker(i));
            app.write_all(&data)?;
            data.fill(!marker(i));
            peer.write_all(&data)?;
        }
        for (i, (app, peer)) in links.iter_mut().enumerate() {
            peer.read_exact(&mut data)?;
            require(data.iter().all(|&byte| byte == marker(i)))?;
            app.read_exact(&mut data)?;
            require(data.iter().all(|&byte| byte == !marker(i)))?;
        }
        rounds.fetch_add(1, Ordering::Release);
    }
    Ok(())
}

fn drive(
    mut cmd: UnixStream,
    server: TcpListener,
    mut clients: Vec<TcpStream>,
    user: &mut Consent,
) -> io::Result<()> {
    let mut waiter = clients.pop().ok_or(ErrorKind::InvalidInput)?;
    let mut links = Vec::with_capacity(STREAMS);
    let port = server.local_addr()?.port();
    for mut app in clients {
        request(&mut cmd, &mut app, port)?;
        let mut reply = [0; 10];
        app.read_exact(&mut reply)?;
        require(reply == [5, 0, 0, 1, 0, 0, 0, 0, 0, 0])?;
        let peer = server.accept()?.0;
        peer.set_read_timeout(Some(WAIT))?;
        peer.set_write_timeout(Some(WAIT))?;
        links.push((app, peer));
    }
    thread::sleep(Duration::from_millis(100));
    command(&mut cmd, b'Q')?;
    let rounds = AtomicUsize::new(0);
    let stop = AtomicBool::new(false);
    thread::scope(|scope| -> io::Result<()> {
        let job = scope.spawn(|| traffic(&mut links, &rounds, &stop));
        let advance = |count: usize| -> io::Result<()> {
            let goal = rounds.load(Ordering::Acquire) + count;
            let until = Instant::now() + WAIT;
            while rounds.load(Ordering::Acquire) < goal {
                require(!job.is_finished() && Instant::now() < until)?;
                thread::sleep(Duration::from_millis(2));
            }
            Ok(())
        };
        let result = (|| -> io::Result<()> {
            advance(1)?;
            command(&mut cmd, b'B')?;
            request(&mut cmd, &mut waiter, port)?;
            command(&mut cmd, b'P')?;
            // Even a round that started after the waiter arrived must
            // complete on every original stream without a replacement.
            advance(2)?;
            waiter.set_nonblocking(true)?;
            require(matches!(waiter.peek(&mut [0]), Err(e) if e.kind() == ErrorKind::WouldBlock))?;
            require(matches!(server.accept(), Err(e) if e.kind() == ErrorKind::WouldBlock))
        })();
        stop.store(true, Ordering::Release);
        job.join()
            .map_err(|_| io::Error::other("traffic thread panicked"))??;
        result
    })?;
    drop(waiter);
    command(&mut cmd, b'C')?;
    thread::sleep(Duration::from_millis(100));
    command(&mut cmd, b'A')?;
    user.invalidate();
    cmd.write_all(b"X")?;
    let mut eof = [0];
    require(cmd.read(&mut eof)? == 0)?;
    eprintln!(
        "memory build={BUILD} verified_rounds={} moving_evictions=0",
        rounds.into_inner()
    );
    Ok(())
}

fn main() -> io::Result<()> {
    require(std::env::args_os().len() == 1)?;
    netlab::setup()?;
    let server = TcpListener::bind((PUBLIC, 0))?;
    server.set_nonblocking(true)?;
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0))?;
    let mut clients = Vec::new();
    let mut adapters = Vec::new();
    for _ in 0..=STREAMS {
        let client = TcpStream::connect_timeout(&listener.local_addr()?, WAIT)?;
        client.set_read_timeout(Some(WAIT))?;
        client.set_write_timeout(Some(WAIT))?;
        clients.push(client);
        adapters.push(listener.accept()?.0);
    }
    drop(listener);
    let mut user = Consent::default();
    user.dialog(Dialog::FirstUse, b"A\0")?;
    let grant = user.grant(Client::Browser)?;
    let (driver, child) = UnixStream::pair()?;
    driver.set_read_timeout(Some(WAIT))?;
    driver.set_write_timeout(Some(WAIT))?;
    // SAFETY: fork once before any threads. Drop the unused descriptors
    // on each side, including the child's copy of the guard writer.
    let pid = unsafe { libc::fork() };
    if pid < 0 {
        return Err(io::Error::last_os_error());
    }
    if pid == 0 {
        drop((driver, clients, server, user));
        let result = worker(child, grant, adapters);
        if let Err(e) = &result {
            eprintln!("memory relay failed: {e}");
        }
        // SAFETY: the child must never return to the driver.
        unsafe { libc::_exit(i32::from(result.is_err())) }
    }
    drop((child, grant, adapters));
    let result = drive(driver, server, clients, &mut user);
    drop(user);
    let mut status = 0;
    // SAFETY: this process owns exactly the unreaped child above.
    require(unsafe { libc::waitpid(pid, &mut status, 0) } == pid)?;
    result?;
    require(status == 0)
}
