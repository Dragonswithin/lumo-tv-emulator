// SPDX-License-Identifier: GPL-2.0-or-later
//! Dedicated synthetic permission and name service. No external route or
//! system resolver. Only this fixture ever launches the guest HTTPS site.
use super::{Server, check, check_loopback, enter};
use lumo_desktop::network::{Client, Consent, Dialog, Grant, Relay, Resolver};
use std::fs::{self, File};
use std::io::{Error, ErrorKind, Read, Result, Write};
use std::net::{IpAddr, Ipv4Addr, TcpListener};
use std::os::fd::{AsRawFd, OwnedFd};
use std::os::unix::{fs::MetadataExt, net::UnixStream, process::CommandExt};
use std::process::{self, Command, Stdio};
use std::sync::Arc;
use std::time::{Duration, Instant};
#[path = "netlab.rs"]
mod netlab;
use netlab::require;

struct Names;
impl Resolver for Names {
    fn lookup(&self, name: &str, grant: &Grant, until: Instant) -> Result<Vec<IpAddr>> {
        require(grant.valid() && Instant::now() < until)?;
        match name {
            "trail.test" | "lake.test" => Ok(vec![netlab::PUBLIC]),
            _ => {
                eprintln!("private relay unexpected name");
                Err(ErrorKind::PermissionDenied.into())
            }
        }
    }
}

pub(super) fn start(net: &File) -> Result<Server> {
    let mut cmd = Command::new("/proc/self/exe");
    let parent = process::id() as libc::pid_t;
    let fd = net.as_raw_fd();
    let (mut ready, send) = UnixStream::pair()?;
    ready.set_read_timeout(Some(Duration::from_secs(8)))?;
    cmd.arg("--local-relay-fixture")
        .env_clear()
        .stdin(Stdio::null())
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
    let child = Server(cmd.spawn()?);
    drop(cmd);
    let mut ok = [0];
    ready.read_exact(&mut ok)?;
    require(ok == *b"R")?;
    Ok(child)
}

fn server() -> Result<Server> {
    let mut cmd = Command::new("/usr/bin/openssl");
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
    let mut server = Server(cmd.spawn()?);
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
    netlab::setup()?;
    let _site = server()?;
    let mut user = Consent::default();
    user.dialog(Dialog::FirstUse, b"A\0")?;
    let grant = user.grant(Client::Browser)?;
    netlab::drop_identity(grant.uid())?;
    // SAFETY: the credential change cleared the original death signal.
    check(unsafe { libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL) })?;
    require(unsafe { libc::getppid() } == parent)?;
    let service = Relay::start(netlab::routes()?, grant, Arc::new(Names))?;
    std::io::stdout().write_all(b"R")?;
    std::io::stdout().flush()?;
    eprintln!("isolated relay ready");
    for stream in listener.incoming() {
        if let Err(e) = service.browser(stream?) {
            eprintln!("private relay refused {:?}", e.kind());
        }
    }
    Ok(())
}
