// SPDX-License-Identifier: GPL-2.0-or-later
//! Synthetic ARM guest only. lxqt ROOT NEW.ppm 1280 de '' 24 [keys]
//! Keep the test's control descriptor out of every desktop application.
use lumo_desktop::{
    HEIGHT, Input, RemoteExit, WIDTH,
    channel::{Control, Update},
    session::{self, Session},
};
use std::fs::File;
use std::io::{self, BufWriter, Read, Result, Write};
use std::path::Path;
use std::thread::sleep;
use std::time::{Duration, Instant};

const START: &str = r#"
    set -eu
    export WAYLAND_DISPLAY=wayland-0 XDG_SESSION_TYPE=wayland
    export XKB_DEFAULT_LAYOUT="$2" XKB_DEFAULT_VARIANT="$3"
    /bin/bash /usr/local/bin/lumo-session "$1" "$2" "$3" "$4" </dev/null >/dev/null 2>&1 &
    desktop=$!
    for ((i=0;i<125;i++)); do
        [[ -e /run/user/lumo-ready && -S /run/user/wayland-0 ]] && break
        kill -0 "$desktop"
        sleep .1
    done
    test -e /run/user/lumo-ready
    /usr/local/bin/bridge-guest --channel
    if [[ $5 == keys ]]; then
        # The first image is complete. Start a new seat and a normal Wayland
        # client on that seat. Only five yes/no results leave the filter.
        exec 7<&0
        /usr/local/bin/bridge-guest --channel <&7 7<&- &
        worker=$!
        exec 7<&-
        sleep .35
        /usr/local/bin/wev </dev/null 2>/dev/null | awk -v layout="$2" '
            /depressed: 00000004/ {ctrl=1}
            /depressed: 00000008/ {alt=1}
            /depressed: 00000040/ {super=1}
            $1=="sym:" && $2=="Home" {home=1}
            $1=="sym:" && $2==(layout=="de" ? "z" : "y") {letter=1}
            $1=="sym:" || $1=="depressed:" {
                f="/run/user/proof"
                printf "%d%d%d%d%d",ctrl,alt,super,home,letter >f
                close(f)
            }' >/dev/null 2>/dev/null &
        wait "$worker"
        sleep .3
        proof=00000
        if [[ -f /run/user/proof ]]; then proof=$(</run/user/proof); fi
        [[ $proof =~ ^[01]{5}$ ]] || proof=00000
        printf '%s' "$proof"
    fi
    wait "$desktop"
"#;

fn picture(update: &Update<'_>, path: &Path, scaled: bool) -> Result<()> {
    let mut out = BufWriter::new(File::create_new(path)?);
    writeln!(out, "P6\n{WIDTH} {HEIGHT}\n255")?;
    let mut row = [0u32; WIDTH as usize];
    let mut previous = row;
    let mut edges = 0;
    for y in 0..HEIGHT {
        update.row(0, y, &mut row)?;
        // The bridge's exact 3:2 scale repeats the first of each pair.
        if scaled
            && ((y % 3 == 1 && row != previous)
                || row.as_chunks::<3>().0.iter().any(|p| p[0] != p[1]))
        {
            return Err(io::Error::other("expected a scaled 720p frame"));
        }
        edges += row.windows(2).filter(|p| p[0] != p[1]).count();
        previous = row;
        for p in row {
            out.write_all(&[(p >> 16) as u8, (p >> 8) as u8, p as u8])?;
        }
    }
    out.flush()?;
    if edges < 1000 {
        return Err(io::Error::other("desktop has too little visible content"));
    }
    Ok(())
}

fn keyboard(session: &Session) -> Result<()> {
    let mut control = Control::attach(session.channel())?;
    sleep(Duration::from_secs(2));
    // Y's physical position, Ctrl, Alt, Super and Home. Extra Home taps
    // flush the diagnostic client's pipe without writing any typed text.
    for code in [21, 29, 56, 125, 102].into_iter().chain([102; 10]) {
        for value in [1, 0] {
            control.input(Input::Key { code, value })?;
            sleep(Duration::from_millis(24));
        }
    }
    control.stop()?;
    let mut flags = [0; 5];
    session.channel().read_exact(&mut flags)?;
    for (label, flag) in ["Ctrl", "Alt", "Super", "Home", "layout"]
        .into_iter()
        .zip(flags)
    {
        println!("Wayland {label} observed={}", flag == b'1');
    }
    if flags != *b"11111" {
        return Err(io::Error::other("incomplete Wayland key check"));
    }
    Ok(())
}

fn main() -> Result<()> {
    session::supervise()?;
    let args: Vec<_> = std::env::args().skip(1).collect();
    let [root, path, width, layout, variant, clock, rest @ ..] = args.as_slice() else {
        return Err(io::ErrorKind::InvalidInput.into());
    };
    let valid = |name: &str| {
        name.len() <= 64
            && name
                .bytes()
                .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_'))
    };
    let keys = matches!(rest, [s] if s == "keys");
    if !matches!(width.as_str(), "1280" | "1920")
        || !matches!(clock.as_str(), "12" | "24")
        || layout.is_empty()
        || !valid(layout)
        || !valid(variant)
        || (!rest.is_empty() && !keys)
        || (keys && (!matches!(layout.as_str(), "us" | "de") || !variant.is_empty()))
    {
        return Err(io::ErrorKind::InvalidInput.into());
    }
    let test = if keys { "keys" } else { "picture" };
    let argv = [
        "/bin/bash",
        "-c",
        START,
        "lxqt",
        width,
        layout,
        variant,
        clock,
        test,
    ];
    let mut session = Session::spawn(Path::new(root), 610, &argv)?;
    let exit = RemoteExit::new(&session)?;
    let mut control = Control::attach(session.channel())?;
    sleep(Duration::from_secs(1));
    let end = Instant::now() + Duration::from_secs(8);
    loop {
        if let Some(frame) = control.poll(Duration::from_millis(200))? {
            picture(&frame, Path::new(path), width == "1280")?;
            break;
        }
        if Instant::now() >= end {
            return Err(io::ErrorKind::TimedOut.into());
        }
    }
    control.stop()?;
    println!("LXQt shared frame from {width} wide to {WIDTH}x{HEIGHT}");
    let result = if keys { keyboard(&session) } else { Ok(()) };
    assert!(exit.remote_down(0x12)?);
    assert!(!session.visible());
    assert!(session.stop()?.success());
    println!("remote Exit closed the desktop");
    result
}
