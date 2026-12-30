// SPDX-License-Identifier: GPL-2.0-or-later
//! Only in the disposable 3.10 ARM guest. Stage this same ARM binary as
//! /data/policy and /data/desktop/usr/local/bin/policy and run
//! /data/policy /data/desktop. No network traffic or external targets.
use lumo_desktop::session::{self, Session};
use std::fs;
use std::io::{Error, ErrorKind, Read, Result, Write};
use std::os::unix::process::ExitStatusExt;
use std::path::Path;
use std::process::Command;
use std::time::Duration;

const CHILD: &str = "/usr/local/bin/policy";
const LIMIT_MIB: u32 = 32;

fn require(ok: bool) -> Result<()> {
    if !ok {
        return Err(ErrorKind::PermissionDenied.into());
    }
    Ok(())
}

fn in_session(init: bool) -> Result<()> {
    // SAFETY: process-local identity and policy queries only.
    unsafe {
        require((libc::getpid() == 1) == init && libc::geteuid() == session::USER)?;
        require(libc::prctl(libc::PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) == 1)?;
        require(libc::prctl(libc::PR_GET_SECCOMP, 0, 0, 0, 0) == 2)?;
    }
    require(fs::read_to_string("/proc/self/oom_score_adj")?.trim() == "500")?;
    require(
        fs::read_to_string("/proc/self/cgroup")?
            .lines()
            .any(|s| s.ends_with(":memory:/lumo-desktop")),
    )
}

fn refuse(name: &str, nr: libc::c_long, args: [libc::c_long; 6]) -> Result<()> {
    let [a, b, c, d, e, f] = args;
    // SAFETY: only the fixed invalid-argument cases below. No process,
    // file, key, module, device or external address is referenced.
    let n = unsafe { libc::syscall(nr, a, b, c, d, e, f) };
    let error = Error::last_os_error();
    if n != -1 || error.raw_os_error() != Some(libc::EACCES) {
        return Err(Error::other(format!("{name} returned {n}, {error}")));
    }
    Ok(())
}

fn checks() -> Result<()> {
    in_session(true)?;
    use libc::c_long;
    // Null names and buffers, invalid IDs, descriptors, flags and magic
    // values are harmless even if an individual rule is missing.
    let cases = [
        ("ptrace", libc::SYS_ptrace, [-1, -1, 0, 0, 0, 0]),
        (
            "process_vm_readv",
            libc::SYS_process_vm_readv,
            [-1, 0, 0, 0, 0, -1],
        ),
        (
            "process_vm_writev",
            libc::SYS_process_vm_writev,
            [-1, 0, 0, 0, 0, -1],
        ),
        ("mount", libc::SYS_mount, [0; 6]),
        ("umount", libc::SYS_umount2, [0; 6]),
        ("pivot_root", libc::SYS_pivot_root, [0; 6]),
        ("unshare", libc::SYS_unshare, [-1, 0, 0, 0, 0, 0]),
        ("setns", libc::SYS_setns, [-1, -1, 0, 0, 0, 0]),
        ("keyctl", libc::SYS_keyctl, [-1, 0, 0, 0, 0, 0]),
        ("add_key", libc::SYS_add_key, [0; 6]),
        ("request_key", libc::SYS_request_key, [0; 6]),
        (
            "perf_event_open",
            libc::SYS_perf_event_open,
            [0, -1, -1, -1, -1, 0],
        ),
        ("init_module", libc::SYS_init_module, [0; 6]),
        ("finit_module", libc::SYS_finit_module, [-1, 0, -1, 0, 0, 0]),
        (
            "delete_module",
            libc::SYS_delete_module,
            [0, -1, 0, 0, 0, 0],
        ),
        ("kexec_load", libc::SYS_kexec_load, [0, -1, 0, -1, 0, 0]),
        ("reboot", libc::SYS_reboot, [0; 6]),
        ("swapon", libc::SYS_swapon, [0, -1, 0, 0, 0, 0]),
        ("swapoff", libc::SYS_swapoff, [0; 6]),
    ];
    for (name, nr, args) in cases {
        refuse(name, nr, args)?;
    }
    let flags = [
        ("mount", libc::CLONE_NEWNS),
        ("host", libc::CLONE_NEWUTS),
        ("ipc", libc::CLONE_NEWIPC),
        ("user", libc::CLONE_NEWUSER),
        ("pid", libc::CLONE_NEWPID),
        ("network", libc::CLONE_NEWNET),
        ("cgroup", libc::CLONE_NEWCGROUP),
        ("time", libc::CLONE_NEWTIME),
    ];
    for (name, flag) in flags {
        // SIGHAND without VM is invalid even without the filter.
        let arg = (flag | libc::CLONE_SIGHAND) as c_long;
        refuse(name, libc::SYS_clone, [arg, 0, 0, 0, 0, 0])?;
    }
    for (name, family) in [
        ("netlink route", libc::AF_NETLINK),
        ("packet", libc::AF_PACKET),
        ("bluetooth", libc::AF_BLUETOOTH),
        ("unknown socket", -1),
    ] {
        refuse(name, libc::SYS_socket, [family as c_long, -1, 0, 0, 0, 0])?;
    }
    println!(
        "EACCES on {} system calls, {} namespace flags, four excluded socket families",
        cases.len(),
        flags.len()
    );

    // Actual sockets have no addresses and never connect or send.
    for family in [libc::AF_UNIX, libc::AF_INET, libc::AF_INET6] {
        // SAFETY: a new unbound datagram socket, closed on the same path.
        let fd = unsafe { libc::socket(family, libc::SOCK_DGRAM | libc::SOCK_CLOEXEC, 0) };
        if fd < 0 {
            let error = Error::last_os_error();
            if error.raw_os_error() != Some(libc::EAFNOSUPPORT) {
                return Err(error);
            }
            println!("socket family {family} unsupported by kernel");
        } else {
            unsafe {
                libc::close(fd);
            }
            println!("socket family {family} opened and closed");
        }
    }
    // Threads share PID 1. The separate allocator below has its own PID.
    let t = std::thread::Builder::new().spawn(|| in_session(true))?;
    t.join().map_err(|_| Error::other("thread failed"))??;
    println!("ordinary thread inherited policy, oom_score_adj 500");
    let status = Command::new(CHILD).arg("--allocate").status()?;
    if status.signal() != Some(libc::SIGKILL) {
        return Err(Error::other(format!(
            "expected bounded child OOM, received {status}"
        )));
    }
    require(Command::new("/bin/true").status()?.success())?;
    println!("allocation child killed, session still runs");
    Ok(())
}

fn pressure() -> Result<()> {
    in_session(false)?;
    // No unbounded allocation. Keep at most twice the verified 32 MiB
    // limit and touch every guest page, so reservation alone cannot pass.
    let mut held = Vec::new();
    println!("bounded allocation worker ready");
    std::io::stdout().flush()?;
    for _ in 0..2 * LIMIT_MIB {
        let mut bytes = vec![0u8; 1024 * 1024];
        for p in bytes.iter_mut().step_by(4096) {
            *p = 1;
        }
        held.push(bytes);
        std::hint::black_box(&held);
    }
    Err(Error::other("worker reached its safety bound"))
}

fn main() -> Result<()> {
    require(
        cfg!(all(target_arch = "arm", target_endian = "little"))
            && fs::read_to_string("/proc/sys/kernel/osrelease")?.starts_with("3.10."),
    )?;
    session::supervise()?;
    let arg = std::env::args().nth(1).ok_or(ErrorKind::InvalidInput)?;
    if arg == "--checks" || arg == "--allocate" {
        let result = if arg == "--checks" {
            checks()
        } else {
            pressure()
        };
        if let Err(e) = &result {
            println!("guest policy control failed: {e}");
        }
        return result;
    }
    require(arg == "/data/desktop")?;
    let original = fs::read_to_string("/proc/self/oom_score_adj")?;
    let mut owner = Session::spawn(Path::new(&arg), LIMIT_MIB, &[CHILD, "--checks"])?;
    let channel = owner.channel();
    channel.set_read_timeout(Some(Duration::from_secs(45)))?;
    let mut log = String::new();
    channel.take(4096).read_to_string(&mut log)?;
    print!("{log}");
    let status = owner.wait()?;
    if !status.success()
        || !log.contains("bounded allocation worker ready")
        || !log.contains("allocation child killed, session still runs")
    {
        return Err(Error::other(format!("policy control failed, {status}")));
    }
    require(fs::read_to_string("/proc/self/oom_score_adj")? == original)?;
    println!("guest owner survived with original OOM score");
    Ok(())
}
