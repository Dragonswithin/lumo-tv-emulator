// SPDX-License-Identifier: GPL-2.0-or-later
//! One expendable process per uncached name. The guard owns the deadline
//! and both firewall rulesets. This child has no filesystem calls after
//! initialization and cannot pass descriptors back to the guard.
use super::{LIMIT, Pinned, UID, transport, valid_name, wire};
use std::fs::{self, File};
use std::io::{self, Error, ErrorKind};
use std::net::IpAddr;
use std::os::fd::{OwnedFd, RawFd};
use std::os::unix::process::CommandExt;
use std::process::{self, Child, Command, Stdio};
use std::time::{Duration, Instant};

pub(super) fn spawn(pin: &Pinned, name: &str) -> io::Result<(Child, OwnedFd)> {
    if !cfg!(all(target_arch = "arm", target_endian = "little")) || !valid_name(name) {
        return Err(ErrorKind::PermissionDenied.into());
    }
    let [guard, worker] = wire::pair()?;
    let [v4, v6] = pin.routes.families();
    // Enqueue before spawning. No child exists to reap if this fails and
    // the nonblocking receiver will always find its one complete packet.
    let mut request = vec![u8::from(v4), u8::from(v6)];
    request.extend(format!("{} {name}", pin.server).bytes());
    wire::send(&guard, &request)?;

    let parent = process::id() as libc::pid_t;
    let mut cmd = Command::new("/proc/self/exe");
    cmd.arg("--desktop-lookup")
        .env_clear()
        .current_dir("/")
        .stdin(Stdio::from(worker))
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .gid(UID)
        .uid(UID); // Command also clears supplementary groups. Verify after exec.
    // SAFETY: only syscalls in this post-fork hook. Credential changes
    // clear PDEATHSIG, so arm it here after Command drops privileges.
    unsafe {
        cmd.pre_exec(move || {
            if libc::prctl(libc::PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0
                || libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL, 0, 0, 0) != 0
            {
                return Err(Error::last_os_error());
            }
            if libc::getppid() != parent {
                return Err(Error::from_raw_os_error(libc::ECHILD));
            }
            Ok(())
        });
    }
    Ok((cmd.spawn()?, guard))
}

fn isolate() -> io::Result<()> {
    let mut peer = libc::ucred {
        pid: 0,
        uid: UID,
        gid: UID,
    };
    let mut len = size_of_val(&peer) as libc::socklen_t;
    let mut signal = 0_i32;
    // SAFETY: read current credentials and socket metadata into live
    // buffers. Disable dumps before touching the request or DNS data.
    let ok = unsafe {
        libc::getuid() == UID
            && libc::geteuid() == UID
            && libc::getgid() == UID
            && libc::getegid() == UID
            && libc::getgroups(0, std::ptr::null_mut()) == 0
            && libc::prctl(libc::PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1
            && libc::prctl(libc::PR_GET_PDEATHSIG, &raw mut signal, 0, 0, 0) == 0
            && signal == libc::SIGKILL
            && libc::prctl(libc::PR_SET_DUMPABLE, 0, 0, 0, 0) == 0
            && libc::getsockopt(
                0,
                libc::SOL_SOCKET,
                libc::SO_PEERCRED,
                (&raw mut peer).cast(),
                &mut len,
            ) == 0
            && len as usize == size_of_val(&peer)
            && peer.uid == 0
            && peer.pid > 0
            && peer.pid == libc::getppid()
    };
    if !ok {
        return Err(ErrorKind::PermissionDenied.into());
    }
    // Re-exec is single-threaded. Finish enumerating before closing so
    // the directory iterator can release its own descriptor normally.
    let mut extra = Vec::new();
    for entry in fs::read_dir("/proc/self/fd")? {
        let fd = entry?
            .file_name()
            .to_str()
            .and_then(|s| s.parse::<RawFd>().ok())
            .ok_or(ErrorKind::InvalidData)?;
        if fd > 2 {
            extra.push(fd);
        }
    }
    for fd in extra {
        // SAFETY: only inherited descriptors and the already closed
        // directory can be in this list. No other opens during cleanup.
        if unsafe { libc::close(fd) } < 0 {
            let error = Error::last_os_error();
            if error.raw_os_error() != Some(libc::EBADF) {
                return Err(error);
            }
        }
    }
    Ok(())
}

/// Dispatch --desktop-lookup at the very start of the executable.
pub fn worker() -> io::Result<()> {
    isolate()?;
    let mut random = File::open("/dev/urandom")?;
    restrict()?;
    let channel = io::stdin();
    let request = wire::read(&channel)?;
    let bad = ErrorKind::InvalidData;
    let [a @ 0..=1, aaaa @ 0..=1, text @ ..] = request.as_slice() else {
        return Err(bad.into());
    };
    let (server, name) = std::str::from_utf8(text)
        .map_err(|_| bad)?
        .split_once(' ')
        .ok_or(bad)?;
    let answer = transport::resolve(
        server.parse::<IpAddr>().map_err(|_| bad)?,
        [*a == 1, *aaaa == 1],
        name,
        &mut random,
        Instant::now() + LIMIT - Duration::from_millis(100),
    )?;
    wire::send(&channel, &wire::encode(&answer))
}

#[cfg(not(all(target_arch = "arm", target_endian = "little")))]
fn restrict() -> io::Result<()> {
    Err(ErrorKind::Unsupported.into())
}

#[cfg(all(target_arch = "arm", target_endian = "little"))]
fn restrict() -> io::Result<()> {
    use libc::{
        BPF_ABS, BPF_JEQ, BPF_JMP, BPF_K, BPF_LD, BPF_RET, BPF_W, seccomp_data, sock_filter,
    };
    use std::mem::offset_of;

    const fn load(offset: usize) -> sock_filter {
        sock_filter {
            code: (BPF_LD | BPF_W | BPF_ABS) as u16,
            jt: 0,
            jf: 0,
            k: offset as u32,
        }
    }
    const fn eq(k: u32, jt: u8, jf: u8) -> sock_filter {
        sock_filter {
            code: (BPF_JMP | BPF_JEQ | BPF_K) as u16,
            jt,
            jf,
            k,
        }
    }
    const fn ret(k: u32) -> sock_filter {
        sock_filter {
            code: (BPF_RET | BPF_K) as u16,
            jt: 0,
            jf: 0,
            k,
        }
    }
    const ARGS: usize = offset_of!(seccomp_data, args);
    const FLAGS: i32 = libc::SOCK_CLOEXEC | libc::SOCK_NONBLOCK;
    const DENY: sock_filter = ret(libc::SECCOMP_RET_ERRNO | libc::EACCES as u32);
    const ALLOW: sock_filter = ret(libc::SECCOMP_RET_ALLOW);
    macro_rules! rules {
        ($($nr:ident),+ $(,)?) => {
            &[
                load(offset_of!(seccomp_data, arch)),
                eq(0x4000_0028, 1, 0), // little-endian ARM EABI
                ret(libc::SECCOMP_RET_KILL),
                load(offset_of!(seccomp_data, nr)),
                $(eq(libc::$nr as u32, 0, 1), ALLOW,)+
                // ARM clock_gettime64. Preserve 3.10's ENOSYS for musl.
                eq(403, 0, 1),
                ret(libc::SECCOMP_RET_ERRNO | libc::ENOSYS as u32),
                eq(libc::SYS_socket as u32, 1, 0),
                DENY,
                load(ARGS),
                eq(libc::AF_INET as u32, 2, 0),
                eq(libc::AF_INET6 as u32, 1, 0),
                DENY,
                load(ARGS + 8),
                eq((libc::SOCK_STREAM | FLAGS) as u32, 2, 0),
                eq((libc::SOCK_DGRAM | FLAGS) as u32, 1, 0),
                DENY,
                load(ARGS + 16),
                eq(0, 1, 0),
                DENY,
                ALLOW,
            ]
        };
    }
    const RULES: &[sock_filter] = rules![
        SYS_read,
        SYS_write,
        SYS_close,
        SYS_brk,
        SYS_mmap2,
        SYS_mremap,
        SYS_madvise,
        SYS_munmap,
        SYS_futex,
        SYS_sigreturn,
        SYS_rt_sigreturn,
        SYS_clock_gettime,
        SYS_poll,
        SYS_bind,
        SYS_connect,
        SYS_getsockopt,
        SYS_send,
        SYS_sendto,
        SYS_recv,
        SYS_recvfrom,
        SYS_exit,
        SYS_exit_group,
    ];
    let program = libc::sock_fprog {
        len: RULES.len() as u16,
        filter: RULES.as_ptr().cast_mut(),
    };
    // SAFETY: the kernel copies the constant program during prctl.
    if unsafe {
        libc::prctl(
            libc::PR_SET_SECCOMP,
            libc::SECCOMP_MODE_FILTER as libc::c_ulong,
            &raw const program,
            0,
            0,
        )
    } != 0
    {
        return Err(Error::last_os_error());
    }
    Ok(())
}
