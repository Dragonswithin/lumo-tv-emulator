// SPDX-License-Identifier: GPL-2.0-or-later
//! Synthetic resolver and relay checks in the private ARM guest only.
#[path = "browse/dns_fixture.rs"]
mod dns_fixture;
#[allow(dead_code)]
#[path = "browse/netlab.rs"]
mod netlab;

use dns_fixture::Fixture;
use lumo_desktop::network::{
    Client, Consent, Dialog, Grant, Relay, Resolver, address::Routes, dns, firewall,
};
use netlab::{HOME, HOME6, PUBLIC, PUBLIC6, TV, TV6, require};
use std::io::{self, Error, ErrorKind, Read, Write};
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, TcpListener, TcpStream, UdpSocket};
use std::os::fd::{AsFd, AsRawFd, OwnedFd};
use std::os::unix::net::UnixStream;
use std::process::{Command, Stdio};
use std::sync::{Arc, Barrier};
use std::thread;
use std::time::{Duration, Instant};

const CLIENT: Client = Client::Browser;
const WAIT: Duration = Duration::from_secs(3);
const MANY: usize = 40;

fn v4_only() -> io::Result<Routes> {
    Routes::new(&[TV, TV6], &[(TV, 24), (TV6, 64)], [true, false])
}

// The parent binds every witness before forking. Run once as the lab
// operator to prove the counters and then as the actual resolver UID.
fn owners(restricted: bool) -> io::Result<()> {
    let mut destinations = Vec::new();
    for addr in [(HOME, 53), (TV, 53), (HOME, 5353), (HOME6, 53)] {
        let tcp = TcpListener::bind(addr)?;
        let udp = UdpSocket::bind(addr)?;
        tcp.set_nonblocking(true)?;
        udp.set_nonblocking(true)?;
        destinations.push((tcp, udp, SocketAddr::from(addr)));
    }
    // SAFETY: only in this single-threaded test before fixture startup.
    let pid = unsafe { libc::fork() };
    if pid < 0 {
        return Err(Error::last_os_error());
    }
    if pid == 0 {
        // SAFETY: clear groups and drop privileges before creating any
        // sender socket. Only the inherited private aliases are targets.
        unsafe {
            if restricted
                && (libc::setgroups(0, std::ptr::null()) != 0
                    || libc::setgid(dns::UID) != 0
                    || libc::setuid(dns::UID) != 0)
            {
                libc::_exit(2);
            }
        }
        for (_, _, addr) in destinations {
            let _ = TcpStream::connect_timeout(&addr, Duration::from_millis(150));
            let local = if addr.is_ipv4() {
                IpAddr::V4(Ipv4Addr::UNSPECIFIED)
            } else {
                IpAddr::V6(Ipv6Addr::UNSPECIFIED)
            };
            let Ok(sock) = UdpSocket::bind((local, 0)) else {
                // SAFETY: only the child exits here.
                unsafe { libc::_exit(3) };
            };
            let _ = sock.send_to(b"Q", addr);
        }
        // SAFETY: never run the parent's cleanup or next test.
        unsafe { libc::_exit(0) };
    }
    let mut status = 0;
    // SAFETY: this parent owns the direct test child.
    require(unsafe { libc::waitpid(pid, &mut status, 0) } == pid && status == 0)?;
    let arrived = |r: io::Result<()>| match r {
        Ok(()) => Ok(true),
        Err(e) if e.kind() == ErrorKind::WouldBlock => Ok(false),
        Err(e) => Err(e),
    };
    for (tcp, udp, dest) in destinations {
        let allowed = !restricted || dest == SocketAddr::new(HOME, 53);
        require(arrived(tcp.accept().map(drop))? == allowed)?;
        require(arrived(udp.recv_from(&mut [0]).map(drop))? == allowed)?;
    }
    Ok(())
}

fn answers(
    service: &dns::Endpoint,
    grant: &Grant,
    name: &str,
    expected: &[IpAddr],
) -> io::Result<Duration> {
    let start = Instant::now();
    let got = service.lookup(name, grant, start + WAIT)?;
    let elapsed = start.elapsed();
    require(got.len() == expected.len() && expected.iter().all(|a| got.contains(a)))?;
    Ok(elapsed)
}

// Time from submission through spawn, sandbox entry, local resolver,
// scope validation and reap. Each fresh request uses a different name.
fn timing(user: &Consent, fixture: &Fixture) -> io::Result<()> {
    let grant = user.grant(CLIENT)?;
    let (guard, channels) = dns::Guard::start(dns::Pinned::new(&netlab::routes()?, HOME)?, &grant)?;
    let service = dns::Endpoint::new(channels);
    for i in 0..20 {
        let name = format!("many{i}.test");
        let fresh = answers(&service, &grant, &name, &[PUBLIC, PUBLIC6])?;
        let hit = answers(&service, &grant, &name, &[PUBLIC, PUBLIC6])?;
        require(guard.launched() == i + 1 && fixture.total() == 2 * (i + 1))?;
        eprintln!(
            "child={} answer_us={} cached_us={}",
            i + 1,
            fresh.as_micros(),
            hit.as_micros()
        );
    }
    require(fixture.wrong_server() == 0)
}

fn cancel(
    service: &dns::Endpoint,
    grant: &Grant,
    guard: &dns::Guard,
    fixture: &Fixture,
) -> io::Result<()> {
    for (name, shared) in [("remain.test", true), ("cancel.test", false)] {
        let before = guard.launched();
        let (local, peer) = UnixStream::pair()?;
        thread::scope(|s| -> io::Result<()> {
            let start = Instant::now();
            let job =
                s.spawn(|| service.lookup_for(name, grant, local.as_fd(), Instant::now() + WAIT));
            let other =
                shared.then(|| s.spawn(|| answers(service, grant, name, &[PUBLIC, PUBLIC6])));
            while fixture.count(name, false) == 0 || fixture.count(name, true) == 0 {
                require(start.elapsed() < Duration::from_secs(1) && !job.is_finished())?;
                thread::sleep(Duration::from_millis(1));
            }
            drop(peer);
            let outcome = job.join().map_err(|_| ErrorKind::BrokenPipe)?;
            require(matches!(outcome, Err(e) if e.kind() == ErrorKind::BrokenPipe))?;
            if let Some(second) = other {
                second.join().map_err(|_| ErrorKind::BrokenPipe)??;
            }
            require(guard.launched() == before + 1)?;
            // Both channels must be reusable without restarting the grant.
            answers(service, grant, "dual.test", &[PUBLIC, PUBLIC6])?;
            Ok(())
        })?;
    }
    eprintln!("cancel_one=ok cancel_last=ok");
    Ok(())
}

fn direct(user: &mut Consent, fixture: &Fixture) -> io::Result<()> {
    let grant = user.grant(CLIENT)?;
    let routes = netlab::routes()?;
    require(dns::Pinned::new(&routes, TV).is_err())?;
    let (guard, channels) = dns::Guard::start(dns::Pinned::new(&routes, HOME)?, &grant)?;
    let service = dns::Endpoint::new(channels);
    let both = &[PUBLIC, PUBLIC6];
    let fresh = answers(&service, &grant, "dual.test", both)?;
    let cached = answers(&service, &grant, "dual.test", both)?;
    require(guard.launched() == 1 && fixture.total() == 2)?;
    eprintln!(
        "first_child_us={} cached_us={}",
        fresh.as_micros(),
        cached.as_micros()
    );

    answers(&service, &grant, "only.test", &[PUBLIC])?;
    let start = Instant::now();
    require(service.lookup("empty.test", &grant, start + WAIT).is_err())?;
    require(start.elapsed() < Duration::from_secs(1))?;
    answers(&service, &grant, "misid.test", both)?;
    answers(&service, &grant, "trunc.test", both)?;
    require(fixture.tcp() == 2)?;
    for v6 in [false, true] {
        require(fixture.count("trunc.test", v6) == 2)?;
    }
    let mixed = service.lookup("mixed.test", &grant, Instant::now() + WAIT);
    require(matches!(mixed, Err(e) if e.kind() == ErrorKind::PermissionDenied))?;
    for (name, address) in [
        ("silent.test", PUBLIC),
        ("silent4.test", PUBLIC6),
        ("refused.test", PUBLIC),
    ] {
        let elapsed = answers(&service, &grant, name, &[address])?;
        eprintln!("family_case={name} elapsed_us={}", elapsed.as_micros());
        // Includes process startup, IPC and the 500 ms grace period.
        require(elapsed < Duration::from_secs(1))?;
    }
    answers(&service, &grant, "refused.test", &[PUBLIC])?;
    require(fixture.count("refused.test", false) == 2 && fixture.count("refused.test", true) == 2)?;
    for v6 in [false, true] {
        let silent = if v6 { "silent.test" } else { "silent4.test" };
        require(fixture.count(silent, v6) == 2 && fixture.count(silent, !v6) == 1)?;
    }

    // A answers immediately and repeats its answer at 80 ms. AAAA loses
    // the first question. Its retry must beat the 500 ms sibling deadline.
    let elapsed = answers(&service, &grant, "retrydual.test", both)?;
    require(
        fixture.count("retrydual.test", false) == 1 && fixture.count("retrydual.test", true) == 2,
    )?;
    eprintln!("retry_dual_ms={} late_duplicate=ok", elapsed.as_millis());

    let barrier = Barrier::new(2);
    let before = guard.launched();
    let shared = || {
        barrier.wait();
        answers(&service, &grant, "share.test", both)
    };
    thread::scope(|s| -> io::Result<()> {
        let job = s.spawn(shared);
        shared()?;
        job.join().map_err(|_| ErrorKind::BrokenPipe)??;
        Ok(())
    })?;
    require(guard.launched() == before + 1)?;
    require(fixture.count("share.test", false) == 1 && fixture.count("share.test", true) == 1)?;
    cancel(&service, &grant, &guard, fixture)?;

    // Give the service its own full deadline with neither family replying.
    // Cancellation above must also have stopped retransmissions.
    let before = guard.launched();
    let start = Instant::now();
    let silent = service.lookup(
        "retryall.test",
        &grant,
        start + WAIT + Duration::from_secs(1),
    );
    let elapsed = start.elapsed();
    require(
        silent.is_err()
            && elapsed >= Duration::from_millis(2800)
            && elapsed < WAIT + Duration::from_millis(200),
    )?;
    require(guard.launched() == before + 1)?;
    for v6 in [false, true] {
        require(fixture.count("retryall.test", v6) == 3 && fixture.count("cancel.test", v6) == 1)?;
    }
    answers(&service, &grant, "dual.test", both)?;
    eprintln!("both_silent_ms={}", elapsed.as_millis());

    // Revoke while the fixture is withholding both replies. A cached
    // answer must also become inaccessible to the old endpoints.
    thread::scope(|s| -> io::Result<()> {
        let job = s.spawn(|| service.lookup("slow.test", &grant, Instant::now() + WAIT));
        let until = Instant::now() + Duration::from_secs(1);
        while fixture.count("slow.test", false) == 0 || fixture.count("slow.test", true) == 0 {
            require(Instant::now() < until && !job.is_finished())?;
            thread::sleep(Duration::from_millis(2));
        }
        let start = Instant::now();
        user.invalidate();
        require(job.join().map_err(|_| ErrorKind::BrokenPipe)?.is_err())?;
        let queries = fixture.total();
        require(
            !grant.valid()
                && service
                    .lookup("dual.test", &grant, Instant::now() + WAIT)
                    .is_err(),
        )?;
        drop(guard);
        require(start.elapsed() < Duration::from_secs(1) && fixture.total() == queries)?;
        eprintln!("revoke_and_reap_us={}", start.elapsed().as_micros());
        Ok(())
    })
}

fn ipv4(user: &Consent, fixture: &Fixture) -> io::Result<()> {
    let grant = user.grant(CLIENT)?;
    let (guard, channels) = dns::Guard::start(dns::Pinned::new(&v4_only()?, HOME)?, &grant)?;
    let service = dns::Endpoint::new(channels);
    answers(&service, &grant, "dual.test", &[PUBLIC])?;
    require(fixture.count("dual.test", false) == 2 && fixture.count("dual.test", true) == 1)?;
    for (name, attempts) in [
        ("retry1.test", 2),
        ("retry2.test", 3),
        ("retryalias.test", 3),
        ("retrytcp.test", 2), // One truncated UDP reply and one delayed TCP reply.
    ] {
        let elapsed = answers(&service, &grant, name, &[PUBLIC])?;
        require(fixture.count(name, false) == attempts && fixture.count(name, true) == 0)?;
        eprintln!(
            "loss_case={name} requests={attempts} elapsed_ms={}",
            elapsed.as_millis()
        );
    }
    require(fixture.count("retryend.test", false) == 3 && fixture.tcp() == 3)?;
    drop(guard);
    require(
        service
            .lookup("dual.test", &grant, Instant::now() + WAIT)
            .is_err(),
    )
}

// Test relay processes receive both lookup channels across exec.
// Move them off stdio before use.
fn inherited() -> io::Result<(Grant, [OwnedFd; 2])> {
    dns_fixture::private_guest()?;
    // SAFETY: independent timeout for the helper, including blocked joins.
    unsafe {
        require(libc::getuid() == 0 && libc::geteuid() == 0)?;
        libc::alarm(25);
    }
    let first = io::stdout().as_fd().try_clone_to_owned()?;
    let second = io::stderr().as_fd().try_clone_to_owned()?;
    let null = std::fs::OpenOptions::new().write(true).open("/dev/null")?;
    // SAFETY: both channels are now pinned by the private duplicates.
    unsafe {
        require(libc::dup2(null.as_raw_fd(), 1) == 1 && libc::dup2(null.as_raw_fd(), 2) == 2)?;
    }
    let control = UnixStream::from(io::stdin().as_fd().try_clone_to_owned()?);
    let grant = Grant::receive(CLIENT, control)?;
    Ok((grant, [first, second]))
}

fn requests() -> io::Result<()> {
    let (grant, channels) = inherited()?;
    require(grant.uid() == firewall::INTERNET_UID)?;
    let site = TcpListener::bind((PUBLIC, 0))?;
    let port = site.local_addr()?.port();
    let local = TcpListener::bind((Ipv4Addr::LOCALHOST, 0))?;
    let mut pairs = Vec::new();
    for _ in 0..MANY {
        let app = TcpStream::connect(local.local_addr()?)?;
        app.set_read_timeout(Some(WAIT))?;
        pairs.push((app, local.accept()?.0));
    }
    drop(local);
    netlab::drop_identity(grant.uid())?;
    let service = Arc::new(dns::Endpoint::new(channels));
    let relay = Relay::start(v4_only()?, grant, service)?;
    let mut jobs = Vec::new();
    for (i, (mut app, adapter)) in pairs.into_iter().enumerate() {
        let job = relay.browser(adapter)?;
        let name = format!("many{i}.test");
        let mut packet = vec![5, 1, 0, 5, 1, 0, 3, name.len() as u8];
        packet.extend(name.bytes());
        packet.extend(port.to_be_bytes());
        packet.push(i as u8);
        app.write_all(&packet)?;
        jobs.push(Some((app, job)));
    }
    // Resolve jobs in actual connect order. The byte after each SOCKS
    // request identifies its client even when DNS replies are reordered.
    for _ in 0..MANY {
        let mut peer = site.accept()?.0;
        peer.set_read_timeout(Some(WAIT))?;
        let mut tag = [0];
        peer.read_exact(&mut tag)?;
        let (mut app, job) = jobs
            .get_mut(tag[0] as usize)
            .and_then(Option::take)
            .ok_or(ErrorKind::InvalidData)?;
        peer.write_all(&tag)?;
        drop(peer);
        let mut reply = [0; 13];
        app.read_exact(&mut reply)?;
        require(reply == [5, 0, 5, 0, 0, 1, 0, 0, 0, 0, 0, 0, tag[0]])?;
        drop(app);
        job.join().map_err(|_| ErrorKind::BrokenPipe)??;
    }
    Ok(())
}

fn concurrent(user: &Consent, fixture: &Fixture) -> io::Result<()> {
    let grant = user.grant(CLIENT)?;
    let (guard, [first, second]) = dns::Guard::start(dns::Pinned::new(&v4_only()?, HOME)?, &grant)?;
    let start = Instant::now();
    let result = Command::new("/proc/self/exe")
        .env_clear()
        .arg("--requests")
        .stdin(Stdio::from(OwnedFd::from(user.channel(CLIENT)?)))
        .stdout(Stdio::from(first))
        .stderr(Stdio::from(second))
        .status()?;
    eprintln!(
        "fifo={result} children={} elapsed_ms={}",
        guard.launched(),
        start.elapsed().as_millis()
    );
    require(result.success() && guard.launched() == MANY)?;
    for i in 0..MANY {
        let name = format!("many{i}.test");
        require(fixture.count(&name, false) == 1 && fixture.count(&name, true) == 0)?;
    }
    Ok(())
}

const NAMES: [&str; 4] = ["change.test", "public.test", "home.test", "tv.test"];

fn scoped_requests(stage: &str) -> io::Result<()> {
    let (grant, channels) = inherited()?;
    let home = stage == "--scope-on";
    require(
        grant.uid()
            == if home {
                firewall::HOME_UID
            } else {
                firewall::INTERNET_UID
            },
    )?;
    let changed = if stage == "--scope-first" {
        Some(PUBLIC)
    } else {
        home.then_some(HOME)
    };
    let expected = [changed, Some(PUBLIC), home.then_some(HOME), None];

    // One port, three possible destinations. Bind all witnesses and
    // loopback clients before running the relay under its actual UID.
    let public = TcpListener::bind((PUBLIC, 0))?;
    let port = public.local_addr()?.port();
    let witnesses = [
        public,
        TcpListener::bind((HOME, port))?,
        TcpListener::bind((TV, port))?,
    ];
    for listener in &witnesses {
        listener.set_nonblocking(true)?;
    }
    let local = TcpListener::bind((Ipv4Addr::LOCALHOST, 0))?;
    let mut pairs = Vec::new();
    for _ in NAMES {
        let app = TcpStream::connect(local.local_addr()?)?;
        app.set_read_timeout(Some(WAIT))?;
        pairs.push((app, local.accept()?.0));
    }
    drop(local);
    netlab::drop_identity(grant.uid())?;
    let relay = Relay::start(v4_only()?, grant, Arc::new(dns::Endpoint::new(channels)))?;
    for ((name, destination), (mut app, adapter)) in NAMES.into_iter().zip(expected).zip(pairs) {
        let job = relay.browser(adapter)?;
        let mut packet = vec![5, 1, 0, 5, 1, 0, 3, name.len() as u8];
        packet.extend(name.bytes());
        packet.extend(port.to_be_bytes());
        app.write_all(&packet)?;
        let mut reply = [0; 12];
        app.read_exact(&mut reply)?;
        let code = u8::from(destination.is_none());
        require(reply == [5, 0, 5, code, 0, 1, 0, 0, 0, 0, 0, 0])?;
        for (tag, listener) in witnesses.iter().enumerate() {
            if destination == Some(listener.local_addr()?.ip()) {
                listener.accept()?.0.write_all(&[tag as u8])?;
                let mut byte = [0];
                app.read_exact(&mut byte)?;
                require(byte[0] == tag as u8)?;
            }
            require(matches!(listener.accept(), Err(e) if e.kind() == ErrorKind::WouldBlock))?;
        }
        drop(app);
        let result = job.join().map_err(|_| ErrorKind::BrokenPipe)?;
        if destination.is_some() {
            result?;
        } else {
            require(matches!(result, Err(e) if e.kind() == ErrorKind::PermissionDenied))?;
        }
    }
    Ok(())
}

fn scopes(user: &mut Consent, fixture: &Fixture) -> io::Result<()> {
    // Each phase gets an empty cache. A new lookup sees the changed
    // record and must be checked under that phase's own permission.
    for (i, stage) in ["--scope-first", "--scope-off", "--scope-on"]
        .into_iter()
        .enumerate()
    {
        user.invalidate();
        if stage == "--scope-on" {
            user.dialog(Dialog::Settings, &[b'S', 3])?;
        }
        let grant = user.grant(CLIENT)?;
        let (guard, [first, second]) =
            dns::Guard::start(dns::Pinned::new(&v4_only()?, HOME)?, &grant)?;
        let result = Command::new("/proc/self/exe")
            .env_clear()
            .arg(stage)
            .stdin(Stdio::from(OwnedFd::from(user.channel(CLIENT)?)))
            .stdout(Stdio::from(first))
            .stderr(Stdio::from(second))
            .status()?;
        if !result.success() {
            eprintln!(
                "scope={stage} status={result} children={}",
                guard.launched()
            );
        }
        require(result.success() && guard.launched() == NAMES.len())?;
        for name in NAMES {
            require(fixture.count(name, false) == i + 1 && fixture.count(name, true) == 0)?;
        }
    }
    eprintln!("home_off=denied home_on=connected tv_always=denied public_always=connected");
    eprintln!("change_first=public first_dns_queries=1 change_off=denied change_on=home");
    Ok(())
}

fn main() -> io::Result<()> {
    let command = std::env::args().nth(1);
    match command.as_deref() {
        Some("--desktop-lookup") => return dns::worker(),
        Some("--requests") => std::process::exit(i32::from(requests().is_err())),
        Some(stage @ ("--scope-first" | "--scope-off" | "--scope-on")) => {
            std::process::exit(i32::from(scoped_requests(stage).is_err()))
        }
        None | Some("--timing") => (),
        Some(_) => return Err(ErrorKind::InvalidInput.into()),
    }
    netlab::setup_dns(HOME)?;
    owners(false)?;
    owners(true)?;
    let fixture = dns_fixture::start()?;
    let mut consent = Consent::default();
    require(consent.grant(CLIENT).is_err() && fixture.total() == 0)?;
    consent.dialog(Dialog::FirstUse, b"A\0")?;
    if command.is_some() {
        return timing(&consent, &fixture);
    }
    direct(&mut consent, &fixture)?;
    ipv4(&consent, &fixture)?;
    concurrent(&consent, &fixture)?;
    scopes(&mut consent, &fixture)?;
    require(fixture.wrong_server() == 0)?;
    // SAFETY: the disposable driver has finished every guard and child.
    let remaining = unsafe { libc::waitpid(-1, std::ptr::null_mut(), libc::WNOHANG) };
    require(remaining == -1 && Error::last_os_error().raw_os_error() == Some(libc::ECHILD))?;
    eprintln!(
        "owner_filters=ok tcp={} alternate=0 queries={} no_children=yes",
        fixture.tcp(),
        fixture.total()
    );
    Ok(())
}
