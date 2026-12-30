// SPDX-License-Identifier: GPL-2.0-or-later
//! Private guest integration test. The staged root contains the guest
//! example as /usr/local/bin/bridge-guest, plus labwc and swaybg.
//! No physical devices, user documents, sound grant or network.
use lumo_desktop::{
    Input, RemoteExit, WIDTH,
    channel::Control,
    session::{self, Session},
};
use std::io::{self, Read, Result};
use std::path::Path;
use std::time::{Duration, Instant};

const START: &str = r#"
    set -eu
    export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
    export XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=labwc WAYLAND_DISPLAY=wayland-0
    export XKB_DEFAULT_LAYOUT=de
    mkdir -p "$HOME/.config/labwc"
    echo '<labwc_config><core><xwaylandPersistence>no</xwaylandPersistence></core></labwc_config>' > "$HOME/.config/labwc/rc.xml"
    labwc </dev/null >/dev/null 2>&1 &
    pid=$!
    i=0
    while [ ! -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]; do
        kill -0 "$pid"
        i=$((i+1))
        [ "$i" -lt 100 ]
        sleep 0.1
    done
    swaybg -c '#17334c' </dev/null >/dev/null 2>&1 &
    exec /usr/local/bin/bridge-guest --channel
"#;

fn main() -> Result<()> {
    session::supervise()?;
    let root = std::env::args().nth(1).ok_or(io::ErrorKind::InvalidInput)?;
    let mut session = Session::spawn(Path::new(&root), 610, &["/bin/sh", "-c", START])?;
    let exit = RemoteExit::new(&session)?;
    let mut seat = Control::attach(session.channel())?;
    let end = Instant::now() + Duration::from_secs(8);
    let mut row = [0u32; WIDTH as usize];
    while Instant::now() < end {
        if let Some(frame) = seat.poll(Duration::from_millis(100))? {
            frame.row(0, 40, &mut row)?;
            if row[40] == 0xff17334c {
                break;
            }
        }
    }
    if row[40] != 0xff17334c {
        return Err(io::Error::other("background absent"));
    }
    println!("1920x1080 shared frame, generated background verified");
    for code in [102, 29, 56, 125] {
        seat.input(Input::Key { code, value: 1 })?;
        seat.input(Input::Key { code, value: 0 })?;
    }
    seat.input(Input::Motion { dx: 180, dy: 65 })?;
    seat.input(Input::Wheel { x: 0, y: 120 })?;
    seat.input(Input::Cancel)?;
    let _ = seat.poll(Duration::from_millis(150))?;
    assert!(!exit.remote_down(0x13)?);
    assert!(session.try_wait()?.is_none());
    assert!(exit.remote_down(0x23)?);
    assert!(!session.visible());
    let status = session.stop()?;
    assert!(status.success());
    assert_eq!(session.channel().read(&mut [0])?, 0);
    println!("keyboard Home retained, remote Home ended supervisor and closed frame stream");
    Ok(())
}
