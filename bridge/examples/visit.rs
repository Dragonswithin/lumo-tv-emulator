// SPDX-License-Identifier: GPL-2.0-or-later
//! Headless guest-only fixture. The Base renderer supplies a synthetic Hub row.
//! The three interior frames come through the ordinary read-only bridge.
use lumo_desktop::{
    HEIGHT, Input, RemoteExit, WIDTH,
    channel::{Control, Receiver, Sender, Update},
    session::{self, Decision, End, Prompt, Session},
};
use std::{
    fs,
    io::{self, Result, Write},
    path::Path,
    thread::sleep,
    time::{Duration, Instant},
};

const START: &str = r#"
set -eu
export WAYLAND_DISPLAY=wayland-0 XDG_SESSION_TYPE=wayland
export XKB_DEFAULT_LAYOUT=us
/bin/bash /usr/local/bin/lumo-session 1280 us '' 12 PST8PDT,M3.2.0,M11.1.0 </dev/null >/dev/null 2>&1 &
owner=$!
trap 'kill -TERM "$owner" 2>/dev/null || :' EXIT
for ((i=0;i<600;i++)); do
    [[ -f /run/user/lumo-ready && -S /run/user/wayland-0 ]] && break
    kill -0 "$owner"
    sleep .05
done
[[ -f /run/user/lumo-ready ]]
if [[ $1 == hung ]]; then
    kill -STOP "$(cat /run/user/sample-pid)"
fi
printf R
exec 7<&0
/usr/local/bin/bridge-guest --channel <&7 7<&- &
worker=$!
exec 7<&-
wait -n "$owner" "$worker"
"#;

fn memory(label: &str) -> Result<()> {
    let text = fs::read_to_string("/proc/meminfo")?;
    let mut total = 0;
    print!("{label}");
    for name in ["MemFree:", "Buffers:", "Cached:"] {
        let value = text
            .lines()
            .find(|s| s.starts_with(name))
            .and_then(|l| l.split_whitespace().nth(1))
            .and_then(|x| x.parse::<u64>().ok())
            .ok_or(io::ErrorKind::InvalidData)?;
        print!(" {}={value}", name.trim_end_matches(':'));
        total += value;
    }
    println!(" free_plus_cache_KiB={total}");
    Ok(())
}

fn key(seat: &mut Sender, code: u16) -> Result<()> {
    for value in [1, 0] {
        seat.input(Input::Key { code, value })?;
        sleep(Duration::from_millis(35));
    }
    Ok(())
}

fn pixels(update: &Update<'_>) -> Result<Vec<u32>> {
    let mut data = vec![0u32; (WIDTH * HEIGHT) as usize];
    for (y, row) in data
        .as_chunks_mut::<{ WIDTH as usize }>()
        .0
        .iter_mut()
        .enumerate()
    {
        update.row(0, y as u32, row)?;
    }
    Ok(data)
}
fn save(data: &[u32], path: &str) -> Result<()> {
    let mut image = Vec::with_capacity(data.len() * 3);
    for p in data {
        image.extend([(*p >> 16) as u8, (*p >> 8) as u8, *p as u8]);
    }
    let mut out = fs::File::create_new(path)?;
    writeln!(out, "P6\n{WIDTH} {HEIGHT}\n255")?;
    out.write_all(&image)?;
    println!("captured {path}");
    Ok(())
}
fn shot(seat: &mut Sender, frames: &mut Receiver<'_>, path: &str, wait: u64) -> Result<()> {
    let end = Instant::now() + Duration::from_millis(wait);
    while Instant::now() < end {
        let _ = frames.poll(Duration::from_millis(120))?;
    }
    seat.input(Input::Motion { dx: 2, dy: 0 })?;
    let update = frames
        .poll(Duration::from_secs(2))?
        .ok_or(io::ErrorKind::TimedOut)?;
    save(&pixels(&update)?, path)
}
fn pressure(d: &Session, keys: &mut Sender) -> Result<Prompt> {
    d.park(keys)?;
    // Budget request only. No load or global OOM in the guest or host.
    d.reserve(1223)?;
    assert!(d.pressure_pending(Duration::from_secs(2))?);
    let start = Instant::now();
    let ask = d
        .ask_end(keys, End::Memory)?
        .ok_or(io::Error::other("unsaved window lost"))?;
    assert!(d.frozen()? && !d.visible());
    println!(
        "{} {:?} after {:.3}s, initial={:?}",
        Prompt::MESSAGE,
        Prompt::BUTTONS,
        start.elapsed().as_secs_f64(),
        ask.initial()
    );
    Ok(ask)
}

fn main() -> Result<()> {
    session::supervise()?;
    if !cfg!(target_arch = "arm") {
        return Err(io::ErrorKind::PermissionDenied.into());
    }
    let case = std::env::args().nth(1).unwrap_or("edit".into());
    if !matches!(case.as_str(), "edit" | "hung" | "clean" | "menu") {
        return Err(io::ErrorKind::InvalidInput.into());
    }
    let dir = Path::new("/data").join(format!("visit-{case}"));
    fs::create_dir(&dir)?;
    std::env::set_current_dir(&dir)?;
    memory("before")?;
    let mut desktop = Session::spawn(
        Path::new("/data/desktop"),
        460,
        &["/bin/bash", "-c", START, "demo", &case],
    )?;
    let exit = RemoteExit::new(&desktop)?;
    {
        let mut ready = [0u8; 1];
        let mut channel = desktop.channel();
        channel.set_read_timeout(Some(Duration::from_secs(40)))?;
        std::io::Read::read_exact(&mut channel, &mut ready)?;
        assert_eq!(ready, *b"R");
        let (mut seat, mut frames) = Control::for_session(&desktop)?.split();
        sleep(Duration::from_secs(4));
        if case == "clean" {
            desktop.park(&mut seat)?;
            desktop.reserve(1223)?;
            assert!(desktop.pressure_pending(Duration::from_secs(2))?);
            assert!(desktop.ask_end(&mut seat, End::Memory)?.is_none());
            assert!(desktop.wait()?.success());
            println!("all windows closed, clean pressure end");
            return Ok(());
        }
        if case == "hung" {
            let ask = pressure(&desktop, &mut seat)?;
            assert_eq!(ask.initial(), Decision::OpenDesktop);
            return force(desktop);
        }
        if case != "menu" {
            shot(&mut seat, &mut frames, "2-start.ppm", 600)?;
            // The virtual pointer begins at layer centre. Reach the editor's
            // title bar at exposed pixel (1090,84) and move it down and left.
            seat.input(Input::Motion { dx: 675, dy: -414 })?;
            sleep(Duration::from_millis(150));
            seat.input(Input::Key {
                code: 0x110,
                value: 1,
            })?;
            sleep(Duration::from_millis(120));
            for _ in 0..28 {
                seat.input(Input::Motion { dx: -12, dy: 3 })?;
                sleep(Duration::from_millis(32));
            }
            seat.input(Input::Key {
                code: 0x110,
                value: 0,
            })?;
            sleep(Duration::from_millis(300));
            shot(&mut seat, &mut frames, "3-drag.ppm", 540)?;
        }
        key(&mut seat, 107)?; // End
        key(&mut seat, 28)?;
        // Fixed sample text only. No host key reports enter this fixture.
        seat.input(Input::Key { code: 42, value: 1 })?;
        key(&mut seat, 25)?; // P
        seat.input(Input::Key { code: 42, value: 0 })?;
        for code in [
            30, 46, 37, 57, 17, 30, 20, 18, 19, 57, 30, 49, 32, 57, 30, 57, 36, 30, 46, 37, 18, 20,
            52,
        ] {
            key(&mut seat, code)?;
        }
        sleep(Duration::from_millis(450));
        shot(&mut seat, &mut frames, "4-type.ppm", 650)?;
        memory("running")?;
        if case == "menu" {
            seat.input(Input::Motion {
                dx: -1900,
                dy: 1100,
            })?;
            seat.input(Input::Motion { dx: 44, dy: -28 })?;
            key(&mut seat, 0x110)?;
            sleep(Duration::from_millis(800));
            shot(&mut seat, &mut frames, "menu.ppm", 450)?;
            seat.input(Input::Motion { dx: 45, dy: -78 })?;
            sleep(Duration::from_millis(250));
            key(&mut seat, 0x110)?;
            sleep(Duration::from_secs(1));
            shot(&mut seat, &mut frames, "native.ppm", 550)?;
            key(&mut seat, 1)?;
            sleep(Duration::from_secs(1));
            shot(&mut seat, &mut frames, "cancel.ppm", 400)?;
            println!("Cancel left session running");
            return force(desktop);
        }
        let before = pixels(&frames.retained()?)?;
        seat.input(Input::Key { code: 42, value: 1 })?;
        assert!(exit.remote_down(0x23)?);
        assert!(!desktop.visible());
        desktop.park(&mut seat)?;
        assert!(desktop.frozen()?);
        assert_eq!(desktop.card(), "Open");
        assert_eq!(
            seat.input(Input::Key { code: 45, value: 1 })
                .unwrap_err()
                .kind(),
            io::ErrorKind::WouldBlock
        );
        assert!(frames.poll(Duration::ZERO).is_err());
        sleep(Duration::from_secs(1));
        let start = Instant::now();
        desktop.resume()?;
        let after = pixels(&frames.retained()?)?;
        println!(
            "Open to full retained frame read {:.2} ms",
            start.elapsed().as_secs_f64() * 1000.
        );
        assert_eq!(before.iter().zip(&after).filter(|(a, b)| a != b).count(), 0);
        save(&after, "6-open.ppm")?;
        key(&mut seat, 57)?;
        key(&mut seat, 30)?; // lowercase proves the held Shift was released
        sleep(Duration::from_millis(450));
        shot(&mut seat, &mut frames, "7-live.ppm", 450)?;
        let ask = pressure(&desktop, &mut seat)?;
        desktop.choose(ask.initial())?;
        sleep(Duration::from_millis(400));
        shot(&mut seat, &mut frames, "8-question.ppm", 450)?;
        key(&mut seat, 1)?; // CorePad Cancel
        sleep(Duration::from_millis(400));
        shot(&mut seat, &mut frames, "9-reopen.ppm", 450)?;
        assert!(exit.remote_down(0x12)?);
        let _ = pressure(&desktop, &mut seat)?;
    }
    force(desktop)
}
fn force(mut desktop: Session) -> Result<()> {
    let start = Instant::now();
    desktop.choose(Decision::CloseAnyway)?;
    assert!(desktop.wait()?.success());
    println!(
        "Close Anyway to fully reaped {:.3}s",
        start.elapsed().as_secs_f64()
    );
    assert!(start.elapsed() < Duration::from_secs(5));
    drop(desktop);
    sleep(Duration::from_secs(1));
    memory("after")
}
