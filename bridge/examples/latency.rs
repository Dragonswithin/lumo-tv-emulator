// SPDX-License-Identifier: GPL-2.0-or-later
//! Private ARM guest only. Run latency /data/desktop with bridge-guest and
//! latency-client staged under /usr/local/bin. Both endpoints use the same
//! guest monotonic clock. This measures delivery, not a paint or an echo.
use lumo_desktop::{
    HEIGHT, Input, WIDTH,
    channel::Control,
    session::{self, Session},
};
use std::io::{self, Read, Result};
use std::path::Path;
use std::sync::atomic::{AtomicU32, Ordering};
use std::thread::{self, sleep};
use std::time::{Duration, Instant};

const START: &str = r#"
    set -eu
    export WLR_BACKENDS=headless WLR_RENDERER=pixman WLR_HEADLESS_OUTPUTS=1
    export XDG_SESSION_TYPE=wayland XDG_CURRENT_DESKTOP=labwc WAYLAND_DISPLAY=wayland-0
    export XKB_DEFAULT_LAYOUT=de XDG_CONFIG_HOME=/run/user/config
    mkdir -p "$XDG_CONFIG_HOME/labwc"
    echo '<labwc_config><core><xwaylandPersistence>no</xwaylandPersistence></core></labwc_config>' > "$XDG_CONFIG_HOME/labwc/rc.xml"
    dbus-run-session -- labwc </dev/null >/dev/null &
    pid=$!
    i=0
    while [ ! -S "$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY" ]; do
        kill -0 "$pid"
        i=$((i+1))
        [ "$i" -lt 100 ]
        sleep 0.1
    done
    sleep .5
    /usr/local/bin/latency-client </dev/null >/run/user/times &
    client=$!
    /usr/local/bin/bridge-guest --channel || exit 7
    wait "$client"
    cat /run/user/times
"#;

fn monotonic_ns() -> Result<u64> {
    // SAFETY: all-zero is valid for both timespec fields and ARM ABI padding.
    let mut t: libc::timespec = unsafe { std::mem::zeroed() };
    // SAFETY: clock_gettime fills one writable timespec.
    if unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut t) } != 0 {
        return Err(io::Error::last_os_error());
    }
    Ok(t.tv_sec as u64 * 1_000_000_000 + t.tv_nsec as u64)
}

fn main() -> Result<()> {
    session::supervise()?;
    let root = std::env::args().nth(1).ok_or(io::ErrorKind::InvalidInput)?;
    let mut session = Session::spawn(Path::new(&root), 610, &["/bin/sh", "-c", START])?;
    let (mut sender, mut receiver) = Control::attach(session.channel())?.split();

    // Only wl_keyboard.enter paints this colour. Exclude all startup work.
    let end = Instant::now() + Duration::from_secs(10);
    let mut row = [0u32; WIDTH as usize];
    'focus: loop {
        if Instant::now() >= end {
            return Err(io::Error::other("no focused Wayland sample"));
        }
        if let Some(frame) = receiver.poll(Duration::from_millis(500))? {
            for y in (0..HEIGHT).step_by(64) {
                frame.row(0, y, &mut row)?;
                if row.contains(&0xff1f7858) {
                    break 'focus;
                }
            }
        }
    }

    let mut sent = [0u64; 100];
    let updates = AtomicU32::new(0);
    thread::scope(|scope| -> Result<()> {
        // Keep the receive side armed and blocked during the key deliveries.
        // Neither this client nor the driver requests periodic repaints.
        let frames = scope.spawn(|| -> Result<()> {
            loop {
                match receiver.poll(Duration::from_secs(30)) {
                    Ok(Some(_)) => updates.fetch_add(1, Ordering::Relaxed),
                    Ok(None) => return Err(io::ErrorKind::TimedOut.into()),
                    Err(e) if e.kind() == io::ErrorKind::UnexpectedEof => return Ok(()),
                    Err(e) => return Err(e),
                };
            }
        });
        sleep(Duration::from_secs(1));
        let before = sender.wakeups()?;
        let first = updates.load(Ordering::Relaxed);
        let start = Instant::now();
        sleep(Duration::from_secs(10));
        let raw = sender.wakeups()?.wrapping_sub(before);
        let elapsed = start.elapsed().as_secs_f64();
        let paints = updates.load(Ordering::Relaxed) - first;
        // The closing counter query itself wakes the bridge exactly once.
        let idle = raw.checked_sub(1).ok_or(io::ErrorKind::InvalidData)?;
        println!(
            "idle_s={elapsed:.3} poll_returns={raw} query=1 idle_wakes={idle} wakes_s={:.3} frames={paints}",
            f64::from(idle) / elapsed
        );
        for (i, t) in sent.iter_mut().enumerate() {
            // Vary the phase relative to any periodic timer. The client
            // checks both edges of each alternating F6/F7 pair in order.
            sleep(Duration::from_millis(31 + (i as u64 * 17) % 41));
            let code = 64 + (i % 2) as u16;
            *t = monotonic_ns()?;
            sender.input(Input::Key { code, value: 1 })?;
            sleep(Duration::from_millis(9));
            sender.input(Input::Key { code, value: 0 })?;
        }
        sleep(Duration::from_millis(500));
        sender.stop()?;
        frames
            .join()
            .map_err(|_| io::Error::other("frame worker"))?
    })?;

    // After the stop marker the launcher returns only the callback times.
    let mut bytes = [0u8; 800];
    session.channel().read_exact(&mut bytes)?;
    if !session.wait()?.success() {
        return Err(io::Error::other("latency client failed"));
    }
    let mut ms = [0.0; 100];
    for (i, raw) in bytes.as_chunks::<8>().0.iter().enumerate() {
        let ns = u64::from_ne_bytes(*raw)
            .checked_sub(sent[i])
            .ok_or(io::ErrorKind::InvalidData)?;
        ms[i] = ns as f64 / 1_000_000.0;
    }
    ms.sort_unstable_by(f64::total_cmp);
    println!(
        "key_write_to_client samples=100 median_ms={:.3} p95_ms={:.3} max_ms={:.3}",
        (ms[49] + ms[50]) / 2.0,
        ms[94],
        ms[99],
    );
    Ok(())
}
