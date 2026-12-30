// SPDX-License-Identifier: GPL-2.0-or-later
//! Offline desktop session for the ARM guest. The trusted launcher calls
//! supervise() first in main. It supplies a verified, dedicated installation
//! under /data and a fixed command. Neither comes from a desktop client.
//!
//! The launcher stays outside. A fresh single-threaded copy prepares mounts,
//! watches a private control socket and owns the *one* child it can signal.
//! That child is PID 1 inside. Exiting it tears down its entire PID namespace.
//! No cgroup controller, monitor socket or inherited Lumo files reach exec.
//! Only home/Home persists across sessions. Removing this extra or resetting
//! the household must remove its private home too, after stopping the session.
use crate::pcm;
use std::env;
use std::ffi::CStr;
use std::fs::{self, File};
use std::io::{self, Error, ErrorKind, Read, Result, Write};
use std::net::Shutdown;
use std::os::fd::{AsFd, AsRawFd, OwnedFd, RawFd};
use std::os::unix::fs::{DirBuilderExt, MetadataExt, OpenOptionsExt, chown, symlink};
use std::os::unix::net::UnixStream;
use std::os::unix::process::CommandExt;
use std::path::Path;
use std::process::{self, Child, Command, ExitStatus, Stdio};

pub const USER: u32 = 7349;
const MODE: &str = "--lumo-desktop-supervisor";
const PCM: &str = "DESKTOP_PCM_FD";
const QUIET: libc::c_ulong = libc::MS_NOSUID | libc::MS_NOEXEC;
const PRIVATE: libc::c_ulong = QUIET | libc::MS_NODEV;

pub struct Session {
    monitor: Child,
    stop: UnixStream,
    channel: UnixStream,
}

impl Session {
    /// No sound pipe by default. The desktop end of channel() is stdin/stdout.
    pub fn spawn(root: &Path, limit_mib: u32, argv: &[&str]) -> Result<Self> {
        Self::start(root, limit_mib, argv, None)
    }

    /// Only after a sound grant. The producer writes raw stereo on DESKTOP_PCM_FD.
    pub fn with_pcm(root: &Path, limit_mib: u32, argv: &[&str]) -> Result<(Self, pcm::Receiver)> {
        let (reader, writer) = pcm::pipe()?;
        let session = Self::start(root, limit_mib, argv, Some(writer.as_raw_fd()))?;
        Ok((session, reader))
    }

    fn start(root: &Path, limit: u32, argv: &[&str], pcm: Option<RawFd>) -> Result<Self> {
        validate(root, limit, argv.first().copied())?;
        let (mut stop, watch) = UnixStream::pair()?;
        let (channel, peer) = UnixStream::pair()?;
        let mut cmd = Command::new("/proc/self/exe");
        cmd.env_clear()
            .arg(MODE)
            .arg(root)
            .arg(limit.to_string())
            .args(argv)
            .stdin(Stdio::from(OwnedFd::from(watch)))
            .stdout(Stdio::from(OwnedFd::from(peer)))
            .stderr(Stdio::null());
        if let Some(fd) = pcm {
            // SAFETY: the caller holds this writer through spawn. Only the
            // forked copy is made inheritable.
            unsafe {
                cmd.env(PCM, fd.to_string()).pre_exec(move || inherit(fd));
            }
        }
        let mut monitor = cmd.spawn()?;
        drop(cmd);
        let mut errno = [0; 4];
        if let Err(e) = stop.read_exact(&mut errno) {
            drop(stop);
            let _ = monitor.wait();
            return Err(e);
        }
        let code = i32::from_ne_bytes(errno);
        if code != 0 {
            let _ = monitor.wait();
            return Err(Error::from_raw_os_error(code));
        }
        Ok(Self {
            monitor,
            stop,
            channel,
        })
    }

    /// Dedicated data channel. Never accept a command to control a device here.
    pub fn channel(&self) -> &UnixStream {
        &self.channel
    }

    /// Held only by the launcher's own input handler. Closing the write
    /// side revokes the session independently of a blocked display client.
    pub(crate) fn stop_handle(&self) -> Result<UnixStream> {
        self.stop.try_clone()
    }

    pub fn try_wait(&mut self) -> Result<Option<ExitStatus>> {
        self.monitor.try_wait()
    }

    pub fn wait(&mut self) -> Result<ExitStatus> {
        self.monitor.wait()
    }

    pub fn stop(&mut self) -> Result<ExitStatus> {
        let _ = self.stop.shutdown(Shutdown::Write);
        self.wait()
    }
}

impl Drop for Session {
    fn drop(&mut self) {
        let _ = self.stop();
    }
}

fn validate(root: &Path, limit: u32, program: Option<&str>) -> Result<()> {
    if !root.starts_with("/data")
        || root == Path::new("/data")
        || !matches!(limit, 1..=810)
        || !program.is_some_and(|p| p.starts_with('/'))
    {
        return Err(ErrorKind::InvalidInput.into());
    }
    Ok(())
}

fn check(n: libc::c_int) -> Result<()> {
    if n < 0 {
        Err(Error::last_os_error())
    } else {
        Ok(())
    }
}

fn inherit(fd: RawFd) -> Result<()> {
    // SAFETY: changes only descriptor flags in the child.
    check(unsafe { libc::fcntl(fd, libc::F_SETFD, 0) })
}

fn mount(at: &CStr, kind: &CStr, flags: libc::c_ulong, options: &CStr) -> Result<()> {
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

// One cgroup v1 slot. Only remove a group we created, after the child is
// reaped. A second session cannot share the limit or the desktop user.
struct Group(Option<File>);

impl Group {
    fn new(limit: u32) -> Result<(Self, File)> {
        // The fresh /dev below hides the controller before any user program.
        mount(c"dev", c"cgroup", PRIVATE, c"memory")?;
        let dir = File::open("dev")?;
        fs::create_dir("dev/lumo-desktop")?;
        let group = Group(Some(dir));
        let path = "dev/lumo-desktop/memory.limit_in_bytes";
        let bytes = u64::from(limit) * 1024 * 1024;
        fs::write(path, bytes.to_string())?;
        if fs::read_to_string(path)?.trim() != bytes.to_string() {
            return Err(ErrorKind::InvalidData.into());
        }
        Ok((
            group,
            File::options().write(true).open("dev/lumo-desktop/tasks")?,
        ))
    }
    fn remove(&mut self) -> Result<()> {
        let Some(dir) = self.0.take() else {
            return Ok(());
        };
        // SAFETY: this descriptor still identifies our hidden cgroup mount.
        check(unsafe {
            libc::unlinkat(
                dir.as_raw_fd(),
                c"lumo-desktop".as_ptr(),
                libc::AT_REMOVEDIR,
            )
        })
    }
}

impl Drop for Group {
    fn drop(&mut self) {
        // Also covers a failed exec and errors during setup.
        let _ = self.remove();
    }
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

fn prepare(root: &Path, limit: u32) -> Result<(Group, File)> {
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

// No allocation or locks between fork and exec.
fn enter(tasks: RawFd, watch: RawFd, writer: RawFd, pcm: Option<RawFd>) -> Result<()> {
    mount(c"proc", c"proc", PRIVATE | libc::MS_RDONLY, c"")?;
    // SAFETY: only process-local changes and writes to our own cgroup.
    unsafe {
        if libc::write(tasks, c"0".as_ptr().cast(), 1) != 1 {
            return Err(Error::last_os_error());
        }
        check(libc::setsid())?;
        check(libc::chroot(c".".as_ptr()))?;
        check(libc::chdir(c"/home/Home".as_ptr()))?;
        check(libc::prctl(libc::PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))?;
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

fn launch() -> Result<(Group, Child)> {
    let mut args = env::args().skip(2);
    let root = args.next().ok_or(ErrorKind::InvalidInput)?;
    let limit = args
        .next()
        .and_then(|s| s.parse().ok())
        .ok_or(ErrorKind::InvalidInput)?;
    let program = args.next().ok_or(ErrorKind::InvalidInput)?;
    let root = Path::new(&root);
    validate(root, limit, Some(&program))?;
    let pcm = env::var(PCM)
        .ok()
        .and_then(|s| s.parse::<i32>().ok())
        .filter(|&fd| fd > 2);
    // Linux 3.10 has no close_range. Even the monitor should not keep
    // unrelated descriptors open if its parent forgot CLOEXEC. The monitor
    // starts with a clean exec. Its own handles already have CLOEXEC set.
    let mut found_pcm = false;
    for item in fs::read_dir("/proc/self/fd")? {
        if let Ok(fd) = item?.file_name().to_string_lossy().parse::<i32>()
            && fd > 2
        {
            // SAFETY: single-threaded startup. Leave all owned descriptors
            // alone, including read_dir and the duplicate control socket.
            unsafe {
                let flags = libc::fcntl(fd, libc::F_GETFD);
                check(flags)?;
                if Some(fd) == pcm {
                    if flags & libc::FD_CLOEXEC != 0
                        || libc::fcntl(fd, libc::F_GETFL) & libc::O_ACCMODE != libc::O_WRONLY
                        || fs::metadata(format!("/proc/self/fd/{fd}"))?.mode() & libc::S_IFMT
                            != libc::S_IFIFO
                    {
                        return Err(ErrorKind::InvalidInput.into());
                    }
                    check(libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC))?;
                    found_pcm = true;
                } else if flags & libc::FD_CLOEXEC == 0 {
                    check(libc::close(fd))?;
                }
            }
        }
    }
    if pcm.is_some() && !found_pcm {
        return Err(ErrorKind::InvalidInput.into());
    }
    // Keep wait ownership even if the launcher previously ignored SIGCHLD.
    // This prevents PID recycling between an exit and our kill/wait.
    // SAFETY: this monitor has exactly one thread and no previous children.
    if unsafe { libc::signal(libc::SIGCHLD, libc::SIG_DFL) } == libc::SIG_ERR {
        return Err(Error::last_os_error());
    }
    let (group, tasks) = prepare(root, limit)?;
    let (watch, writer) = io::pipe()?;
    let mut cmd = Command::new(program);
    cmd.args(args)
        .env_clear()
        .env("PATH", "/usr/local/bin:/usr/bin:/bin")
        .env("HOME", "/home/Home")
        .env("USER", "Home")
        .env("LOGNAME", "Home")
        .env("LANG", "C.UTF-8")
        .env("SHELL", "/bin/bash")
        .env("XDG_RUNTIME_DIR", "/run/user")
        .stdin(Stdio::from(io::stdout().as_fd().try_clone_to_owned()?))
        .stdout(Stdio::inherit())
        .stderr(Stdio::null());
    if let Some(fd) = pcm {
        cmd.env(PCM, fd.to_string());
    }
    let (tasks_fd, watch_fd, writer_fd) =
        (tasks.as_raw_fd(), watch.as_raw_fd(), writer.as_raw_fd());
    // SAFETY: enter uses only system calls, with descriptors held through spawn.
    unsafe {
        cmd.pre_exec(move || enter(tasks_fd, watch_fd, writer_fd, pcm));
    }
    let child = cmd.spawn()?;
    drop(writer);
    if let Some(fd) = pcm {
        // SAFETY: the launcher passed the only inherited raw writer for
        // this child. The monitor must not postpone audio EOF.
        unsafe {
            libc::close(fd);
        }
    }
    Ok((group, child))
}

/// Call first in the launcher. Returns normally except on the monitor re-exec.
pub fn supervise() -> Result<()> {
    if env::args().nth(1).as_deref() != Some(MODE) {
        return Ok(());
    }
    let mut control = UnixStream::from(io::stdin().as_fd().try_clone_to_owned()?);
    let (mut group, mut child) = match launch() {
        Ok(pair) => pair,
        Err(error) => {
            control.write_all(&error.raw_os_error().unwrap_or(libc::EIO).to_ne_bytes())?;
            process::exit(125);
        }
    };
    let mut code = 0;
    let mut running = true;
    if control.write_all(&0i32.to_ne_bytes()).is_ok() {
        loop {
            match child.try_wait() {
                Ok(Some(status)) => {
                    running = false;
                    code = status.code().unwrap_or(125);
                    break;
                }
                Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                Err(_) => {
                    // Wait ownership is unclear. Never signal a doubtful PID.
                    // Leaving this monitor also triggers PDEATHSIG.
                    running = false;
                    code = 125;
                    break;
                }
                Ok(None) => {}
            }
            let mut poll = libc::pollfd {
                fd: control.as_raw_fd(),
                events: libc::POLLIN,
                revents: 0,
            };
            // SAFETY: one initialized entry. EOF, a stop or an error all revoke.
            if unsafe { libc::poll(&mut poll, 1, 100) } != 0 {
                break;
            }
        }
    }
    if running {
        let _ = child.kill();
        if child.wait().is_err() {
            code = 125;
        }
    }
    if group.remove().is_err() {
        code = 125;
    }
    process::exit(code);
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn reject_before_reexec() {
        let root = Path::new("/data/desktop");
        for (dir, limit, argv) in [
            (Path::new("/"), 610, &["/bin/sh"][..]),
            (Path::new("/data"), 610, &["/bin/sh"]),
            (root, 0, &["/bin/sh"]),
            (root, 811, &["/bin/sh"]),
            (root, 610, &[]),
            (root, 610, &["relative"]),
        ] {
            assert_eq!(
                Session::spawn(dir, limit, argv).err().unwrap().kind(),
                ErrorKind::InvalidInput
            );
        }
    }
}
