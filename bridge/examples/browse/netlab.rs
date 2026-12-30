// SPDX-License-Identifier: GPL-2.0-or-later
//! Test-only network in a new namespace. Every fixture address is a
//! local alias on the private loopback. No route leaves this guest lab.
use lumo_desktop::network::{address::Routes, firewall};
use std::fs;
use std::io::{self, ErrorKind, Write};
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr};
use std::os::unix::fs::MetadataExt;
use std::os::unix::process::CommandExt;
use std::process::{Command, Stdio};

#[path = "../../src/offline.rs"]
mod offline;

pub const PUBLIC: IpAddr = IpAddr::V4(Ipv4Addr::new(11, 24, 36, 49));
pub const SILENT: IpAddr = IpAddr::V4(Ipv4Addr::new(11, 24, 36, 50));
pub const HOME: IpAddr = IpAddr::V4(Ipv4Addr::new(192, 168, 81, 20));
pub const TV: IpAddr = IpAddr::V4(Ipv4Addr::new(192, 168, 81, 10));
pub const PUBLIC6: IpAddr = IpAddr::V6(Ipv6Addr::new(0x2401, 0x7210, 3, 6, 0, 0, 0, 11));
pub const HOME6: IpAddr = IpAddr::V6(Ipv6Addr::new(0xfd12, 8, 3, 6, 0, 0, 0, 22));
pub const TV6: IpAddr = IpAddr::V6(Ipv6Addr::new(0xfd12, 8, 3, 6, 0, 0, 0, 12));
pub const CASES: [IpAddr; 6] = [PUBLIC, HOME, TV, PUBLIC6, HOME6, TV6];

pub fn require(ok: bool) -> io::Result<()> {
    ok.then_some(())
        .ok_or_else(|| ErrorKind::PermissionDenied.into())
}

pub fn routes() -> io::Result<Routes> {
    Routes::new(&[TV, TV6], &[(TV, 24), (TV6, 64)], [true, true])
}

fn install(routes: &Routes, ipv6: bool, server: Option<IpAddr>) -> io::Result<()> {
    let exe = if ipv6 {
        "/usr/sbin/ip6tables-legacy-restore"
    } else {
        "/usr/sbin/iptables-legacy-restore"
    };
    let mut cmd = Command::new(exe);
    cmd.env_clear().arg("--noflush").stdin(Stdio::piped());
    // SAFETY: this child uses only the disposable tool root.
    unsafe {
        cmd.pre_exec(|| {
            if libc::chroot(c"/data/relay-tools".as_ptr()) != 0 || libc::chdir(c"/".as_ptr()) != 0 {
                return Err(io::Error::last_os_error());
            }
            Ok(())
        });
    }
    // Deliberately unanswered alias in the isolated lab only.
    let mut rules = match server {
        Some(address) => lumo_desktop::network::dns::Pinned::new(routes, address)?.rules(ipv6),
        None => firewall::rules(routes, ipv6),
    };
    if !ipv6 {
        rules = rules.replace(
            "COMMIT\n",
            &format!("-I OUTPUT 1 -d {SILENT}/32 -p 6 -j DROP\nCOMMIT\n"),
        );
    }
    let mut job = cmd.spawn()?;
    let sent = job.stdin.take().unwrap().write_all(rules.as_bytes());
    let result = job.wait()?;
    sent?;
    require(result.success())?;
    eprintln!("owner filter committed ipv6={ipv6}");
    Ok(())
}

pub fn setup() -> io::Result<()> {
    prepare(None)
}

#[allow(dead_code)]
pub fn setup_dns(server: IpAddr) -> io::Result<()> {
    require(server == HOME)?;
    prepare(Some(server))
}

fn prepare(server: Option<IpAddr>) -> io::Result<()> {
    require(
        cfg!(all(target_arch = "arm", target_endian = "little"))
            && fs::read_to_string("/proc/sys/kernel/osrelease")?.trim() == "3.10.0",
    )?;
    // SAFETY: read-only identity check in the disposable outer guest.
    require(unsafe { libc::getuid() == 0 && libc::geteuid() == 0 })?;
    let root = fs::symlink_metadata("/data/relay-tools")?;
    require(root.uid() == 0 && root.is_dir() && root.mode() & 0o022 == 0)?;
    offline::isolate(0, true)?;
    require(fs::read_to_string("/proc/net/route")?.lines().count() <= 1)?;
    for ip in CASES.into_iter().chain([SILENT]) {
        let bits = if ip.is_ipv6() { 128 } else { 32 };
        require(
            Command::new("/data/busybox")
                .env_clear()
                .args(["ip", "addr", "add", &format!("{ip}/{bits}"), "dev", "lo"])
                .status()?
                .success(),
        )?;
    }
    eprintln!("isolated private aliases ready");
    let r = routes()?;
    install(&r, false, server)?;
    install(&r, true, server)?;
    Ok(())
}

pub fn drop_identity(uid: u32) -> io::Result<()> {
    require(matches!(uid, firewall::INTERNET_UID | firewall::HOME_UID))?;
    // SAFETY: only called before any threads in a dedicated guest child.
    unsafe {
        if libc::setgroups(0, std::ptr::null()) != 0
            || libc::setgid(uid) != 0
            || libc::setuid(uid) != 0
            || libc::prctl(libc::PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0
        {
            return Err(io::Error::last_os_error());
        }
    }
    Ok(())
}
