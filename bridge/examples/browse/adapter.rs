// SPDX-License-Identifier: GPL-2.0-or-later
//! Dedicated synthetic permission and name service. No external route or
//! system resolver. Only this fixture ever launches the guest HTTPS site.
use super::{Server, check, check_loopback, enter};
use lumo_desktop::network::{Client, Consent, Dialog, Grant, Relay, Resolver};
use std::fs::{self, File};
use std::io::{Error, ErrorKind, Read, Result, Write};
use std::net::{IpAddr, Ipv4Addr, TcpListener};
use std::os::fd::{AsFd, AsRawFd, OwnedFd};
use std::os::unix::{fs::MetadataExt, net::UnixStream, process::CommandExt};
use std::process::{self, Command, Stdio};
use std::sync::Arc;
use std::time::{Duration, Instant};
#[path = "netlab.rs"]
pub(crate) mod netlab;
use netlab::require;

struct Names;
impl Resolver for Names {
    fn lookup(&self, name: &str, grant: &Grant, until: Instant) -> Result<Vec<IpAddr>> {
        require(grant.valid() && Instant::now() < until)?;
        match name {
            "trail.test" | "lake.test" => Ok(vec![netlab::PUBLIC]),
            _ if option_env!("LUMO_KEEP_FIXTURE").is_some()
                && name.len() == 7
                && name.ends_with(".test")
                && matches!(name.as_bytes()[0], b'k' | b'n')
                && name.as_bytes()[1].is_ascii_digit() =>
            {
                Ok(vec![netlab::PUBLIC])
            }
            "r0.test" | "r1.test" | "r2.test" | "r3.test" | "r4.test" | "r5.test" | "r6.test"
            | "r7.test" => {
                std::thread::sleep(Duration::from_millis(140));
                Ok(vec![netlab::PUBLIC])
            }
            "r8.test" | "r9.test" => {
                std::thread::sleep(until.saturating_duration_since(Instant::now()));
                Err(ErrorKind::TimedOut.into())
            }
            _ => {
                eprintln!("private relay unexpected name");
                Err(ErrorKind::PermissionDenied.into())
            }
        }
    }
}

pub(super) fn start(net: &File) -> Result<Server> {
    // Synthetic approval is confined to this offline test.
    let mut guard = Consent::default();
    guard.dialog(Dialog::FirstUse, b"A\0")?;
    let control = guard.channel(Client::Browser)?;
    let mut cmd = Command::new("/proc/self/exe");
    let parent = process::id() as libc::pid_t;
    let fd = net.as_raw_fd();
    let (mut ready, send) = UnixStream::pair()?;
    ready.set_read_timeout(Some(Duration::from_secs(8)))?;
    cmd.arg("--local-relay-fixture")
        .env_clear()
        .stdin(Stdio::from(OwnedFd::from(control)))
        .stdout(Stdio::from(OwnedFd::from(send)));
    // SAFETY: caller validated and pins the child namespace across spawn.
    unsafe {
        cmd.pre_exec(move || {
            check(libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL))?;
            if libc::getppid() != parent {
                return Err(Error::from_raw_os_error(libc::ECHILD));
            }
            check(libc::setns(fd, libc::CLONE_NEWNET))?;
            check_loopback()
        });
    }
    let child = Server(cmd.spawn()?, Some(guard));
    drop(cmd);
    let mut ok = [0];
    ready.read_exact(&mut ok)?;
    require(ok == *b"R")?;
    Ok(child)
}

fn server() -> Result<Server> {
    let mut cmd = Command::new(if option_env!("LUMO_KEEP_FIXTURE").is_some() {
        "/usr/bin/keep-server"
    } else {
        "/usr/bin/openssl"
    });
    let namespace = File::open("/proc/self/ns/net")?;
    let fd = namespace.as_raw_fd();
    let parent = process::id() as libc::pid_t;
    cmd.env_clear()
        .args([
            "s_server",
            "-4",
            "-accept",
            &format!("{}:8443", netlab::PUBLIC),
            "-HTTP",
            "-quiet",
            "-cert",
            "/leaf.pem",
            "-key",
            "/leaf.key",
        ])
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    // SAFETY: reuse the same unprivileged test server and fresh mount tree.
    unsafe {
        cmd.pre_exec(move || enter(fd, parent));
    }
    let mut server = Server(cmd.spawn()?, None);
    let end = Instant::now() + Duration::from_secs(4);
    loop {
        require(server.0.try_wait()?.is_none() && Instant::now() < end)?;
        if fs::read_to_string("/proc/self/net/tcp")?
            .lines()
            .any(|row| {
                let mut f = row.split_ascii_whitespace();
                f.nth(1) == Some("3124180B:20FB")
                    && f.nth(1) == Some("0A")
                    && f.nth(3) == Some("7351")
            })
        {
            return Ok(server);
        }
        std::thread::sleep(super::TICK);
    }
}

pub fn run() -> Result<()> {
    require(
        cfg!(target_arch = "arm")
            && fs::read_to_string("/proc/sys/kernel/osrelease")?.trim() == "3.10.0",
    )?;
    // SAFETY: read-only parent identity of the disposable fixture.
    let parent = unsafe { libc::getppid() };
    require(
        parent > 1
            && fs::metadata("/proc/self/ns/net")?.ino()
                != fs::metadata(format!("/proc/{parent}/ns/net"))?.ino(),
    )?;
    require(fs::read_to_string("/proc/net/route")?.lines().count() <= 1)?;
    check_loopback()?;
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 1080))?;
    listener.set_nonblocking(true)?;
    #[cfg(feature = "dns-fixture")]
    if cfg!(feature = "dns-fixture") {
        netlab::setup_dns(netlab::HOME)?;
        let _site = server()?;
        return crate::dns_relay::serve(listener);
    }
    let control = UnixStream::from(std::io::stdin().as_fd().try_clone_to_owned()?);
    let grant = Grant::receive(Client::Browser, control)?;
    netlab::setup()?;
    let _site = server()?;
    netlab::drop_identity(grant.uid())?;
    // SAFETY: the credential change cleared the original death signal.
    check(unsafe { libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL) })?;
    require(unsafe { libc::getppid() } == parent)?;
    let service = Relay::start(netlab::routes()?, grant.clone(), Arc::new(Names))?;
    std::io::stdout().write_all(b"R")?;
    std::io::stdout().flush()?;
    eprintln!("isolated relay ready");
    while grant.wait(listener.as_fd())? {
        let stream = match listener.accept() {
            Ok((stream, _)) => stream,
            Err(e) if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::Interrupted) => {
                continue;
            }
            Err(e) => return Err(e),
        };
        if let Err(e) = service.browser(stream) {
            eprintln!("private relay refused {:?}", e.kind());
        }
    }
    eprintln!("private relay permission closed");
    Ok(())
}
