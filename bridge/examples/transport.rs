// SPDX-License-Identifier: GPL-2.0-or-later
//! Disposable ARM guest only. /data/transport ssh|tmux|mosh
//! Stage distinct disposable /data/{desktop,test-server} trees. The server
//! sees the client's loopback and a new public-key directory, never Home.
use lumo_desktop::session::{self, Session, USER};
use std::ffi::{CStr, CString};
use std::fs::{self, File};
use std::io::{self, Error, ErrorKind, Read, Result, Write};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
use std::os::unix::fs::{MetadataExt, OpenOptionsExt, symlink};
use std::os::unix::process::CommandExt;
use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

const CLIENT: &str = "/data/desktop";
const HOME: &str = "/data/desktop/home/Home";
const SERVER: &str = "/data/test-server";
const QUIET: libc::c_ulong = libc::MS_NOSUID | libc::MS_NOEXEC;
const PRIVATE: libc::c_ulong = QUIET | libc::MS_NODEV;

#[track_caller]
fn require(ok: bool) -> Result<()> {
    if ok {
        Ok(())
    } else {
        Err(Error::new(
            ErrorKind::PermissionDenied,
            std::panic::Location::caller().to_string(),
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

fn private_dir(path: &str, owner: u32) -> Result<File> {
    let file = File::options()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW | libc::O_DIRECTORY)
        .open(path)?;
    let m = file.metadata()?;
    require((m.uid(), m.gid(), m.mode() & 0o7777) == (owner, owner, 0o700))?;
    Ok(file)
}

struct Exchange {
    home: File,
    dir: File,
    live: bool,
}

impl Exchange {
    fn new() -> Result<Self> {
        require(fs::canonicalize(HOME)? == Path::new(HOME))?;
        let home = private_dir(HOME, USER)?;
        // No reuse, including a stale directory from an interrupted run.
        // SAFETY: fixed name under our pinned, test-only Home.
        unsafe {
            check(libc::mkdirat(
                home.as_raw_fd(),
                c".lab-public".as_ptr(),
                0o700,
            ))?;
        }
        let path = format!("/proc/self/fd/{}/.lab-public", home.as_raw_fd());
        let dir = match private_dir(&path, 0) {
            Ok(dir) => dir,
            Err(e) => {
                let _ = fs::remove_dir(path);
                return Err(e);
            }
        };
        let exchange = Self {
            home,
            dir,
            live: true,
        };
        // SAFETY: only the empty directory just created and pinned above.
        unsafe {
            check(libc::fchown(exchange.dir.as_raw_fd(), USER, USER))?;
        }
        Ok(exchange)
    }

    fn clean(&mut self) -> Result<()> {
        if !self.live {
            return Ok(());
        }
        for name in [c"client.pub", c"host.pub"] {
            // SAFETY: fixed names under the pinned directory. Never follow
            // links or recurse into any other part of Home.
            if unsafe { libc::unlinkat(self.dir.as_raw_fd(), name.as_ptr(), 0) } != 0 {
                let e = Error::last_os_error();
                if e.kind() != ErrorKind::NotFound {
                    return Err(e);
                }
            }
        }
        let name = format!("/proc/self/fd/{}/.lab-public", self.home.as_raw_fd());
        let m = fs::symlink_metadata(&name)?;
        let held = self.dir.metadata()?;
        require((m.dev(), m.ino()) == (held.dev(), held.ino()))?;
        fs::remove_dir(name)?;
        self.live = false;
        Ok(())
    }
}

impl Drop for Exchange {
    fn drop(&mut self) {
        let _ = self.clean();
    }
}

fn mount(source: &CStr, dest: &CStr, flags: libc::c_ulong, options: &CStr) -> Result<()> {
    // SAFETY: static mount locations in the fixture's private namespace.
    check(unsafe {
        libc::mount(
            source.as_ptr(),
            dest.as_ptr(),
            source.as_ptr(),
            flags,
            options.as_ptr().cast(),
        )
    })
}

fn loopback() -> Result<()> {
    // SAFETY: the caller has joined and verified the client's private
    // namespace. This socket only reads and raises its loopback interface.
    unsafe {
        let fd = libc::socket(libc::AF_INET, libc::SOCK_DGRAM | libc::SOCK_CLOEXEC, 0);
        check(fd)?;
        let sock = OwnedFd::from_raw_fd(fd);
        let mut nic: libc::ifreq = std::mem::zeroed();
        nic.ifr_name[..2].copy_from_slice(&[b'l' as _, b'o' as _]);
        check(libc::ioctl(
            sock.as_raw_fd(),
            libc::SIOCGIFFLAGS as _,
            &mut nic,
        ))?;
        require(nic.ifr_ifru.ifru_flags & libc::IFF_LOOPBACK as i16 != 0)?;
        nic.ifr_ifru.ifru_flags |= libc::IFF_UP as i16;
        check(libc::ioctl(sock.as_raw_fd(), libc::SIOCSIFFLAGS as _, &nic))?;
        check(libc::ioctl(
            sock.as_raw_fd(),
            libc::SIOCGIFFLAGS as _,
            &mut nic,
        ))?;
        require(nic.ifr_ifru.ifru_flags & libc::IFF_UP as i16 != 0)?;
        // The 3.10 kernel may automatically create a dormant IPv6 tunnel.
        let mut tunnel: libc::ifreq = std::mem::zeroed();
        tunnel.ifr_name[..4].copy_from_slice(&[b's' as _, b'i' as _, b't' as _, b'0' as _]);
        if libc::ioctl(sock.as_raw_fd(), libc::SIOCGIFFLAGS as _, &mut tunnel) == 0 {
            require(tunnel.ifr_ifru.ifru_flags & libc::IFF_UP as i16 == 0)?;
        } else if Error::last_os_error().raw_os_error() != Some(libc::ENODEV) {
            return Err(Error::last_os_error());
        }
        Ok(())
    }
}

struct Tree;
impl Drop for Tree {
    fn drop(&mut self) {
        // SAFETY: only this private bind and its child mounts.
        unsafe {
            libc::chdir(c"/".as_ptr());
            libc::umount2(c"/data/test-server".as_ptr(), libc::MNT_DETACH);
        }
    }
}

// No further process may be spawned by this single-threaded launcher other
// than the server. The next child becomes PID 1 in its own PID namespace.
fn isolate(owner: &Session, exchange: &Exchange) -> Result<Tree> {
    let pid = owner.monitor_id();
    let net = File::open(format!("/proc/{pid}/ns/net"))?;
    let target = net.metadata()?;
    let outer = fs::metadata("/proc/self/ns/net")?;
    require(target.ino() != outer.ino())?;
    let client_pts = fs::metadata(format!("/proc/{pid}/cwd/dev/pts"))?;
    require(fs::canonicalize(SERVER)? == Path::new(SERVER))?;
    // SAFETY: only this guest process changes namespaces. The descriptor
    // belongs to the live Session monitor, never a caller-supplied PID.
    unsafe {
        check(libc::setns(net.as_raw_fd(), libc::CLONE_NEWNET))?;
        check(libc::unshare(
            libc::CLONE_NEWNS | libc::CLONE_NEWIPC | libc::CLONE_NEWPID,
        ))?;
        libc::umask(0);
    }
    require(fs::metadata("/proc/self/ns/net")?.ino() == target.ino())?;
    let interfaces = fs::read_to_string("/proc/net/dev")?;
    require(
        interfaces
            .lines()
            .skip(2)
            .filter_map(|l| l.split_once(':').map(|(n, _)| n.trim()))
            .all(|n| matches!(n, "lo" | "sit0")),
    )?;
    loopback()?;
    mount(c"none", c"/", libc::MS_PRIVATE | libc::MS_REC, c"")?;
    mount(
        c"/data/test-server",
        c"/data/test-server",
        libc::MS_BIND,
        c"",
    )?;
    let tree = Tree;
    std::env::set_current_dir(SERVER)?;
    mount(
        c"none",
        c".",
        libc::MS_BIND | libc::MS_REMOUNT | libc::MS_RDONLY | libc::MS_NOSUID | libc::MS_NODEV,
        c"",
    )?;
    for path in [".", "dev", "tmp", "run", "proc", "exchange"] {
        let m = fs::symlink_metadata(path)?;
        require(m.is_dir() && m.uid() == 0 && (path == "tmp" || m.mode() & 0o022 == 0))?;
    }
    mount(c"tmpfs", c"tmp", PRIVATE, c"mode=1777,size=16m")?;
    mount(c"tmpfs", c"run", PRIVATE, c"mode=755,size=16m")?;
    mount(c"tmpfs", c"dev", QUIET, c"mode=755,size=4m")?;
    for (path, major, minor) in [
        (c"dev/null", 1, 3),
        (c"dev/zero", 1, 5),
        (c"dev/random", 1, 8),
        (c"dev/urandom", 1, 9),
        (c"dev/tty", 5, 0),
    ] {
        // SAFETY: constant pseudo-devices only in the private /dev.
        check(unsafe {
            libc::mknod(
                path.as_ptr(),
                libc::S_IFCHR | 0o666,
                libc::makedev(major, minor),
            )
        })?;
    }
    fs::create_dir("dev/pts")?;
    mount(
        c"devpts",
        c"dev/pts",
        QUIET,
        c"newinstance,ptmxmode=0666,mode=620,gid=5",
    )?;
    if fs::metadata("dev/pts")?.dev() != client_pts.dev() {
        require(fs::metadata("dev/pts/ptmx")?.rdev() == libc::makedev(5, 2))?;
        symlink("pts/ptmx", "dev/ptmx")?;
    } else {
        // 3.10 without multiple devpts instances shares numbering. Require
        // the fixture's distinct login uid and the legacy clone device.
        require(
            !Path::new("dev/pts/ptmx").try_exists()?
                && fs::read_to_string("etc/passwd")?
                    .lines()
                    .any(|l| l.starts_with("Home:x:7350:7350:")),
        )?;
        // SAFETY: a new clone device inside the throwaway server's /dev.
        check(unsafe {
            libc::mknod(
                c"dev/ptmx".as_ptr(),
                libc::S_IFCHR | 0o666,
                libc::makedev(5, 2),
            )
        })?;
        println!("private devpts mount, shared numbering, different terminal owners");
    }
    symlink("/proc/self/fd", "dev/fd")?;
    // 3.10 rejects bind sources that still pin the earlier mount namespace.
    let local = private_dir("/data/desktop/home/Home/.lab-public", USER)?;
    let held = exchange.dir.metadata()?;
    let current = local.metadata()?;
    require((held.dev(), held.ino()) == (current.dev(), current.ino()))?;
    let source = CString::new(format!("/proc/self/fd/{}", local.as_raw_fd())).unwrap();
    mount(&source, c"exchange", libc::MS_BIND, c"")
        .map_err(|e| Error::other(format!("bind public keys: {e}")))?;
    mount(
        c"none",
        c"exchange",
        libc::MS_BIND | libc::MS_REMOUNT | PRIVATE,
        c"",
    )?;
    let check_dir = private_dir("exchange", USER)?.metadata()?;
    require((check_dir.dev(), check_dir.ino()) == (held.dev(), held.ino()))?;
    for item in fs::read_dir("/proc/self/fd")? {
        if let Ok(fd) = item?.file_name().to_string_lossy().parse::<RawFd>()
            && fd > 2
        {
            // SAFETY: change only close-on-exec before launching the server.
            check(unsafe { libc::fcntl(fd, libc::F_SETFD, libc::FD_CLOEXEC) })?;
        }
    }
    Ok(tree)
}

struct Server(Child);

impl Server {
    fn start(mode: &str) -> Result<Self> {
        let (read, write) = io::pipe()?;
        let (watch, writer) = (read.as_raw_fd(), write.as_raw_fd());
        let mut cmd = Command::new("/bin/bash");
        cmd.args(["/usr/local/bin/serve-lab.sh", mode])
            .env_clear()
            .env(
                "PATH",
                "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin",
            )
            .env("HOME", "/root")
            .env("LANG", "C.UTF-8")
            .stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::null());
        // SAFETY: only syscalls in the forked child. The pipe closes the
        // parent-death race even though PID 1 cannot see the outer parent.
        unsafe {
            cmd.pre_exec(move || {
                check(libc::close(writer))?;
                check(libc::prctl(libc::PR_SET_PDEATHSIG, libc::SIGKILL))?;
                let mut p = libc::pollfd {
                    fd: watch,
                    events: libc::POLLIN,
                    revents: 0,
                };
                if libc::getpid() != 1 || libc::poll(&mut p, 1, 0) != 0 {
                    return Err(Error::from_raw_os_error(libc::ECHILD));
                }
                check(libc::setsid())?;
                mount(c"proc", c"proc", PRIVATE | libc::MS_RDONLY, c"")?;
                check(libc::chroot(c".".as_ptr()))?;
                check(libc::chdir(c"/".as_ptr()))?;
                libc::umask(0o077);
                Ok(())
            });
        }
        let child = cmd.spawn()?;
        drop(write);
        Ok(Self(child))
    }

    fn stop(&mut self) -> Result<()> {
        if self.0.try_wait()?.is_none() {
            self.0.kill()?;
        }
        self.0.wait()?;
        Ok(())
    }
}

impl Drop for Server {
    fn drop(&mut self) {
        let _ = self.stop();
    }
}

fn observe(owner: &mut Session, server: &mut Server, mode: &str) -> Result<()> {
    let mut client = owner.channel().try_clone()?;
    let mut service = server.0.stdout.take().ok_or(ErrorKind::BrokenPipe)?;
    let mut fds = [client.as_raw_fd(), service.as_raw_fd()].map(|fd| libc::pollfd {
        fd,
        events: libc::POLLIN,
        revents: 0,
    });
    let mut lines = [Vec::new(), Vec::new()];
    let mut passed = [false; 2];
    let mut paused = false;
    let pass = format!("PASS {mode}");
    let fail = format!("FAIL {mode}");
    let end = Instant::now() + Duration::from_secs(150);
    while Instant::now() < end {
        // SAFETY: both input descriptors remain open throughout this loop.
        let n = unsafe { libc::poll(fds.as_mut_ptr(), 2, 250) };
        if n < 0 && Error::last_os_error().kind() == ErrorKind::Interrupted {
            continue;
        }
        check(n)?;
        for i in 0..2 {
            if fds[i].revents == 0 {
                continue;
            }
            let mut buf = [0; 512];
            let count = if i == 0 {
                client.read(&mut buf)?
            } else {
                service.read(&mut buf)?
            };
            if count == 0 {
                fds[i].fd = -1;
                continue;
            }
            for &byte in &buf[..count] {
                let line = &mut lines[i];
                if byte != b'\n' {
                    if line.len() < 80 {
                        line.push(byte);
                    }
                    continue;
                }
                // Never echo arbitrary command output, credentials or logs.
                let tag = std::str::from_utf8(line).unwrap_or_default();
                let side = if i == 0 { "desktop" } else { "server" };
                if tag == pass {
                    passed[i] = true;
                    println!("{side} PASS {mode}");
                } else if tag == fail {
                    return Err(Error::other(format!("{side} failed {mode}")));
                } else if i == 0 && tag == "PAUSE" {
                    require(mode == "mosh" && !paused)?;
                    owner.freeze()?;
                    std::thread::sleep(Duration::from_secs(3));
                    require(owner.frozen()?)?;
                    owner.resume()?;
                    client.write_all(b"OPEN\n")?;
                    paused = true;
                    println!("mosh resumed after three frozen seconds");
                } else if let Some(step) = tag.strip_prefix(&pass).and_then(|s| s.strip_prefix(' '))
                    && matches!(
                        step,
                        "keyboard" | "resize" | "drop" | "reconnect" | "resume" | "exit"
                    )
                {
                    println!("{side} PASS {mode} {step}");
                }
                line.clear();
            }
        }
        if let Some(status) = server.0.try_wait()? {
            return Err(Error::other(format!("server ended early {status}")));
        }
        if fds[0].fd < 0
            && let Some(status) = owner.try_wait()?
        {
            if status.success() && passed == [true, true] && (mode != "mosh" || paused) {
                return Ok(());
            }
            return Err(Error::other(format!("incomplete desktop check {status}")));
        }
    }
    Err(ErrorKind::TimedOut.into())
}

fn main() -> Result<()> {
    // SAFETY: identity queries only. No host run or caller-selected path.
    require(
        cfg!(all(target_arch = "arm", target_endian = "little"))
            && unsafe { libc::getuid() == 0 && libc::geteuid() == 0 }
            && fs::read_to_string("/proc/sys/kernel/osrelease")?.starts_with("3.10."),
    )?;
    session::supervise()?;
    let args: Vec<_> = std::env::args().collect();
    if args.len() != 2 || !matches!(args[1].as_str(), "ssh" | "tmux" | "mosh") {
        return Err(ErrorKind::InvalidInput.into());
    }
    let mode = &args[1];
    let mut exchange = Exchange::new()?;
    let mut desktop = Session::spawn(
        Path::new(CLIENT),
        204,
        &["/usr/local/bin/term-check.sh", "1920", mode, "smoke"],
    )?;
    let tree = isolate(&desktop, &exchange)?;
    let mut server = Server::start(mode).map_err(|e| Error::other(format!("server start: {e}")))?;
    let result = observe(&mut desktop, &mut server, mode);
    server.stop()?;
    desktop.stop()?;
    drop(tree);
    exchange.clean()?;
    result
}
