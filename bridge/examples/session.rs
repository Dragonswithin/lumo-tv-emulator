// SPDX-License-Identifier: GPL-2.0-or-later
//! Run only in a disposable ARM guest, e.g. /data/session /data/desktop.
//! No playback, no access to a TV, no host commands or mounts.
use lumo_desktop::session::{self, Session};
use std::io::{Error, ErrorKind, Read, Result};
use std::path::Path;
use std::process::{self, Command};
use std::time::{Duration, Instant};

const HOLD: &str = r#"
    set -eu
    stage=users
    trap 'if [ "$?" != 0 ]; then printf "%s" "$stage"; fi' EXIT
    test "$$" = 1
    test "$(id -u):$(id -g):$(id -G)" = 7349:7349:7349
    stage=paths
    test "$HOME" = /home/Home
    test "$(stat -c '%a:%u:%g' "$HOME")" = 700:7349:7349
    test ! -w /home
    test "$(stat -c '%a:%u' /run/user)" = 700:7349
    test -z "${DESKTOP_PCM_FD-}"
    test -z "${LUMO_SESSION_SENTINEL-}"
    test ! -e /run/user/seen
    stage=mount
    test ! -e /data
    test ! -e /dev/lumo-desktop
    test ! -e /dev/hidtvreg
    test ! -e /dev/snd
    test ! -w /proc/sys/kernel/hostname
    stage=limit
    grep -q 'memory:/lumo-desktop$' /proc/self/cgroup
    stage=perms
    grep -q '^CapEff:.*0000000000000000$' /proc/self/status
    grep -q '^CapPrm:.*0000000000000000$' /proc/self/status
    stage=spawn
    touch /run/user/seen
    sleep 600 &
    kill -0 "$!"
    printf ready
    wait
"#;

fn hold(root: &Path) -> Result<Session> {
    let session = Session::spawn(root, 610, &["/bin/sh", "-c", HOLD])?;
    let mut channel = session.channel();
    channel.set_read_timeout(Some(Duration::from_secs(8)))?;
    let mut hello = [0; 5];
    channel.read_exact(&mut hello)?;
    if &hello != b"ready" {
        return Err(Error::other(format!(
            "guest failed stage {}",
            String::from_utf8_lossy(&hello)
        )));
    }
    Ok(session)
}

fn stopped(mut session: Session) -> Result<()> {
    assert!(session.try_wait()?.is_none());
    assert!(session.stop()?.success());
    // The background sleeper also inherited stdout. Its disappearance is
    // necessary for EOF, even if its immediate parent died first.
    assert_eq!(session.channel().read(&mut [0])?, 0);
    assert!(session.stop()?.success());
    Ok(())
}

// Use an exclusive sample folder. Never inspect the user's .ssh directory.
fn private_home(root: &Path) -> Result<()> {
    let folder = format!(".session-test-{}", process::id());
    for script in [
        r#"
        cd "$HOME"
        test "$(stat -c '%a:%u:%g' .)" = 700:7349:7349
        mkdir "$1"
        mkdir "$1/.ssh"
        printf sample > "$1/.ssh/known_hosts"
        printf placeholder > "$1/.ssh/key"
        touch /run/user/transient
        "#,
        r#"
        cd "$HOME"
        test ! -e /run/user/transient
        test "$(stat -c '%a:%u:%g' "$1/.ssh")" = 700:7349:7349
        test "$(stat -c '%a:%u:%g' "$1/.ssh/key")" = 600:7349:7349
        test "$(stat -c '%a:%u:%g' "$1/.ssh/known_hosts")" = 600:7349:7349
        test "$(cat "$1/.ssh/key")" = placeholder
        test "$(cat "$1/.ssh/known_hosts")" = sample
        rm "$1/.ssh/key" "$1/.ssh/known_hosts"
        rmdir "$1/.ssh" "$1"
        "#,
    ] {
        let mut session = Session::spawn(root, 610, &["/bin/sh", "-ec", script, "--", &folder])?;
        assert!(session.wait()?.success());
    }
    println!(
        "Home persisted across two starts, 0700 directories, 0600 sample files, empty runtime"
    );
    Ok(())
}

fn main() -> Result<()> {
    session::supervise()?;
    let args: Vec<_> = std::env::args().collect();
    let root = Path::new(args.get(1).ok_or(ErrorKind::InvalidInput)?);
    if matches!(args.get(2).map(String::as_str), Some("abandon" | "orphan")) {
        if !cfg!(target_arch = "arm") {
            return Err(ErrorKind::PermissionDenied.into());
        }
        let running = hold(root)?;
        running.freeze()?;
        if args[2] == "orphan" {
            // SAFETY: only the unreaped child of this disposable test.
            assert_eq!(
                unsafe { libc::kill(running.monitor_id() as i32, libc::SIGKILL) },
                0
            );
            std::thread::sleep(Duration::from_millis(150));
        }
        // SAFETY: this helper owns no host resources, only synthetic state.
        unsafe {
            libc::raise(libc::SIGKILL);
        }
        process::exit(125);
    }
    let missing = Session::spawn(root, 610, &["/no-such-program"])
        .err()
        .ok_or_else(|| Error::other("missing executable accepted"))?;
    assert_eq!(missing.kind(), ErrorKind::NotFound);
    println!("missing executable refused");
    private_home(root)?;
    stopped(hold(root)?)?;
    println!("610 MiB limit read back, uid/gid 7349, no capabilities, private run, descendant EOF");
    for action in ["abandon", "orphan"] {
        let death = Command::new("/proc/self/exe")
            .arg(root)
            .arg(action)
            .env("LUMO_SESSION_SENTINEL", "hidden")
            .status()?;
        assert_eq!(
            std::os::unix::process::ExitStatusExt::signal(&death),
            Some(libc::SIGKILL)
        );
        let until = Instant::now() + Duration::from_secs(5);
        loop {
            match hold(root) {
                Err(e) if e.kind() == ErrorKind::AlreadyExists && Instant::now() < until => {
                    std::thread::sleep(Duration::from_millis(50))
                }
                result => {
                    stopped(result?)?;
                    break;
                }
            }
        }
        println!("{action} frozen SIGKILL recovered, namespace and single slot released");
    }
    for code in [0x12, 0x23, 0xb5] {
        let mut active = hold(root)?;
        assert!(lumo_desktop::RemoteExit::new(&active)?.remote_down(code)?);
        active.freeze()?;
        assert!(active.frozen()?);
        active.reserve(1223)?;
        assert!(active.pressure_pending(Duration::from_secs(2))?);
        active.resume()?;
        assert!(active.visible());
        active.freeze()?;
        assert!(active.stop()?.success());
        assert_eq!(active.channel().read(&mut [0])?, 0);
    }
    println!("Remote Home and Exit hid the desktop, freeze and resume, stop from frozen");
    let (mut session, mut audio) = Session::with_pcm(
        root,
        810,
        &[
            "/bin/sh",
            "-c",
            r#"printf '\001\002\003\004' >&"$DESKTOP_PCM_FD""#,
        ],
    )?;
    assert!(session.wait()?.success());
    assert_eq!(
        audio.next_block().unwrap_err().kind(),
        ErrorKind::WouldBlock
    );
    assert_eq!(audio.next_block()?, Some([1, 2, 3, 4].as_slice()));
    assert_eq!(audio.next_block()?, None);
    println!("810 MiB limit read back, clean exit, one stereo pair, EOF");
    Ok(())
}
