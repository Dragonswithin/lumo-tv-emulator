// SPDX-License-Identifier: GPL-2.0-or-later
//! Synthetic --https only. The listener was bound in NET's loopback
//! namespace. The guard and the relay now live with the local DNS and
//! HTTPS fixtures in a second namespace, with no outside interfaces.
use crate::{
    dns_fixture,
    netlab::{self, require},
};
use lumo_desktop::network::{
    Client, Consent, Dialog, Grant, Relay, address::Routes, dns, firewall,
};
use std::io::{self, Error, ErrorKind, Read, Write};
use std::net::{Ipv4Addr, TcpListener};
use std::os::fd::{AsFd, AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::{net::UnixStream, process::CommandExt};
use std::process::{Command, Stdio};
use std::sync::Arc;
use std::time::Duration;

fn routes() -> io::Result<Routes> {
    Routes::new(
        &[netlab::TV, netlab::TV6],
        &[(netlab::TV, 24), (netlab::TV6, 64)],
        [true, false],
    )
}

fn approval() -> io::Result<Grant> {
    dns_fixture::private_guest()?;
    let input = UnixStream::from(io::stdin().as_fd().try_clone_to_owned()?);
    let grant = Grant::receive(Client::Browser, input)?;
    require(grant.uid() == firewall::INTERNET_UID)?;
    Ok(grant)
}

pub(super) fn serve(listener: TcpListener) -> io::Result<()> {
    let grant = approval()?;
    let site = dns_fixture::start()?;
    let (guard, [first, second]) =
        dns::Guard::start(dns::Pinned::new(&routes()?, netlab::HOME)?, &grant)?;
    // The DNS guard receives the original control endpoint and mirrors
    // only an Internet-only grant to the separate, unprivileged relay.
    let mut local = Consent::default();
    local.dialog(Dialog::FirstUse, b"A\0")?;
    let (mut ready, signal) = UnixStream::pair()?;
    ready.set_read_timeout(Some(Duration::from_secs(4)))?;
    let fds = [listener.as_raw_fd(), first.as_raw_fd(), second.as_raw_fd()];
    let mut cmd = Command::new("/proc/self/exe");
    cmd.arg("--local-dns-relay")
        .args(fds.map(|fd| fd.to_string()))
        .env_clear()
        .stdin(Stdio::from(OwnedFd::from(local.channel(Client::Browser)?)))
        .stdout(Stdio::from(OwnedFd::from(signal)));
    // SAFETY: the descriptors above are owned across spawn. Change
    // inheritance only for these three, in the private fork child.
    unsafe {
        cmd.pre_exec(move || {
            for fd in fds {
                if libc::fcntl(fd, libc::F_SETFD, 0) != 0 {
                    return Err(Error::last_os_error());
                }
            }
            Ok(())
        });
    }
    require(grant.valid())?;
    let mut child = cmd.spawn()?;
    drop((cmd, first, second, listener));
    let result = (|| {
        let mut byte = [0];
        ready.read_exact(&mut byte)?;
        require(byte == *b"R" && grant.valid())?;
        io::stdout().write_all(b"R")?;
        io::stdout().flush()?;
        require(!grant.wait(ready.as_fd())?)
    })();
    local.invalidate();
    if result.is_err() {
        let _ = child.kill();
    }
    let status = child.wait()?;
    let count = guard.launched();
    drop(guard);
    let (peak, reaped, max_kib) = dns::fixture_usage();
    let distinct = (0..40)
        .filter(|n| site.count(&format!("many{n}.test"), false) > 0)
        .count();
    eprintln!(
        "dns images={distinct} page={} queries={} alternate={} children={count} reaped={reaped} peak_children={peak} max_child_rss_kib={max_kib} relay={status}",
        site.count("trail.test", false),
        site.total(),
        site.wrong_server()
    );
    result?;
    require(
        status.success()
            && (1..=2).contains(&peak)
            && count == reaped
            && max_kib > 0
            && distinct == 40
            && site.count("trail.test", false) == 1
            && site.total() == 41
            && site.tcp() == 0
            && site.wrong_server() == 0
            && count == 41,
    )?;
    eprintln!("dns guard complete");
    Ok(())
}

pub(super) fn relay() -> io::Result<()> {
    let grant = approval()?;
    // SAFETY: fixed descriptors inherited from this test's guard.
    let parent = unsafe { libc::getppid() };
    require(parent > 1)?;
    netlab::drop_identity(grant.uid())?;
    // SAFETY: drop_identity cleared the death signal.
    require(unsafe {
        libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL, 0, 0, 0) == 0
            && libc::getppid() == parent
    })?;
    let mut args = std::env::args().skip(2);
    let mut take = || -> io::Result<OwnedFd> {
        let raw = args
            .next()
            .and_then(|n| n.parse::<i32>().ok())
            .filter(|&fd| fd > 2)
            .ok_or(ErrorKind::InvalidInput)?;
        // SAFETY: own the duplicate only. The original closes at exit.
        let fd = unsafe { libc::fcntl(raw, libc::F_DUPFD_CLOEXEC, 3) };
        if fd < 0 {
            return Err(Error::last_os_error());
        }
        Ok(unsafe { OwnedFd::from_raw_fd(fd) })
    };
    let listener = TcpListener::from(take()?);
    let endpoint = dns::Endpoint::new([take()?, take()?]);
    require(args.next().is_none() && listener.local_addr()? == (Ipv4Addr::LOCALHOST, 1080).into())?;
    let relay = Relay::start(routes()?, grant.clone(), Arc::new(endpoint))?;
    io::stdout().write_all(b"R")?;
    io::stdout().flush()?;
    while grant.wait(listener.as_fd())? {
        let (stream, _) = listener.accept()?;
        relay.browser(stream)?;
    }
    Ok(())
}
