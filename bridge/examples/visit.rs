// SPDX-License-Identifier: GPL-2.0-or-later
//! Headless guest-only fixture. The Base renderer supplies a synthetic Hub row.
//! The three interior frames come through the ordinary read-only bridge.
use lumo_desktop::{
    HEIGHT, Input, RemoteExit, WIDTH,
    channel::Control,
    session::{self, Session},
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
/bin/bash /usr/local/bin/lumo-session 1280 us '' 24 </dev/null >/dev/null 2>&1 &
owner=$!
trap 'kill -TERM "$owner" 2>/dev/null || :' EXIT
for ((i=0;i<600;i++)); do
    [[ -f /run/user/lumo-ready && -S /run/user/wayland-0 ]] && break
    kill -0 "$owner"
    sleep .05
done
[[ -f /run/user/lumo-ready ]]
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

fn key(seat: &mut Control<'_>, code: u16) -> Result<()> {
    for value in [1, 0] {
        seat.input(Input::Key { code, value })?;
        sleep(Duration::from_millis(35));
    }
    Ok(())
}

fn shot(seat: &mut Control<'_>, path: &str, wait_ms: u64) -> Result<()> {
    let end = Instant::now() + Duration::from_millis(wait_ms);
    let mut data = vec![0; (WIDTH * HEIGHT * 3) as usize];
    let mut row = [0u32; WIDTH as usize];
    let mut updates = 0;
    while Instant::now() < end {
        let Some(update) = seat.poll(Duration::from_millis(120))? else {
            continue;
        };
        updates += 1;
        // Consume the newest complete shared picture before requesting another.
        for y in 0..HEIGHT {
            update.row(0, y, &mut row)?;
            let k = (y * WIDTH * 3) as usize;
            for (p, dst) in row.iter().zip(data[k..].as_chunks_mut::<3>().0.iter_mut()) {
                dst.copy_from_slice(&[(*p >> 16) as u8, (*p >> 8) as u8, *p as u8]);
            }
        }
    }
    if updates == 0 {
        return Err(io::Error::other("no new desktop picture"));
    }
    let mut out = fs::File::create_new(path)?;
    writeln!(out, "P6\n{WIDTH} {HEIGHT}\n255")?;
    out.write_all(&data)?;
    println!("captured {path}, {updates} updates");
    Ok(())
}

fn main() -> Result<()> {
    session::supervise()?;
    if !cfg!(target_arch = "arm") {
        return Err(io::ErrorKind::PermissionDenied.into());
    }
    fs::copy("/data/hub.ppm", "/data/1-hub.ppm")?;
    memory("before")?;
    let mut desktop = Session::spawn(Path::new("/data/desktop"), 460, &["/bin/bash", "-c", START])?;
    let exit = RemoteExit::new(&desktop)?;
    {
        let mut ready = [0u8; 1];
        let mut channel = desktop.channel();
        channel.set_read_timeout(Some(Duration::from_secs(40)))?;
        std::io::Read::read_exact(&mut channel, &mut ready)?;
        assert_eq!(ready, *b"R");
        let mut seat = Control::attach(channel)?;
        sleep(Duration::from_secs(4));
        shot(&mut seat, "/data/2-start.ppm", 600)?;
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
        shot(&mut seat, "/data/3-drag.ppm", 540)?;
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
        shot(&mut seat, "/data/4-type.ppm", 650)?;
    }
    memory("running")?;
    assert!(exit.remote_down(0x23)?);
    assert!(desktop.wait()?.success());
    drop(desktop);
    sleep(Duration::from_secs(1));
    memory("after")?;
    fs::copy("/data/hub.ppm", "/data/5-home.ppm")?;
    println!("remote Home returned control to the Hub fixture");
    Ok(())
}
