// SPDX-License-Identifier: GPL-2.0-or-later
use super::*;
pub(super) fn mount(at: &CStr, kind: &CStr, flags: libc::c_ulong, options: &CStr) -> Result<()> {
    // SAFETY: all arguments remain live. The bind mount's source is itself.
    let source = if flags & libc::MS_BIND != 0 { at } else { kind };
    check(unsafe {
        libc::mount(
            source.as_ptr(),
            at.as_ptr(),
            kind.as_ptr(),
            flags,
            options.as_ptr().cast(),
        )
    })
}

// The installer provides an empty, root-owned directory. Its parent is
// root-owned and cannot be renamed or modified by the desktop account.
// Never walk, copy or change ownership of any existing user files.
fn private_home() -> Result<()> {
    const HOME: &str = "home/Home";
    let meta = fs::symlink_metadata(HOME)?;
    if !meta.is_dir() {
        return Err(ErrorKind::PermissionDenied.into());
    }
    let first = match (meta.uid(), meta.gid()) {
        (0, 0) if fs::read_dir(HOME)?.next().is_none() => true,
        (USER, USER) => false,
        _ => return Err(ErrorKind::PermissionDenied.into()),
    };

    // The parent is a read-only bind on the writable installation. Only
    // this nested mount becomes writable. Its settings die with the session.
    mount(c"home/Home", c"none", libc::MS_BIND, c"")?;
    mount(
        c"home/Home",
        c"none",
        libc::MS_BIND | libc::MS_REMOUNT | PRIVATE,
        c"",
    )?;
    let dir = File::options()
        .read(true)
        .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW)
        .open(HOME)?;
    let current = dir.metadata()?;
    if (current.dev(), current.ino()) != (meta.dev(), meta.ino()) {
        return Err(ErrorKind::PermissionDenied.into());
    }
    // SAFETY: the checked descriptor pins the directory, including while
    // it is handed to its new owner. The restrictive mode is set first.
    unsafe {
        check(libc::fchmod(dir.as_raw_fd(), 0o700))?;
        if first {
            check(libc::fchown(dir.as_raw_fd(), USER, USER))?;
        }
    }
    let ready = dir.metadata()?;
    if (ready.uid(), ready.gid(), ready.mode() & 0o7777) != (USER, USER, 0o700) {
        return Err(ErrorKind::PermissionDenied.into());
    }
    Ok(())
}

pub(super) fn prepare(root: &Path, limit: u32) -> Result<(Group, File)> {
    // SAFETY: early startup of the dedicated single-threaded monitor.
    unsafe {
        libc::umask(0);
        check(libc::unshare(
            libc::CLONE_NEWNS | libc::CLONE_NEWIPC | libc::CLONE_NEWPID | libc::CLONE_NEWNET,
        ))?;
    }
    mount(c"/", c"none", libc::MS_PRIVATE | libc::MS_REC, c"")?;
    if fs::canonicalize(root)? != root {
        return Err(ErrorKind::InvalidInput.into());
    }
    env::set_current_dir(root)?;
    // Nonrecursive bind excludes any unrelated submounts of the installation.
    mount(c".", c"none", libc::MS_BIND, c"")?;
    env::set_current_dir(root)?;
    mount(
        c".",
        c"none",
        libc::MS_BIND | libc::MS_REMOUNT | libc::MS_RDONLY | libc::MS_NOSUID | libc::MS_NODEV,
        c"",
    )?;
    for dir in [".", "dev", "proc", "tmp", "run", "home"] {
        let meta = fs::symlink_metadata(dir)?;
        if !meta.is_dir()
            || meta.uid() != 0
            || (matches!(dir, "." | "home") && meta.mode() & 0o022 != 0)
            || (dir == "home" && meta.gid() != 0)
        {
            return Err(ErrorKind::PermissionDenied.into());
        }
    }
    let group = Group::new(limit)?;
    mount(c"dev", c"tmpfs", QUIET, c"mode=755")?;
    for (path, minor) in [
        (c"dev/null", 3),
        (c"dev/zero", 5),
        (c"dev/full", 7),
        (c"dev/random", 8),
        (c"dev/urandom", 9),
    ] {
        // SAFETY: constant relative names under our new /dev only.
        check(unsafe {
            libc::mknod(
                path.as_ptr(),
                libc::S_IFCHR | 0o666,
                libc::makedev(1, minor),
            )
        })?;
    }
    fs::create_dir("dev/pts")?;
    mount(
        c"dev/pts",
        c"devpts",
        QUIET,
        c"newinstance,ptmxmode=0666,mode=620,gid=5",
    )?;
    if Path::new("dev/pts/ptmx").try_exists()? {
        symlink("pts/ptmx", "dev/ptmx")?;
    } else {
        // The TV's 3.10 also has the older devpts layout. Access to a
        // slave remains restricted to its owner and the tty group.
        check(unsafe {
            libc::mknod(
                c"dev/ptmx".as_ptr(),
                libc::S_IFCHR | 0o666,
                libc::makedev(5, 2),
            )
        })?;
    }
    // setsid() detaches the former controlling terminal before dropping rights.
    check(unsafe {
        libc::mknod(
            c"dev/tty".as_ptr(),
            libc::S_IFCHR | 0o666,
            libc::makedev(5, 0),
        )
    })?;
    symlink("/proc/self/fd", "dev/fd")?;
    fs::create_dir("dev/shm")?;
    mount(c"dev/shm", c"tmpfs", PRIVATE, c"mode=1777")?;
    mount(c"tmp", c"tmpfs", PRIVATE, c"mode=1777")?;
    mount(c"run", c"tmpfs", PRIVATE, c"mode=755")?;
    fs::DirBuilder::new().mode(0o700).create("run/user")?;
    chown("run/user", Some(USER), Some(USER))?;
    private_home()?;
    Ok(group)
}

/// The optional test sshd and its client live together in the already
/// unshared network namespace. No interface or route leads out of it.
pub(super) fn test_loopback() -> Result<()> {
    use std::os::fd::FromRawFd;
    // SAFETY: zeroed ifreq contains only integer fields/opaque union;
    // the kernel reads a fixed NUL-terminated name and sets ifr_flags.
    unsafe {
        let sock = libc::socket(libc::AF_INET, libc::SOCK_DGRAM | libc::SOCK_CLOEXEC, 0);
        check(sock)?;
        let owned = OwnedFd::from_raw_fd(sock);
        let mut nic: libc::ifreq = std::mem::zeroed();
        nic.ifr_name[..2].copy_from_slice(&[b'l' as _, b'o' as _]);
        check(libc::ioctl(
            owned.as_raw_fd(),
            libc::SIOCGIFFLAGS as _,
            &mut nic,
        ))?;
        nic.ifr_ifru.ifru_flags |= libc::IFF_UP as i16;
        check(libc::ioctl(
            owned.as_raw_fd(),
            libc::SIOCSIFFLAGS as _,
            &nic,
        ))
    }
}

// No allocation or locks between fork and exec.
pub(super) fn enter(
    tasks: RawFd,
    freezer: RawFd,
    watch: RawFd,
    writer: RawFd,
    pcm: Option<RawFd>,
) -> Result<()> {
    crate::policy::oom()?;
    mount(c"proc", c"proc", PRIVATE | libc::MS_RDONLY, c"")?;
    // SAFETY: only process-local changes and writes to our own cgroup.
    unsafe {
        if libc::write(tasks, c"0".as_ptr().cast(), 1) != 1
            || libc::write(freezer, c"0".as_ptr().cast(), 1) != 1
        {
            return Err(Error::last_os_error());
        }
        check(libc::setsid())?;
        check(libc::chroot(c".".as_ptr()))?;
        check(libc::chdir(c"/home/Home".as_ptr()))?;
        check(libc::prctl(libc::PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))?;
        crate::policy::protect()?;
        check(libc::setgroups(0, std::ptr::null()))?;
        check(libc::setgid(USER))?;
        check(libc::setuid(USER))?;
        libc::umask(0o077);
        // Credential changes clear PDEATHSIG. Re-arm after them. The pipe
        // covers the race before prctl since getppid() in a new PID ns is 0.
        // Until exec, even CLOEXEC ends are still open in this process.
        check(libc::close(writer))?;
        check(libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL))?;
        let mut fd = libc::pollfd {
            fd: watch,
            events: libc::POLLIN,
            revents: 0,
        };
        if libc::poll(&mut fd, 1, 0) != 0
            || libc::getpid() != 1
            || libc::geteuid() != USER
            || libc::getegid() != USER
        {
            return Err(Error::from_raw_os_error(libc::EPERM));
        }
    }
    if let Some(fd) = pcm {
        inherit(fd)?;
    }
    Ok(())
}
