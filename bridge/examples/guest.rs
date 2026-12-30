// SPDX-License-Identifier: GPL-2.0-or-later
//! In the private guest only. Run after the generated documents are visible.
//! guest FILE.ppm [ticks]. Zero ticks captures without sending test gestures.
use lumo_desktop::{Bridge, FRAME_BYTES, HEIGHT, Input, WIDTH};
use std::fs::File;
use std::io::{self, BufWriter, Read, Write};
use std::os::fd::AsFd;
use std::os::unix::net::UnixStream;
use std::time::{Duration, Instant};

fn main() -> io::Result<()> {
    let mut args = std::env::args_os().skip(1);
    let path = args.next().expect("guest FILE.ppm [ticks]");
    if path == "--return" {
        if lumo_desktop::windows::return_to_hub()? {
            let status = std::process::Command::new("/usr/bin/labwc")
                .arg("--exit")
                .status()?;
            if !status.success() {
                return Err(io::Error::other("labwc exit failed"));
            }
        }
        return Ok(());
    }
    if path == "--channel" {
        let socket = UnixStream::from(io::stdin().as_fd().try_clone_to_owned()?);
        return lumo_desktop::channel::serve(&socket, Bridge::connect()?);
    }
    // Never take an option this helper does not know for a file name.
    if path.as_encoded_bytes().starts_with(b"--") {
        return Err(io::ErrorKind::Unsupported.into());
    }
    let ticks = args
        .next()
        .map_or(60, |s| s.to_str().unwrap().parse::<u32>().unwrap())
        .min(600);
    let mut bridge = Bridge::connect()?;
    let frame = bridge
        .poll(Duration::from_secs(8))?
        .ok_or(io::ErrorKind::TimedOut)?;
    let mut shared = File::from(frame.fd.try_clone_to_owned()?);
    assert_eq!(shared.metadata()?.len(), FRAME_BYTES as u64);
    println!(
        "desktop {}x{} -> {WIDTH}x{HEIGHT}",
        frame.source.0, frame.source.1
    );
    let start = Instant::now();
    let mut frames = 0;
    let mut bytes = 0u64;
    for i in 0..ticks {
        let end = Instant::now() + Duration::from_micros(16_667);
        if i == 0 {
            bridge.input(Input::Motion { dx: 350, dy: -110 })?;
            // Exercise an ordinary modifier without typing into the sample.
            bridge.input(Input::Key { code: 42, value: 1 })?;
            bridge.input(Input::Key { code: 42, value: 0 })?;
        }
        bridge.input(Input::Motion {
            dx: if i % 60 < 30 { 4 } else { -4 },
            dy: 0,
        })?;
        if i.is_multiple_of(3) {
            bridge.input(Input::Wheel { x: 0, y: -120 })?;
        }
        if let Some(f) = bridge.poll(end.saturating_duration_since(Instant::now()))? {
            frames += 1;
            for d in f.damage {
                bytes += 4 * u64::from(d.width) * u64::from(d.height);
            }
        }
        std::thread::sleep(end.saturating_duration_since(Instant::now()));
    }
    if ticks > 0 {
        bridge.input(Input::Cancel)?;
        println!(
            "ticks={ticks} updates={frames} damaged_bytes={bytes} seconds={:.3}",
            start.elapsed().as_secs_f64()
        );
    }
    // Consume the exported FD exactly as a separate process could. No next
    // poll while this receiver is reading.
    let mut out = BufWriter::new(File::create(path)?);
    writeln!(out, "P6\n{WIDTH} {HEIGHT}\n255")?;
    let mut row = [0u8; WIDTH as usize * 4];
    let mut visible = false;
    for _ in 0..HEIGHT {
        shared.read_exact(&mut row)?;
        for p in row.as_chunks::<4>().0 {
            assert_eq!(p[3], 255);
            visible |= p[..3] != [0, 0, 0];
            out.write_all(&[p[2], p[1], p[0]])?;
        }
    }
    out.flush()?;
    if !visible {
        return Err(io::Error::other("black desktop"));
    }
    Ok(())
}
