// SPDX-License-Identifier: GPL-2.0-or-later
//! Disposable ARM guest, synthetic --https controls only. The broker stays
//! in its original namespaces. The child joins just the tab's loopback.
use std::fs::{self, File};
use std::io::{Error, ErrorKind, Result};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
use std::os::unix::fs::MetadataExt;
use std::os::unix::process::CommandExt;
use std::path::Path;
use std::process::{self, Child, Command, Stdio};
use std::time::{Duration, Instant};

const USER: u32 = 7351;
const ROOT: &str = "/data/tls";
const TICK: Duration = Duration::from_millis(20);

#[cfg(feature = "relay-fixture")]
#[path = "adapter.rs"]
pub(super) mod adapter;

pub(super) struct Server(Child, Option<lumo_desktop::network::Consent>);

impl Drop for Server {
    fn drop(&mut self) {
        if let Some(mut guard) = self.1.take() {
            guard.invalidate();
            let end = Instant::now() + Duration::from_millis(350);
            while Instant::now() < end {
                if let Ok(Some(_)) = self.0.try_wait() {
                    return;
                }
                std::thread::sleep(TICK);
            }
            eprintln!("private relay cleanup timeout");
        }
        // The private HTTPS site runs under a different UID after the
        // relay drops privileges. Its PDEATHSIG fires only when the relay
        // exits. Waiting here after EPERM would deadlock that exit.
        if self.0.kill().is_ok() {
            let _ = self.0.wait();
        } else {
            let _ = self.0.try_wait();
        }
    }
}

fn check(value: i32) -> Result<()> {
    if value < 0 {
        Err(Error::last_os_error())
    } else {
        Ok(())
    }
}

// All pre_exec helpers use fixed data and syscalls. Never change interface
// flags. ENETDOWN means the launcher is still bringing up its own loopback.
fn check_loopback() -> Result<()> {
    // SAFETY: a private unbound socket and initialized, NUL-terminated ifreqs.
    unsafe {
        let fd = libc::socket(libc::AF_INET, libc::SOCK_DGRAM | libc::SOCK_CLOEXEC, 0);
        check(fd)?;
        let sock = OwnedFd::from_raw_fd(fd);
        let mut lo: libc::ifreq = std::mem::zeroed();
        lo.ifr_name[..2].copy_from_slice(&[b'l' as _, b'o' as _]);
        check(libc::ioctl(
            sock.as_raw_fd(),
            libc::SIOCGIFFLAGS as _,
            &mut lo,
        ))?;
        let expected = (libc::IFF_LOOPBACK | libc::IFF_UP) as i16;
        if lo.ifr_ifru.ifru_flags & expected != expected {
            return Err(Error::from_raw_os_error(libc::ENETDOWN));
        }
        // This 3.10 kernel can provide a dormant automatic IPv6 tunnel.
        let mut sit: libc::ifreq = std::mem::zeroed();
        sit.ifr_name[..4].copy_from_slice(&[b's' as _, b'i' as _, b't' as _, b'0' as _]);
        if libc::ioctl(sock.as_raw_fd(), libc::SIOCGIFFLAGS as _, &mut sit) < 0 {
            let e = Error::last_os_error();
            if e.raw_os_error() != Some(libc::ENODEV) {
                return Err(e);
            }
        } else if sit.ifr_ifru.ifru_flags & libc::IFF_UP as i16 != 0 {
            return Err(Error::from_raw_os_error(libc::EPERM));
        }
    }
    Ok(())
}

fn enter(net: RawFd, parent: libc::pid_t) -> Result<()> {
    // Use per-task credential syscalls in the single forked child. No
    // synchronization with the multithreaded parent's libc is required.
    #[cfg(not(target_arch = "arm"))]
    use libc::{SYS_setgid as SET_GID, SYS_setgroups as GROUPS, SYS_setuid as SET_UID};
    #[cfg(target_arch = "arm")]
    use libc::{SYS_setgid32 as SET_GID, SYS_setgroups32 as GROUPS, SYS_setuid32 as SET_UID};
    // SAFETY: the caller pins net across spawn. All paths are constants
    // inside a private mount namespace and the fixed synthetic guest tree.
    unsafe {
        check(libc::setns(net, libc::CLONE_NEWNET))?;
        check_loopback()?;
        check(libc::unshare(libc::CLONE_NEWNS))?;
        check(libc::mount(
            c"none".as_ptr(),
            c"/".as_ptr(),
            c"none".as_ptr(),
            libc::MS_REC | libc::MS_PRIVATE,
            std::ptr::null(),
        ))?;
        check(libc::chroot(c"/data/tls".as_ptr()))?;
        check(libc::chdir(c"/www".as_ptr()))?;
        // The 3.10 kernel predates getrandom. Supply only kernel randomness
        // and null in an ephemeral /dev. No test key or config goes there.
        check(libc::mount(
            c"tmpfs".as_ptr(),
            c"/dev".as_ptr(),
            c"tmpfs".as_ptr(),
            libc::MS_NOSUID | libc::MS_NOEXEC,
            c"size=1m,mode=755".as_ptr().cast(),
        ))?;
        libc::umask(0);
        for (name, minor) in [(c"/dev/null", 3), (c"/dev/random", 8), (c"/dev/urandom", 9)] {
            check(libc::mknod(
                name.as_ptr(),
                libc::S_IFCHR | 0o666,
                libc::makedev(1, minor),
            ))?;
        }
        libc::umask(0o077);
        check(libc::prctl(libc::PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))?;
        check(libc::syscall(GROUPS, 0, std::ptr::null::<libc::gid_t>()) as i32)?;
        check(libc::syscall(SET_GID, USER) as i32)?;
        check(libc::syscall(SET_UID, USER) as i32)?;
        // Credential changes clear parent-death notification. Arm it last.
        check(libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL))?;
        if libc::getppid() != parent || libc::geteuid() != USER || libc::getegid() != USER {
            return Err(Error::from_raw_os_error(libc::EPERM));
        }
    }
    Ok(())
}

fn listening(pid: u32) -> Result<bool> {
    let tcp = fs::read_to_string(format!("/proc/{pid}/net/tcp"))?;
    // Little-endian ARM /proc/net/tcp prints 127.0.0.1:8443 like this.
    Ok(tcp.lines().skip(1).any(|row| {
        let mut cols = row.split_ascii_whitespace();
        cols.nth(1) == Some("0100007F:20FB")
            && cols.nth(1) == Some("0A")
            && cols.nth(3) == Some("7351")
    }))
}

pub(super) fn launch(pid: u32) -> Result<Server> {
    // SAFETY: process-local identity only. No host or caller-selected command.
    if !cfg!(all(target_arch = "arm", target_endian = "little"))
        || pid < 2
        || unsafe { libc::geteuid() != 0 }
        || !fs::read_to_string("/proc/sys/kernel/osrelease")?.starts_with("3.10.")
        || fs::canonicalize(ROOT)? != Path::new(ROOT)
    {
        return Err(ErrorKind::PermissionDenied.into());
    }
    for name in [ROOT, "/data/tls/dev", "/data/tls/www"] {
        let meta = fs::symlink_metadata(name)?;
        if meta.uid() != 0 || !meta.is_dir() || meta.mode() & 0o022 != 0 {
            return Err(ErrorKind::PermissionDenied.into());
        }
    }
    let parent = process::id();
    let outer = fs::metadata("/proc/self/ns/net")?.ino();
    let path = format!("/proc/{pid}/ns/net");
    let until = Instant::now() + Duration::from_secs(4);
    let mut server = loop {
        if Instant::now() >= until {
            return Err(Error::new(ErrorKind::TimedOut, "tab loopback unavailable"));
        }
        let net = File::open(&path)?;
        if net.metadata()?.ino() != outer {
            let status = fs::read_to_string(format!("/proc/{pid}/status"))?;
            let interfaces = fs::read_to_string(format!("/proc/{pid}/net/dev"))?;
            if !status.lines().any(|line| {
                line.strip_prefix("PPid:")
                    .and_then(|p| p.trim().parse().ok())
                    == Some(parent)
            }) || !interfaces.lines().skip(2).all(|row| {
                row.split_once(':')
                    .is_some_and(|(n, _)| matches!(n.trim(), "lo" | "sit0"))
            }) || listening(pid)?
            {
                return Err(ErrorKind::PermissionDenied.into());
            }
            #[cfg(feature = "relay-fixture")]
            if cfg!(feature = "relay-fixture") {
                match adapter::start(&net) {
                    Err(e) if e.raw_os_error() == Some(libc::ENETDOWN) => {
                        std::thread::sleep(TICK);
                        continue;
                    }
                    result => return result,
                }
            }
            let mut cmd = Command::new("/usr/bin/openssl");
            cmd.env_clear()
                .args([
                    "s_server",
                    "-4",
                    "-accept",
                    "127.0.0.1:8443",
                    "-WWW",
                    "-quiet",
                    "-cert",
                    "/leaf.pem",
                    "-key",
                    "/leaf.key",
                ])
                .stdin(Stdio::null())
                .stdout(Stdio::null())
                .stderr(Stdio::null());
            let fd = net.as_raw_fd();
            // SAFETY: only the child changes namespaces. net stays live.
            unsafe {
                cmd.pre_exec(move || enter(fd, parent as libc::pid_t));
            }
            match cmd.spawn() {
                Ok(child) => break Server(child, None),
                Err(e) if e.raw_os_error() == Some(libc::ENETDOWN) => (),
                Err(e) => return Err(e),
            }
        }
        std::thread::sleep(TICK);
    };
    let until = Instant::now() + Duration::from_secs(4);
    loop {
        if let Some(status) = server.0.try_wait()? {
            return Err(Error::other(format!("TLS fixture exited {status}")));
        }
        if listening(pid)? {
            return Ok(server);
        }
        if Instant::now() >= until {
            return Err(Error::new(
                ErrorKind::TimedOut,
                "TLS fixture did not listen",
            ));
        }
        std::thread::sleep(TICK);
    }
}
