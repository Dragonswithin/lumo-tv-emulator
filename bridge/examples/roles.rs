// SPDX-License-Identifier: GPL-2.0-or-later
//! Disposable ARM guest, no arguments. In the synthetic browser root only,
//! use cbc13e6 launch, desk/assets/index.html and study/role-check.c as
//! foreground/view and both child-bin executables. Start with a fresh Home.
use lumo_desktop::{
    browser::{self, Browser},
    session::{self, Session},
};
use std::io::{Error, ErrorKind, Read, Result, Write};
use std::path::Path;
use std::time::{Duration, Instant};

// Real desktop side of the isolation check. Never reuse a pre-existing .ssh
// directory. The only data returned over the control channel are fixed bytes.
const DESKTOP: &str = r#"
    set -eu
    umask 077
    cd /home/Home
    [[ $UID == 7349 && $EUID == 7349 ]]
    sample=Downloads/role-check.txt
    [[ -d Downloads && ! -L Downloads && ! -e $sample && ! -L $sample ]]
    mkdir .ssh
    trap 'rm -f .ssh/dummy; rmdir .ssh' EXIT
    printf sample >.ssh/dummy
    export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
    export XDG_SESSION_TYPE=wayland
    dbus-run-session -- labwc </dev/null >/dev/null 2>&1 &
    desktop=$!
    for ((i=0;i<150;i++)); do
        [[ -S /run/user/wayland-0 ]] && break
        kill -0 "$desktop"
        sleep .075
    done
    [[ -S /run/user/wayland-0 && -s .ssh/dummy ]]
    printf R
    read -r -t 45 command
    [[ $command == check && -S /run/user/wayland-0 && -s .ssh/dummy ]]
    [[ -f $sample && ! -L $sample && -r $sample && -w $sample ]]
    [[ $(stat -c '%u:%g:%a:%s' "$sample") == 26189:7349:660:14 ]]
    [[ $(<"$sample") == 'Shared sample' ]]
    printf Y
"#;

// Accept the complete set of named results in order, including the final LF.
// An unavailable IPv6 family is distinct from a seccomp denial in NET.
fn expected(net: &str) -> String {
    let checks = concat!(
        "uid_ok=yes profile_ok=yes downloads_ok=yes cookies_ok=yes",
        " home_hidden=yes ssh_dummy_hidden=yes proc3_hidden=yes",
        " no_wayland=yes clipboard_blocked=yes primary_blocked=yes data_control_blocked=yes",
        " virtual_keyboard_blocked=yes virtual_pointer_blocked=yes",
        " screencopy_blocked=yes ext_image_capture_blocked=yes"
    );
    let denied = "ipv4_open=no ipv6_open=no ipv6_unsupported=no";
    format!(
        "UI shared_sample_ok=yes\nUI {checks} {denied} pass=yes\n\
         WEB {checks} {denied} pass=yes\nNET {checks} ipv4_open=yes {net} pass=yes\n\
         ROLE_CHECK pass=yes\n"
    )
}

fn check_tab(owner: &Session) -> Result<String> {
    let mut tab = Browser::open(owner, Path::new("/data/browser-root"))?;
    tab.set_nonblocking(true)?;
    let mut bytes = [0; 2048];
    let mut used = 0;
    let until = Instant::now() + Duration::from_secs(30);
    loop {
        if Instant::now() >= until {
            return Err(ErrorKind::TimedOut.into());
        }
        if used == bytes.len() {
            return Err(Error::other("oversized role report"));
        }
        match tab.stdout()?.read(&mut bytes[used..]) {
            Ok(0) => break,
            Ok(n) => used += n,
            Err(e) if e.kind() == ErrorKind::Interrupted => continue,
            Err(e) if e.kind() == ErrorKind::WouldBlock => {
                std::thread::sleep(Duration::from_millis(20));
            }
            Err(e) => return Err(e),
        }
    }
    let status = tab.close()?;
    if !status.success() || tab.pressure_stopped() {
        return Err(Error::other(format!("role launcher failed ({status})")));
    }
    for net in [
        "ipv6_open=yes ipv6_unsupported=no",
        "ipv6_open=no ipv6_unsupported=yes",
    ] {
        let report = expected(net);
        if report.as_bytes() == &bytes[..used] {
            return Ok(report);
        }
    }
    Err(Error::other("invalid or incomplete role report"))
}

fn main() -> Result<()> {
    browser::supervise()?;
    session::supervise()?;
    if !cfg!(target_arch = "arm") || std::env::args_os().len() != 1 {
        return Err(ErrorKind::InvalidInput.into());
    }
    let mut owner = Session::spawn(
        Path::new("/data/desktop"),
        session::BROWSER_SESSION_MIB,
        &["/bin/bash", "-c", DESKTOP],
    )?;
    let mut channel = owner.channel();
    channel.set_read_timeout(Some(Duration::from_secs(16)))?;
    let mut marker = [0];
    channel.read_exact(&mut marker)?;
    if marker != *b"R" {
        return Err(Error::other("desktop controls absent"));
    }
    let report = check_tab(&owner)?;
    channel.write_all(b"check\n")?;
    channel.read_exact(&mut marker)?;
    if marker != *b"Y" || channel.read(&mut marker)? != 0 || !owner.wait()?.success() {
        return Err(Error::other("desktop sample or shutdown failed"));
    }
    print!("{report}");
    println!("DESKTOP shared_read=yes shared_write_access=yes eof=yes pass=yes");
    Ok(())
}
