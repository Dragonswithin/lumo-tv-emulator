// SPDX-License-Identifier: GPL-2.0-or-later
//! Private ARM guest only. The trusted launcher supplies a separately verified,
//! frozen browser release. Never accept an executable, environment, URL or
//! path from a page. Each tab has its own loopback network and mounts.
//! The owner serializes tab creation with freeze/thaw and closes tabs
//! before closing the enclosing desktop session. Parking keeps the same
//! pipes and processes. Suppress input and stop polling frames until thaw.
//! Call Browser::start via open or connect on the thread that lives as long
//! as the session. Linux ties PDEATHSIG to that thread's lifetime.
mod budget;
use crate::session::{MIB, Session, TAB_NAMES, TAB_SIZE, memory, retire, set_limit};
use std::ffi::CStr;
use std::fs;
use std::io::{Error, ErrorKind, Result};
use std::os::fd::{AsFd, AsRawFd, FromRawFd, OwnedFd};
use std::os::unix::fs::MetadataExt;
use std::os::unix::process::CommandExt;
use std::path::{Path, PathBuf};
use std::process::{self, Child, ChildStdin, ChildStdout, Command, ExitStatus, Stdio};
use std::sync::{
    Arc, Mutex,
    atomic::{AtomicBool, Ordering},
};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const MODE: &str = "--desktop-browser-tab";
const ROOT: &str = "/data/browser-root";
const LAUNCH: &str = "/data/lumo-extras/web/launch";
const PRIVATE: libc::c_ulong = libc::MS_NODEV | libc::MS_NOSUID | libc::MS_NOEXEC;

// web/runtime/ipc.h at cbc13e6 with LUMO_DESKTOP, for launch and relay.
pub const UI_UID: u32 = 26189;
pub const NET_UID: u32 = UI_UID + 2;

fn freezer(owner: &Session) -> PathBuf {
    PathBuf::from(format!("/proc/self/fd/{}", owner.freezer.as_raw_fd()))
}

fn active(owner: &Session) -> Result<()> {
    if !owner.visible() {
        return Err(ErrorKind::WouldBlock.into());
    }
    thawed(owner)
}
fn thawed(owner: &Session) -> Result<()> {
    match fs::read_to_string(freezer(owner).join("freezer.state"))?.trim() {
        "THAWED" => Ok(()),
        "FREEZING" | "FROZEN" => Err(ErrorKind::WouldBlock.into()),
        _ => Err(ErrorKind::InvalidData.into()),
    }
}

fn enrolled(groups: &str) -> bool {
    groups
        .lines()
        .any(|line| line.ends_with(":freezer:/lumo-desktop"))
        && groups.lines().any(|line| {
            TAB_NAMES
                .iter()
                .any(|slot| line.ends_with(&format!(":memory:/lumo-desktop/browser/{slot}")))
        })
}

#[derive(Debug, Clone, Copy)]
pub struct Usage {
    /// Hard accounting includes reclaimable file cache.
    pub tab_bytes: u64,
    pub peak_bytes: u64,
    pub browser_bytes: u64,
    pub total_bytes: u64,
    /// RSS plus shmem where the v1 kernel breaks it out separately.
    pub anon_bytes: u64,
}

fn page(name: &str) -> Result<&str> {
    match name {
        "desk" | "plain" | "medium" | "heavy" | "pressure" | "secure" => Ok(name),
        _ => Err(ErrorKind::InvalidInput.into()),
    }
}

fn anon(stat: &str) -> Result<u64> {
    let mut rss = None;
    let mut shmem = 0;
    for line in stat.lines() {
        let mut fields = line.split_ascii_whitespace();
        let field = fields.next();
        let mut value = || {
            fields
                .next()
                .and_then(|n| n.parse::<u64>().ok())
                .ok_or(ErrorKind::InvalidData)
        };
        match field {
            Some("rss") => rss = Some(value()?),
            Some("shmem") => shmem = value()?,
            _ => {}
        }
    }
    rss.and_then(|n| n.checked_add(shmem))
        .ok_or_else(|| ErrorKind::InvalidData.into())
}

struct Slot {
    path: PathBuf,
    limit: Mutex<budget::Budget>,
    // A frozen child may outlive its Browser handle. Preserve the directory
    // until reaped so delayed cleanup can never act on a reused fd.
    _budget: fs::File,
}

impl Slot {
    fn admission(owner: &Session) -> Result<()> {
        let base = PathBuf::from(format!(
            "/proc/self/fd/{}/browser",
            owner.budget.as_raw_fd()
        ));
        let mut unspent = 0;
        for name in TAB_NAMES {
            let path = base.join(name);
            if !path.try_exists()? {
                continue;
            }
            let read = |field| -> Result<u64> {
                fs::read_to_string(path.join(field))?
                    .trim()
                    .parse()
                    .map_err(|_| ErrorKind::InvalidData.into())
            };
            let cap = read("memory.limit_in_bytes")?;
            if cap > TAB_SIZE {
                return Err(ErrorKind::OutOfMemory.into());
            }
            unspent += cap.saturating_sub(read("memory.usage_in_bytes")?);
        }
        if !budget::admit(memory::available(), unspent) {
            return Err(ErrorKind::OutOfMemory.into());
        }
        Ok(())
    }

    fn reserve(owner: &Session, cap: u64, adaptive: bool) -> Result<Self> {
        if !(MIB..=TAB_SIZE).contains(&cap) {
            return Err(ErrorKind::InvalidInput.into());
        }
        if adaptive {
            Self::admission(owner)?;
        }
        let budget = owner.budget.try_clone()?;
        let base = PathBuf::from(format!("/proc/self/fd/{}/browser", budget.as_raw_fd()));
        for name in TAB_NAMES {
            let path = base.join(name);
            match fs::create_dir(&path) {
                Ok(()) => {
                    let slot = Self {
                        path,
                        limit: Mutex::new(budget::Budget::new(cap, adaptive)),
                        _budget: budget,
                    };
                    set_limit(&slot.path, cap)?;
                    return Ok(slot);
                }
                Err(e) if e.kind() == ErrorKind::AlreadyExists => continue,
                Err(e) => return Err(e),
            }
        }
        Err(ErrorKind::AlreadyExists.into())
    }

    fn usage(&self) -> Result<Usage> {
        let read = |path: &Path, field: &str| -> Result<u64> {
            fs::read_to_string(path.join(field))?
                .trim()
                .parse()
                .map_err(|_| ErrorKind::InvalidData.into())
        };
        let browser = self.path.parent().unwrap();
        Ok(Usage {
            tab_bytes: read(&self.path, "memory.usage_in_bytes")?,
            peak_bytes: read(&self.path, "memory.max_usage_in_bytes")?,
            browser_bytes: read(browser, "memory.usage_in_bytes")?,
            total_bytes: read(browser.parent().unwrap(), "memory.usage_in_bytes")?,
            anon_bytes: anon(&fs::read_to_string(self.path.join("memory.stat"))?)?,
        })
    }

    // The v1 memory controller signals the event before picking a victim.
    // Subscribe while the leaf is still empty. Do not disable the kernel killer.
    fn oom_notification(&self) -> Result<OwnedFd> {
        let control = fs::File::open(self.path.join("memory.oom_control"))?;
        // SAFETY: eventfd returns one new descriptor on success.
        let event = unsafe {
            let fd = libc::eventfd(0, libc::EFD_NONBLOCK | libc::EFD_CLOEXEC);
            check(fd)?;
            OwnedFd::from_raw_fd(fd)
        };
        let pair = format!("{} {}", event.as_raw_fd(), control.as_raw_fd());
        fs::write(self.path.join("cgroup.event_control"), pair)?;
        Ok(event)
    }
    fn release(&mut self) -> Result<()> {
        if !self.path.as_os_str().is_empty() {
            retire(&self.path)?;
            self.path.clear();
        }
        Ok(())
    }
}

impl Drop for Slot {
    fn drop(&mut self) {
        let _ = self.release();
    }
}

pub struct Browser<'a> {
    child: Arc<Mutex<Child>>,
    input: Option<ChildStdin>,
    output: Option<ChildStdout>,
    slot: Arc<Slot>,
    pressure: Arc<AtomicBool>,
    oom: OwnedFd,
    kernel_stop: bool,
    watcher: Option<JoinHandle<Result<()>>>,
    owner: &'a Session,
}

fn terminate(child: &mut Child) -> Result<ExitStatus> {
    if let Some(status) = child.try_wait()? {
        return Ok(status);
    }
    child.kill()?;
    child.wait()
}

fn nonblocking(fd: i32, on: bool) -> Result<()> {
    // SAFETY: change only O_NONBLOCK on a borrowed pipe.
    unsafe {
        let flags = libc::fcntl(fd, libc::F_GETFL);
        check(flags)?;
        check(libc::fcntl(
            fd,
            libc::F_SETFL,
            if on {
                flags | libc::O_NONBLOCK
            } else {
                flags & !libc::O_NONBLOCK
            },
        ))
    }
}

fn check(n: i32) -> Result<()> {
    if n < 0 {
        Err(Error::last_os_error())
    } else {
        Ok(())
    }
}

impl<'a> Browser<'a> {
    /// The owner must have requested session::BROWSER_SESSION_MIB.
    /// Both pipes are separate for each tab. The hidden entry below execs
    /// launch in place, so the handle continues to own the actual supervisor.
    pub fn open(owner: &'a Session, root: &Path) -> Result<Self> {
        Self::start(owner, root, "desk", None, TAB_SIZE, false)
    }

    /// Private Qt to UI channel. No WebKit bytes or filenames are interpreted
    /// by the privileged supervisor. Workers have /dev/null for both streams.
    pub fn connect(owner: &'a Session, root: &Path, name: &str) -> Result<(Self, OwnedFd)> {
        Self::pair(owner, root, name, TAB_SIZE, true)
    }

    /// A trusted caller can reserve less than a full tab, never more.
    pub fn connect_capped(
        owner: &'a Session,
        root: &Path,
        name: &str,
        mib: u32,
    ) -> Result<(Self, OwnedFd)> {
        Self::pair(owner, root, name, u64::from(mib) * MIB, false)
    }

    fn pair(
        owner: &'a Session,
        root: &Path,
        name: &str,
        cap: u64,
        adaptive: bool,
    ) -> Result<(Self, OwnedFd)> {
        let mut pair = [-1; 2];
        // SAFETY: socketpair initializes both descriptors on success.
        let (ui, view) = unsafe {
            check(libc::socketpair(
                libc::AF_UNIX,
                libc::SOCK_SEQPACKET | libc::SOCK_CLOEXEC,
                0,
                pair.as_mut_ptr(),
            ))?;
            (OwnedFd::from_raw_fd(pair[0]), OwnedFd::from_raw_fd(pair[1]))
        };
        // Reserve the first packet before handing the socket to Qt. This
        // is a pressure hint, never permission to increase the cgroup.
        let hint = budget::hint_mib(memory::available(), adaptive).to_le_bytes();
        // SAFETY: one packet on a new private socket, with a live peer.
        let n = unsafe {
            libc::send(
                ui.as_raw_fd(),
                hint.as_ptr().cast(),
                hint.len(),
                libc::MSG_NOSIGNAL,
            )
        };
        if n < 0 {
            return Err(Error::last_os_error());
        }
        if n != hint.len() as isize {
            return Err(ErrorKind::WriteZero.into());
        }
        Ok((
            Self::start(owner, root, name, Some(view), cap, adaptive)?,
            ui,
        ))
    }

    fn start(
        owner: &'a Session,
        root: &Path,
        name: &str,
        socket: Option<OwnedFd>,
        cap: u64,
        adaptive: bool,
    ) -> Result<Self> {
        let name = page(name)?;
        if root != Path::new(ROOT) || !cfg!(target_arch = "arm") {
            return Err(ErrorKind::PermissionDenied.into());
        }
        active(owner)?;
        let slot = Arc::new(Slot::reserve(owner, cap, adaptive)?);
        let oom = slot.oom_notification()?;
        let freeze_tasks = fs::File::options()
            .write(true)
            .open(freezer(owner).join("tasks"))?;
        let freeze_fd = freeze_tasks.as_raw_fd();
        let tasks = fs::File::options()
            .write(true)
            .open(slot.path.join("tasks"))?;
        let tasks_fd = tasks.as_raw_fd();
        let stop = owner.notification().as_fd().try_clone_to_owned()?;
        let state_dir = owner.freezer.try_clone()?;
        let mut command = Command::new("/proc/self/exe");
        command
            .arg(MODE)
            .arg(name)
            .env_clear()
            .current_dir("/")
            // The launcher emits fixed role events only. It disconnects
            // stderr before executing any of the three sandboxed programs.
            .stderr(Stdio::inherit());
        match socket {
            Some(s) => command
                .stdin(Stdio::from(s.try_clone()?))
                .stdout(Stdio::from(s)),
            None => command.stdin(Stdio::piped()).stdout(Stdio::piped()),
        };
        let parent = process::id() as libc::pid_t;
        // SAFETY: only syscalls before exec. The parent holds both private
        // tasks descriptors through spawn. The launcher inherits membership
        // in both groups and passes it to every worker, never the descriptors.
        unsafe {
            command.pre_exec(move || {
                check(libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL))?;
                if libc::getppid() != parent {
                    return Err(Error::from_raw_os_error(libc::ECHILD));
                }
                crate::policy::oom()?;
                if libc::write(tasks_fd, c"0".as_ptr().cast(), 1) != 1
                    || libc::write(freeze_fd, c"0".as_ptr().cast(), 1) != 1
                {
                    return Err(Error::last_os_error());
                }
                Ok(())
            });
        }
        let mut process = command.spawn()?;
        let input = process.stdin.take();
        let output = process.stdout.take();
        let child = Arc::new(Mutex::new(process));
        let pressure = Arc::new(AtomicBool::new(false));
        let handle = child.clone();
        let tripped = pressure.clone();
        let watch_slot = slot.clone();
        // A blocked reader must not prevent a pressure stop. The kernel
        // cap is still authoritative on bursts between samples.
        let watcher = thread::Builder::new().spawn(move || -> Result<()> {
            let paused = format!("/proc/self/fd/{}/freezer.state", state_dir.as_raw_fd());
            let stat = watch_slot.path.join("memory.stat");
            let mut p = libc::pollfd {
                fd: stop.as_raw_fd(),
                events: libc::POLLRDHUP,
                revents: 0,
            };
            loop {
                // SAFETY: one borrowed control descriptor, never consumed here.
                let n = unsafe { libc::poll(&mut p, 1, 50) };
                if n < 0 && Error::last_os_error().kind() == ErrorKind::Interrupted {
                    continue;
                }
                let ended = n != 0;
                let mut child = handle.lock().unwrap();
                if child.try_wait()?.is_some() {
                    return Ok(());
                }
                if !ended && fs::read_to_string(&paused).is_ok_and(|s| s.trim() != "THAWED") {
                    continue;
                }
                let reason = match fs::read_to_string(&stat).and_then(|data| anon(&data)) {
                    Ok(n) => {
                        let free = if adaptive { memory::available() } else { None };
                        let over =
                            watch_slot
                                .limit
                                .lock()
                                .unwrap()
                                .should_stop(n, free, Instant::now());
                        if !ended && !over {
                            continue;
                        }
                        tripped.store(over, Ordering::Release);
                        Ok(())
                    }
                    Err(e) => Err(e),
                };
                // A freeze between the sample and the signal may delay
                // exit. Never hold the handle lock across a wait for thaw.
                child.kill()?;
                drop(child);
                while handle.lock().unwrap().try_wait()?.is_none() {
                    thread::sleep(Duration::from_millis(25));
                }
                return reason;
            }
        });
        match watcher {
            Ok(watcher) => Ok(Self {
                child,
                input,
                output,
                slot,
                pressure,
                oom,
                kernel_stop: false,
                watcher: Some(watcher),
                owner,
            }),
            Err(e) => {
                terminate(&mut child.lock().unwrap())?;
                Err(e)
            }
        }
    }

    pub fn pid(&self) -> u32 {
        self.child.lock().unwrap().id()
    }

    pub fn stdout(&mut self) -> Result<&mut ChildStdout> {
        active(self.owner)?;
        self.output
            .as_mut()
            .ok_or_else(|| ErrorKind::BrokenPipe.into())
    }

    pub fn stdin(&mut self) -> Result<&mut ChildStdin> {
        active(self.owner)?;
        self.input
            .as_mut()
            .ok_or_else(|| ErrorKind::BrokenPipe.into())
    }

    pub fn set_nonblocking(&mut self, on: bool) -> Result<()> {
        nonblocking(self.stdin()?.as_raw_fd(), on)?;
        nonblocking(self.stdout()?.as_raw_fd(), on)
    }

    pub fn pressure_stopped(&self) -> bool {
        self.kernel_stop || self.pressure.load(Ordering::Acquire)
    }

    /// The owner must sleep this tab before opening another 128 MiB slot.
    pub fn expanded(&self) -> bool {
        self.limit_mib() > TAB_SIZE / MIB
    }

    pub fn limit_mib(&self) -> u64 {
        self.slot.limit.lock().unwrap().cap / MIB
    }

    pub fn needs_memory(&self) -> bool {
        self.slot.limit.lock().unwrap().pending
    }

    /// The session owner serializes this with selection and app launches.
    /// Only call for the visible tab, after retiring any background tab.
    /// Return true once per pressure episode to request cache relief.
    pub fn balance_visible(&mut self) -> Result<bool> {
        if !self.needs_memory() || !self.owner.visible() {
            return Ok(false);
        }
        let mut child = self.child.lock().unwrap();
        if child.try_wait()?.is_some() {
            return Ok(false);
        }
        let mut limit = self.slot.limit.lock().unwrap();
        if !limit.pending || !limit.adaptive {
            return Ok(false);
        }
        let began = Instant::now();
        let usage = self.slot.usage()?;
        let old = limit.cap;
        let sample = memory::sample();
        let free = sample.map(|s| s.available);
        let alone = !TAB_NAMES.iter().any(|name| {
            let other = self.slot.path.parent().unwrap().join(name);
            other != self.slot.path && other.try_exists().unwrap_or(true)
        });
        if budget::wants_growth(old, usage.anon_bytes)
            && let Some(cap) = budget::next(old, usage.tab_bytes, free, alone)
        {
            if let Err(error) = set_limit(&self.slot.path, cap) {
                let value = fs::read_to_string(self.slot.path.join("memory.limit_in_bytes"))?;
                if value.trim() != old.to_string() {
                    return Err(error);
                }
                return Ok(!std::mem::replace(&mut limit.trimmed, true));
            }
            *limit = budget::Budget::new(cap, true);
            drop(limit);
            drop(child);
            eprintln!(
                "tab growth cap={} rss_stop={} charge={} free={} available={} elapsed_us={}",
                cap / MIB,
                budget::threshold(cap) / MIB,
                usage.tab_bytes,
                sample.map_or(0, |s| s.free),
                free.unwrap_or_default(),
                began.elapsed().as_micros()
            );
            return Ok(false);
        }
        Ok(!std::mem::replace(&mut limit.trimmed, true))
    }

    /// Readiness is sticky. Never drain from the sampler or count a notification
    /// from removing a cgroup. Save the answer before releasing the slot.
    pub fn kernel_pressure(&self) -> Result<bool> {
        if self.kernel_stop || self.watcher.is_none() {
            return Ok(self.kernel_stop);
        }
        let mut p = libc::pollfd {
            fd: self.oom.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        loop {
            // SAFETY: one initialized pollfd with a live event descriptor.
            if unsafe { libc::poll(&mut p, 1, 0) } >= 0 {
                break;
            }
            let e = Error::last_os_error();
            if e.kind() != ErrorKind::Interrupted {
                return Err(e);
            }
        }
        if p.revents & !libc::POLLIN != 0 {
            return Err(ErrorKind::InvalidData.into());
        }
        Ok(p.revents & libc::POLLIN != 0 && self.slot.path.try_exists()?)
    }

    pub fn usage(&self) -> Result<Usage> {
        if self.watcher.is_none() {
            return Err(ErrorKind::NotConnected.into());
        }
        self.slot.usage()
    }

    /// Check termination without discarding the output or memory counters.
    /// close(), stop_now() or Drop releases the slot after the last read.
    pub fn poll(&mut self) -> Result<Option<ExitStatus>> {
        let status = self.child.lock().unwrap().try_wait()?;
        if status.is_some() {
            self.kernel_stop = self.kernel_pressure()?;
        }
        Ok(status)
    }

    pub fn stop_now(&mut self) -> Result<ExitStatus> {
        if self.poll()?.is_none() {
            thawed(self.owner)?;
        }
        self.input.take();
        self.output.take();
        let status = terminate(&mut self.child.lock().unwrap())?;
        self.cleanup()?;
        Ok(status)
    }

    fn cleanup(&mut self) -> Result<()> {
        self.kernel_stop = self.kernel_pressure()?;
        let result = match self.watcher.take() {
            Some(watcher) => watcher
                .join()
                .map_err(|_| Error::other("tab monitor panicked"))?,
            None => Ok(()),
        };
        Arc::get_mut(&mut self.slot)
            .ok_or_else(|| Error::other("tab monitor still active"))?
            .release()?;
        result
    }

    pub fn close(&mut self) -> Result<ExitStatus> {
        if self.poll()?.is_none() {
            thawed(self.owner)?;
        }
        // EOF ends the input watch. Also release an outstanding blocked paint.
        self.input.take();
        self.output.take();
        let until = Instant::now() + Duration::from_secs(4);
        while Instant::now() < until {
            if let Some(status) = self.poll()? {
                self.cleanup()?;
                return Ok(status);
            }
            std::thread::sleep(Duration::from_millis(25));
        }
        self.stop_now()
    }
}

impl Drop for Browser<'_> {
    fn drop(&mut self) {
        if self.close().is_err() {
            // Do not thaw other sessions or wait here for a frozen child.
            // Its watcher keeps the slot until the child can be reaped.
            let mut child = self.child.lock().unwrap();
            if matches!(child.try_wait(), Ok(None)) {
                let _ = child.kill();
            }
        }
    }
}

fn mount(source: &CStr, at: &CStr, flags: libc::c_ulong, options: &CStr) -> Result<()> {
    // SAFETY: four live C strings in a private mount namespace. The
    // filesystem type is ignored by bind and propagation operations.
    check(unsafe {
        libc::mount(
            source.as_ptr(),
            at.as_ptr(),
            source.as_ptr(),
            flags,
            options.as_ptr().cast(),
        )
    })
}

fn trusted(path: &str, directory: bool) -> Result<()> {
    let m = fs::symlink_metadata(path)?;
    if m.uid() != 0 || m.mode() & 0o022 != 0 || (if directory { !m.is_dir() } else { !m.is_file() })
    {
        return Err(ErrorKind::PermissionDenied.into());
    }
    Ok(())
}

/// Expose only this installer-created setgid directory in Files. Pin both
/// ends before binding. Never replace or hide an existing personal download.
pub(crate) fn downloads() -> Result<()> {
    use crate::session::USER;
    use std::os::unix::fs::OpenOptionsExt;
    const SOURCE: &str = "/data/browser-root/desktop/Downloads";
    const DEST: &str = "home/Home/Downloads";
    trusted(ROOT, true)?;
    trusted("/data/browser-root/desktop", true)?;
    let pin = |path: &str, ids: (u32, u32, u32)| -> Result<(fs::File, std::ffi::CString)> {
        let file = fs::File::options()
            .read(true)
            .custom_flags(libc::O_DIRECTORY | libc::O_NOFOLLOW)
            .open(path)?;
        let m = file.metadata()?;
        if (m.uid(), m.gid(), m.mode() & 0o7777) != ids {
            return Err(ErrorKind::PermissionDenied.into());
        }
        let name = std::ffi::CString::new(format!("/proc/self/fd/{}", file.as_raw_fd())).unwrap();
        Ok((file, name))
    };
    let (_src, source) = pin(SOURCE, (UI_UID, USER, 0o2770))?;
    let (_dst, dest) = pin(DEST, (USER, USER, 0o700))?;
    if fs::read_dir(Path::new(dest.to_str().unwrap()))?
        .next()
        .is_some()
    {
        return Err(ErrorKind::DirectoryNotEmpty.into());
    }
    // Lock flags on a private source mount before cloning to the pinned
    // destination. Only the desktop in this namespace sees this bind.
    mount(
        &source,
        c"/data/browser-root/desktop/Downloads",
        libc::MS_BIND,
        c"",
    )?;
    mount(
        c"none",
        c"/data/browser-root/desktop/Downloads",
        libc::MS_BIND | libc::MS_REMOUNT | PRIVATE,
        c"",
    )?;
    mount(
        c"/data/browser-root/desktop/Downloads",
        &dest,
        libc::MS_BIND,
        c"",
    )
}

/// Call first in main beside session::supervise(). Only the tab child takes
/// this path. The trusted LAN-free guest root supplies /proc and null devices.
pub fn supervise() -> Result<()> {
    if std::env::args_os().nth(1).as_deref() != Some(std::ffi::OsStr::new(MODE)) {
        return Ok(());
    }
    let arg = std::env::args().nth(2).ok_or(ErrorKind::InvalidInput)?;
    let name = page(&arg)?;
    if !enrolled(&fs::read_to_string("/proc/self/cgroup")?) {
        return Err(ErrorKind::PermissionDenied.into());
    }
    // SAFETY: early, single-threaded re-exec. No guest applications run yet.
    unsafe {
        if !cfg!(target_arch = "arm") || libc::geteuid() != 0 || libc::getppid() < 2 {
            return Err(ErrorKind::PermissionDenied.into());
        }
    }
    crate::offline::isolate(libc::CLONE_NEWNS | libc::CLONE_NEWIPC, name == "secure")?;
    mount(c"none", c"/", libc::MS_PRIVATE | libc::MS_REC, c"")?;
    trusted(ROOT, true)?;
    mount(c"/data/browser-root", c"/data", libc::MS_BIND, c"")?;
    mount(
        c"none",
        c"/data",
        libc::MS_BIND | libc::MS_REMOUNT | libc::MS_RDONLY | libc::MS_NOSUID | libc::MS_NODEV,
        c"",
    )?;
    mount(c"tmpfs", c"/tmp", PRIVATE, c"mode=0700,size=1m")?;
    for name in [
        "/data/desktop",
        "/data/lumo-extras",
        "/data/lumo-extras/web",
        "/data/lumo-extras/web-apps",
    ] {
        trusted(name, true)?;
    }
    trusted(LAUNCH, false)?;
    let app = format!("/data/lumo-extras/web-apps/{name}");
    trusted(&app, true)?;
    trusted(&format!("{app}/assets"), true)?;
    trusted(&format!("{app}/assets/index.html"), false)?;
    for (at, uid, gid, mode) in [
        (c"/data/desktop/profile", UI_UID, UI_UID, 0o700),
        (
            c"/data/desktop/Downloads",
            UI_UID,
            crate::session::USER,
            0o2770,
        ),
        (c"/data/desktop/cookies", NET_UID, NET_UID, 0o700),
    ] {
        let path = at.to_str().unwrap();
        let m = fs::symlink_metadata(path)?;
        if !m.is_dir() || m.uid() != uid || m.gid() != gid || m.mode() & 0o7777 != mode {
            return Err(ErrorKind::PermissionDenied.into());
        }
        // The checked parent is root-owned and read-only. launch pins
        // each approved directory again and exposes it only to its owner.
        mount(at, at, libc::MS_BIND, c"")?;
        mount(c"none", at, libc::MS_BIND | libc::MS_REMOUNT | PRIVATE, c"")?;
    }
    // The launcher permits only NET to create IP sockets. Even that role
    // stays in this tab's checked namespace without any route to the TV.
    for entry in fs::read_dir("/proc/self/fd")? {
        if let Ok(fd) = entry?.file_name().to_string_lossy().parse::<i32>()
            && fd > 2
        {
            // SAFETY: only descriptor flags, in a single-threaded monitor.
            check(unsafe { libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC) })?;
        }
    }
    Err(Command::new(LAUNCH)
        .env_clear()
        .env("LUMO_WEB_SESSION", "1")
        .env("LUMO_WEB_APP", name)
        .env("LUMO_WEB_ONLINE", "1")
        .exec())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn require_both_groups_before_launch() {
        let tabs = "5:memory:/lumo-desktop/browser/tab0";
        let parked = "4:freezer:/lumo-desktop";
        assert!(enrolled(&format!("{tabs}\n{parked}\n")));
        assert!(!enrolled(tabs));
        assert!(!enrolled(parked));
        assert!(!enrolled(&format!("{tabs}\n{parked}/unrelated\n")));
        assert!(!enrolled(&format!("{tabs}0\n{parked}")));
    }

    #[test]
    fn cache_is_not_pressure() {
        assert_eq!(
            anon("cache 223346688\nrss 67108864\ntotal_rss 67108864\n").unwrap(),
            64 * MIB
        );
        assert_eq!(
            anon("rss 92274688\nshmem 8388608\n").unwrap(),
            budget::threshold(TAB_SIZE)
        );
        assert!(anon("cache 123\n").is_err());
        assert!(anon("rss -1\n").is_err());
        assert!(anon("rss 18446744073709551615\nshmem 1\n").is_err());
    }

    #[test]
    fn fixture_names_only() {
        for name in ["desk", "plain", "medium", "heavy", "secure", "pressure"] {
            assert_eq!(page(name).unwrap(), name);
        }
        for name in ["", "../desk", "desk/assets", "https://example.invalid"] {
            assert!(page(name).is_err());
        }
    }
}
