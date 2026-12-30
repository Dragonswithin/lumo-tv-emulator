// SPDX-License-Identifier: GPL-2.0-or-later
//! Disposable ARM guest. The idle relay must exit on guard EOF alone.
#[path = "browse/netlab.rs"]
mod netlab;

use lumo_desktop::network::{Client, Consent, Dialog, Grant, Relay, Resolver, firewall};
use netlab::require;
use std::io::{self, Error, ErrorKind, Read, Write};
use std::net::{IpAddr, Ipv4Addr, TcpListener};
use std::os::fd::{AsFd, OwnedFd};
use std::os::unix::{net::UnixStream, process::ExitStatusExt};
use std::process::{self, Command, ExitStatus, Stdio};
use std::sync::Arc;
use std::time::{Duration, Instant};

const LIMIT: Duration = Duration::from_secs(2);

struct NoDns;
impl Resolver for NoDns {
    fn lookup(&self, _: &str, _: &Grant, _: Instant) -> io::Result<Vec<IpAddr>> {
        Err(ErrorKind::PermissionDenied.into())
    }
}

fn watchdog(seconds: u32) {
    // SAFETY: an independent deadline in each single-threaded test child.
    // Signal termination always fails the probe. No parent-death signal.
    unsafe {
        libc::signal(libc::SIGALRM, libc::SIG_DFL);
        libc::alarm(seconds);
    }
}

fn worker() -> io::Result<()> {
    watchdog(4);
    let control = UnixStream::from(io::stdin().as_fd().try_clone_to_owned()?);
    let grant = Grant::receive(Client::Browser, control)?;
    require(grant.uid() == firewall::INTERNET_UID)?;
    netlab::drop_identity(grant.uid())?;
    let _relay = Relay::start(netlab::routes()?, grant.clone(), Arc::new(NoDns))?;
    let idle = TcpListener::bind((Ipv4Addr::LOCALHOST, 0))?;
    require(grant.valid())?;
    io::stdout().write_all(&process::id().to_ne_bytes())?;
    io::stdout().flush()?;
    require(!grant.wait(idle.as_fd())? && !grant.valid())
}

fn guard() -> io::Result<()> {
    watchdog(5);
    let mut user = Consent::default();
    require(user.channel(Client::Browser).is_err())?;
    require(user.dialog(Dialog::FirstUse, b"A\0")? == [b'S', 1])?;
    let channel = user.channel(Client::Browser)?;
    let mut relay = Command::new("/proc/self/exe")
        .env_clear()
        .arg("--worker")
        .stdin(Stdio::from(OwnedFd::from(channel)))
        .spawn()?;
    let mut command = [0];
    io::stdin().read_exact(&mut command)?;
    require(command == *b"R" && relay.try_wait()?.is_none())?;
    require(user.dialog(Dialog::Settings, b"S\0")? == [b'S', 0])?;
    // Keep this guard alive until the worker acknowledges revocation by exiting.
    require(relay.wait()?.success())
}

fn probe(kill: bool) -> io::Result<()> {
    let (mut ready, send) = UnixStream::pair()?;
    ready.set_read_timeout(Some(LIMIT))?;
    let mut guard = Command::new("/proc/self/exe")
        .env_clear()
        .arg("--guard")
        .stdin(Stdio::piped())
        .stdout(Stdio::from(OwnedFd::from(send)))
        .spawn()?;
    // Only the worker sends a PID, after starting the relay and listener.
    let mut bytes = [0; 4];
    let started = ready.read_exact(&mut bytes);
    let pid = i32::from_ne_bytes(bytes);
    std::thread::sleep(Duration::from_millis(50));
    let start = Instant::now();
    let action = started.and_then(|()| {
        if kill {
            guard.kill()
        } else {
            guard.stdin.take().unwrap().write_all(b"R")
        }
    });
    // wait closes the command pipe even on startup failure. Once the guard
    // is reaped, the only possible child is its adopted, alarm-bounded worker.
    let status = guard.wait()?;
    let mut raw = 0;
    // SAFETY: this single-threaded driver spawns one tree at a time.
    let adopted = unsafe { libc::waitpid(-1, &mut raw, 0) };
    let no_child = adopted < 0 && Error::last_os_error().raw_os_error() == Some(libc::ECHILD);
    let elapsed = start.elapsed();
    let event = if kill { "guard-killed" } else { "revoked" };
    eprintln!(
        "event={event} worker={pid} guard={status} adopted={adopted} raw={raw} elapsed_us={}",
        elapsed.as_micros()
    );
    action?;
    require(pid > 1 && elapsed < LIMIT)?;
    if kill {
        require(status.signal() == Some(libc::SIGKILL))?;
        require(adopted == pid && ExitStatus::from_raw(raw).success())
    } else {
        require(status.success() && no_child)
    }
}

fn main() -> io::Result<()> {
    require(
        cfg!(all(target_arch = "arm", target_endian = "little"))
            && std::fs::read_to_string("/proc/sys/kernel/osrelease")?.trim() == "3.10.0",
    )?;
    let args: Vec<_> = std::env::args().skip(1).collect();
    match args.as_slice() {
        [] => {
            // Both trees inherit this private namespace and both firewall families.
            netlab::setup()?;
            // SAFETY: only this disposable driver adopts orphaned descendants.
            if unsafe { libc::prctl(libc::PR_SET_CHILD_SUBREAPER, 1, 0, 0, 0) } != 0 {
                return Err(Error::last_os_error());
            }
            probe(false)?;
            probe(true)
        }
        [arg] if arg == "--guard" => guard(),
        [arg] if arg == "--worker" => worker(),
        _ => Err(ErrorKind::InvalidInput.into()),
    }
}
