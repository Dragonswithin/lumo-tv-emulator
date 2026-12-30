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
pub(crate) mod memory;
pub use memory::{Sample as Memory, sample as memory_sample};
mod mounts;
use mounts::{enter, mount, prepare};
mod park;
pub use park::{Decision, End, PRESSURE_MIB, Prompt};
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
use std::sync::{Arc, Mutex, atomic::AtomicBool};
use std::time::Instant;

pub const USER: u32 = 7349;
const MODE: &str = "--lumo-desktop-supervisor";
const PCM: &str = "DESKTOP_PCM_FD";
const QUIET: libc::c_ulong = libc::MS_NOSUID | libc::MS_NOEXEC;
const PRIVATE: libc::c_ulong = QUIET | libc::MS_NODEV;

pub struct Session {
    monitor: Child,
    stop: UnixStream,
    channel: UnixStream,
    pub(crate) budget: File,
    pub(crate) freezer: File,
    pub(crate) hidden: Arc<AtomicBool>,
    shown: Mutex<Instant>,
    ticket: std::sync::atomic::AtomicU32,
}

impl Session {
    /// No sound pipe by default. The desktop end of channel() is stdin/stdout.
    /// Pass BROWSER_SESSION_MIB to reserve 204 MiB for the workspace and
    /// 256 MiB for two tabs. Other session sizes are desktop-only.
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
        // Pin this monitor's hidden v1 tree. Acknowledge before it can
        // exit, even when the session command finishes immediately.
        let mut pin = || -> Result<(File, File)> {
            let mut bytes = [0; 4];
            stop.read_exact(&mut bytes)?;
            let fd = i32::from_ne_bytes(bytes);
            let group = File::open(format!("/proc/{}/fd/{fd}/lumo-desktop", monitor.id()))?;
            stop.read_exact(&mut bytes)?;
            let freezer = File::open(format!(
                "/proc/{}/fd/{}/lumo-desktop",
                monitor.id(),
                i32::from_ne_bytes(bytes)
            ))?;
            stop.write_all(b"+")?;
            Ok((group, freezer))
        };
        let (budget, freezer) = match pin() {
            Ok(group) => group,
            Err(e) => {
                drop(stop);
                let _ = monitor.wait();
                return Err(e);
            }
        };
        Ok(Self {
            budget,
            freezer,
            hidden: Arc::new(AtomicBool::new(false)),
            shown: Mutex::new(Instant::now()),
            ticket: Default::default(),
            monitor,
            stop,
            channel,
        })
    }

    /// Dedicated data channel. Never accept a command to control a device here.
    pub fn channel(&self) -> &UnixStream {
        &self.channel
    }

    /// Includes file pages charged by the v1 controller. This is not PSS.
    pub fn charged_bytes(&self) -> Result<u64> {
        fs::read_to_string(format!(
            "/proc/self/fd/{}/memory.usage_in_bytes",
            self.budget.as_raw_fd()
        ))?
        .trim()
        .parse()
        .map_err(|_| ErrorKind::InvalidData.into())
    }

    /// For the guest supervisor fault fixture and service diagnostics.
    pub fn monitor_id(&self) -> u32 {
        self.monitor.id()
    }

    pub fn try_wait(&mut self) -> Result<Option<ExitStatus>> {
        self.monitor.try_wait()
    }

    pub fn wait(&mut self) -> Result<ExitStatus> {
        self.monitor.wait()
    }

    pub fn stop(&mut self) -> Result<ExitStatus> {
        let _ = self.thaw();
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

pub(crate) const MIB: u64 = 1024 * 1024;
/// Explicit shared budget for desktop sessions that allow the browser.
pub const BROWSER_SESSION_MIB: u32 = 460;
pub(crate) const TAB_SIZE: u64 = 128 * MIB;
pub(crate) const TAB_NAMES: [&str; 2] = ["tab0", "tab1"];

pub(crate) fn set_limit(group: &Path, bytes: u64) -> Result<()> {
    let path = group.join("memory.limit_in_bytes");
    fs::write(&path, bytes.to_string())?;
    if fs::read_to_string(path)?.trim() != bytes.to_string() {
        return Err(ErrorKind::InvalidData.into());
    }
    Ok(())
}

// Only remove an empty group. On 3.10 the last task can linger briefly
// during teardown. Never signal PIDs collected from a tasks file.
pub(crate) fn retire(group: &Path) -> Result<()> {
    for step in 0..=80 {
        match fs::remove_dir(group) {
            Ok(()) => return Ok(()),
            Err(e) if e.kind() == ErrorKind::NotFound => return Ok(()),
            Err(e) if step < 80 && e.raw_os_error() == Some(libc::EBUSY) => {
                std::thread::sleep(std::time::Duration::from_millis(25));
            }
            Err(e) => return Err(e),
        }
    }
    unreachable!()
}

// One cgroup v1 slot. Only remove a group we created, after the child is
// reaped. A second session cannot share the limit or the desktop user.
struct Group(Option<File>, File, File, #[allow(dead_code)] File);

impl Group {
    fn new(limit: u32) -> Result<(Self, File)> {
        // The fresh /dev below hides the controller before any user program.
        mount(c"dev", c"cgroup", PRIVATE, c"memory")?;
        let dir = File::open("dev")?;
        // Only one supervisor across all installations owns the slot. A dead
        // monitor drops the kernel lock even if its child is still frozen.
        let lock = File::open("dev")?;
        // SAFETY: the open cgroup root stays pinned by Group.
        if unsafe { libc::flock(lock.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) } != 0 {
            return Err(Error::from_raw_os_error(libc::EEXIST));
        }
        mount(c"tmp", c"cgroup", PRIVATE, c"freezer")?;
        let frozen = File::open("tmp")?;
        if Path::new("tmp/lumo-desktop").try_exists()? {
            // A pending PDEATHSIG can run only after the cgroup is thawed.
            fs::write("tmp/lumo-desktop/freezer.state", "THAWED")?;
            retire(Path::new("tmp/lumo-desktop"))?;
        }
        if Path::new("dev/lumo-desktop").try_exists()? {
            Self::clear(&dir)?;
        }
        fs::create_dir("tmp/lumo-desktop")?;
        let ft = File::options().write(true).open("tmp/lumo-desktop/tasks")?;
        let group = Group(Some(dir), frozen, ft, lock);
        fs::create_dir("dev/lumo-desktop")?;
        let desktop = Path::new("dev/lumo-desktop");
        let bytes = u64::from(limit) * MIB;
        set_limit(desktop, bytes)?;
        let tasks = if limit == BROWSER_SESSION_MIB {
            // On v1 child charges only propagate if enabled before creating
            // any subgroups. Never change the kernel's root controller policy.
            let hierarchy = desktop.join("memory.use_hierarchy");
            if fs::read_to_string(&hierarchy)?.trim() == "0" {
                fs::write(&hierarchy, "1")?;
            }
            if fs::read_to_string(hierarchy)?.trim() != "1" {
                return Err(ErrorKind::Unsupported.into());
            }
            // Keep every process in a leaf. No tab can claim memory
            // reserved for another tab or the desktop UI.
            let browser_bytes = TAB_SIZE * TAB_NAMES.len() as u64;
            let browser = desktop.join("browser");
            fs::create_dir(&browser)?;
            set_limit(&browser, browser_bytes)?;
            let workspace = desktop.join("workspace");
            fs::create_dir(&workspace)?;
            set_limit(&workspace, bytes - browser_bytes)?;
            workspace.join("tasks")
        } else {
            desktop.join("tasks")
        };
        Ok((group, File::options().write(true).open(tasks)?))
    }
    fn remove(&mut self) -> Result<()> {
        let Some(dir) = self.0.take() else {
            return Ok(());
        };
        let freeze =
            std::path::PathBuf::from(format!("/proc/self/fd/{}/lumo-desktop", self.1.as_raw_fd()));
        let _ = fs::write(freeze.join("freezer.state"), "THAWED");
        retire(&freeze)?;
        Self::clear(&dir)
    }
    fn clear(dir: &File) -> Result<()> {
        let desk =
            std::path::PathBuf::from(format!("/proc/self/fd/{}/lumo-desktop", dir.as_raw_fd()));
        let browser = desk.join("browser");
        // Fallback for broker death. Normally all slots have already gone.
        for name in TAB_NAMES {
            retire(&browser.join(name))?;
        }
        retire(&browser)?;
        retire(&desk.join("workspace"))?;
        retire(&desk)
    }
}

impl Drop for Group {
    fn drop(&mut self) {
        // Also covers a failed exec and errors during setup.
        let _ = self.remove();
    }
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
        let freezer = group.2.as_raw_fd();
        cmd.pre_exec(move || enter(tasks_fd, freezer, watch_fd, writer_fd, pcm));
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
    let fd = group.0.as_ref().unwrap().as_raw_fd();
    let mut ack = [0];
    let state = format!(
        "/proc/self/fd/{}/lumo-desktop/freezer.state",
        group.1.as_raw_fd()
    );
    let mut alerted = false;
    let mut reserve = 0;
    let mut ticket = 0u32;
    if control.write_all(&0i32.to_ne_bytes()).is_ok()
        && control.write_all(&fd.to_ne_bytes()).is_ok()
        && control
            .write_all(&group.1.as_raw_fd().to_ne_bytes())
            .is_ok()
        && control.read_exact(&mut ack).is_ok()
        && ack == *b"+"
    {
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
            // SAFETY: one initialized entry. EOF revokes the session.
            let n = unsafe { libc::poll(&mut poll, 1, 500) };
            if n < 0 && Error::last_os_error().kind() == ErrorKind::Interrupted {
                continue;
            }
            if n != 0 {
                let mut command = [0; 8];
                if n < 0 || control.read_exact(&mut command).is_err() {
                    break;
                }
                ticket = u32::from_ne_bytes(command[..4].try_into().unwrap());
                reserve = u32::from_ne_bytes(command[4..].try_into().unwrap());
                alerted = false;
            }
            let low = park::pressure(reserve);
            if !low {
                alerted = false;
            }
            if !alerted && low && fs::read_to_string(&state).is_ok_and(|s| s.trim() == "FROZEN") {
                if control.write_all(&ticket.to_ne_bytes()).is_err() {
                    break;
                }
                alerted = true;
            }
        }
    }
    let _ = fs::write(&state, "THAWED");
    // Wake blocked tab watches before attempting to remove their slots,
    // including when PID 1 exits without an explicit stop from the parent.
    let _ = control.shutdown(Shutdown::Write);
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
