// SPDX-License-Identifier: GPL-2.0-or-later
//! Disposable ARM guest only: `desk /data/desktop STEPS OUT`.
//!
//! Stands in for the TV's owner program: starts the real desktop session,
//! sends keys and pointer moves through the bridge and reads the frames that
//! come back. Runs the commands of STEPS, one per line, prints one result line
//! each, writes 1280x720 screen shots to OUT and ends. Positions are 1280x720
//! desktop pixels. `settle` waits for two quiet seconds and reports guest wall
//! and busy CPU milliseconds (all four cores) from the last input to the last
//! frame change; changes under 4,500 pixels at 1920x1080 (text carets) do not
//! count. Keys follow the German layout, so that umlauts can be typed. No
//! program is started directly.
use lumo_desktop::{
    HEIGHT, Input, WIDTH,
    channel::{Control, Receiver, Sender},
    session::{self, Session},
};
use std::fs;
use std::io::{BufWriter, Error, ErrorKind, Result, Write};
use std::path::Path;
use std::thread::sleep;
use std::time::{Duration, Instant};

const START: &str = r#"
    set -eu
    export WAYLAND_DISPLAY=wayland-0 XDG_SESSION_TYPE=wayland
    export XKB_DEFAULT_LAYOUT=de XKB_DEFAULT_VARIANT=
    /bin/bash /usr/local/bin/lumo-session 1280 de '' 24 </dev/null >/dev/null 2>&1 &
    desktop=$!
    for ((i=0;i<600;i++)); do
        [[ -e /run/user/lumo-ready && -S /run/user/wayland-0 ]] && break
        kill -0 "$desktop"
        sleep .1
    done
    test -e /run/user/lumo-ready
    exec /usr/local/bin/bridge-guest --channel
"#;

/// EV_KEY numbers of the German layout; the flag asks for Shift.
fn code(c: char) -> Option<(u16, bool)> {
    const ROWS: [(&str, u16); 3] = [("qwertzuiopü", 16), ("asdfghjklöä", 30), ("yxcvbnm,.-", 44)];
    let shift = c.is_uppercase();
    let low = c.to_lowercase().next()?;
    for (row, first) in ROWS {
        if let Some(i) = row.chars().position(|x| x == low) {
            return Some((first + i as u16, shift));
        }
    }
    match low {
        '1'..='9' => Some((low as u16 - '1' as u16 + 2, false)),
        '0' => Some((11, false)),
        '=' => Some((11, true)),
        ';' => Some((51, true)),
        '&' => Some((7, true)),
        '<' => Some((86, false)),
        '>' => Some((86, true)),
        ' ' => Some((57, false)),
        '/' => Some((8, true)),
        '_' => Some((53, true)),
        _ => None,
    }
}

fn named(name: &str) -> Option<u16> {
    Some(match name {
        "enter" => 28,
        "esc" => 1,
        "tab" => 15,
        "back" => 14,
        "del" => 111,
        "up" => 103,
        "down" => 108,
        "left" => 105,
        "right" => 106,
        "home" => 102,
        "end" => 107,
        "f2" => 60,
        "f4" => 62,
        "ctrl" => 29,
        "shift" => 42,
        "alt" => 56,
        "super" => 125,
        _ => code(name.chars().next().filter(|_| name.len() == 1)?)?.0,
    })
}

struct Desk<'s> {
    keys: Sender,
    frames: Receiver<'s>,
    session: &'s Session,
    acted: Instant,
    changed: Instant,
    busy_acted: u64,
    busy_changed: u64,
}

/// Non-idle time of all cores since boot, in milliseconds (100 Hz ticks).
fn busy() -> u64 {
    let stat = fs::read_to_string("/proc/stat").unwrap_or_default();
    let ticks: Vec<u64> = stat
        .lines()
        .next()
        .unwrap_or_default()
        .split_whitespace()
        .filter_map(|v| v.parse().ok())
        .collect();
    let idle = ticks.get(3).unwrap_or(&0) + ticks.get(4).unwrap_or(&0);
    (ticks.iter().sum::<u64>() - idle) * 10
}

impl Desk<'_> {
    fn wait(&mut self, span: Duration) -> Result<()> {
        let end = Instant::now() + span;
        while let Some(left) = end.checked_duration_since(Instant::now()) {
            if let Some(update) = self.frames.poll(left.min(Duration::from_millis(100)))? {
                let area: u64 = update
                    .damage
                    .iter()
                    .map(|d| u64::from(d.width) * u64::from(d.height))
                    .sum();
                if area >= 4500 {
                    self.changed = Instant::now();
                    self.busy_changed = busy();
                }
            }
        }
        Ok(())
    }
    fn send(&mut self, event: Input) -> Result<()> {
        self.keys.input(event)?;
        self.wait(Duration::from_millis(30))
    }
    fn tap(&mut self, codes: &[u16]) -> Result<()> {
        for &code in codes {
            self.send(Input::Key { code, value: 1 })?;
        }
        self.acted = Instant::now();
        self.busy_acted = busy();
        for &code in codes.iter().rev() {
            self.send(Input::Key { code, value: 0 })?;
        }
        Ok(())
    }
    /// Relative moves only, as from a remote: home to a corner, then out.
    fn point(&mut self, x: i32, y: i32) -> Result<()> {
        self.send(Input::Motion {
            dx: -4000,
            dy: -4000,
        })?;
        self.send(Input::Motion {
            dx: x * 3 / 2,
            dy: y * 3 / 2,
        })?;
        self.wait(Duration::from_millis(150))
    }
    fn shot(&mut self, path: &Path) -> Result<()> {
        // A frame stays readable only until the next poll. Nudge the cursor
        // to get one, and read the whole image while holding it.
        self.send(Input::Motion { dx: 2, dy: 0 })?;
        self.keys.input(Input::Motion { dx: -2, dy: 0 })?;
        let update = self
            .frames
            .poll(Duration::from_secs(3))?
            .ok_or(ErrorKind::TimedOut)?;
        let mut out = BufWriter::new(fs::File::create(path)?);
        writeln!(out, "P6\n1280 720\n255")?;
        let mut row = [0u32; WIDTH as usize];
        // The bridge's 3:2 scale: every third row and column repeats.
        for y in 0..720 {
            update.row(0, y * HEIGHT / 720, &mut row)?;
            for x in 0..1280 {
                let p = row[x * 3 / 2];
                out.write_all(&[(p >> 16) as u8, (p >> 8) as u8, p as u8])?;
            }
        }
        out.flush()
    }
    /// The desktop group's charge and each desktop program's private pages.
    fn memory(&self) -> Result<String> {
        let mut programs = std::collections::BTreeMap::<String, u64>::new();
        for entry in fs::read_dir("/proc")? {
            let dir = entry?.path();
            let Ok(status) = fs::read_to_string(dir.join("status")) else {
                continue;
            };
            if !status.contains("\nUid:\t7349\t") {
                continue;
            }
            let (Ok(name), Ok(statm)) = (
                fs::read_to_string(dir.join("comm")),
                fs::read_to_string(dir.join("statm")),
            ) else {
                continue;
            };
            let mut n = statm.split(' ').skip(1).map(|v| v.parse::<u64>().unwrap_or(0));
            let (resident, shared) = (n.next().unwrap_or(0), n.next().unwrap_or(0));
            *programs.entry(name.trim().into()).or_default() += resident.saturating_sub(shared) * 4;
        }
        let list: Vec<_> = programs.iter().map(|(n, k)| format!("{n}={k}")).collect();
        Ok(format!(
            "group_kib={} private_kib: {}",
            self.session.charged_bytes()? / 1024,
            list.join(" ")
        ))
    }
    fn run(&mut self, line: &str, out: &Path) -> Result<String> {
        let (word, rest) = line.split_once(' ').unwrap_or((line, ""));
        let numbers: Vec<i32> = rest.split(' ').filter_map(|v| v.parse().ok()).collect();
        let bad = || Error::from(ErrorKind::InvalidInput);
        match (word, numbers.as_slice()) {
            ("click" | "double" | "context", &[x, y]) => {
                self.point(x, y)?;
                let button = if word == "context" { 273 } else { 272 };
                self.tap(&[button])?;
                if word == "double" {
                    self.tap(&[button])?;
                }
            }
            ("key", _) => {
                let codes: Option<Vec<u16>> = rest.split('+').map(named).collect();
                self.tap(&codes.ok_or_else(bad)?)?;
            }
            ("type", _) => {
                for c in rest.chars() {
                    let (key, shift) = code(c).ok_or_else(bad)?;
                    let codes = if shift { vec![42, key] } else { vec![key] };
                    self.tap(&codes)?;
                }
            }
            ("sleep", &[s]) => self.wait(Duration::from_secs(s as u64))?,
            ("settle", _) => {
                let end = Instant::now() + Duration::from_secs(60);
                while Instant::now() < end
                    && self.changed.max(self.acted).elapsed() < Duration::from_secs(2)
                {
                    self.wait(Duration::from_millis(100))?;
                }
                return Ok(format!(
                    "ms={} cpu_ms={}",
                    self.changed.saturating_duration_since(self.acted).as_millis(),
                    self.busy_changed.saturating_sub(self.busy_acted)
                ));
            }
            ("shot", _) => self.shot(&out.join(format!("{rest}.ppm")))?,
            ("mem", _) => return self.memory(),
            ("pause", &[s]) => {
                self.session.freeze()?;
                sleep(Duration::from_secs(s as u64));
                let frozen = self.session.frozen()?;
                self.session.resume()?;
                self.wait(Duration::from_secs(1))?;
                return Ok(format!("frozen={frozen} visible={}", self.session.visible()));
            }
            _ => return Err(bad()),
        }
        Ok(String::new())
    }
}

fn main() -> Result<()> {
    session::supervise()?;
    let args: Vec<_> = std::env::args().skip(1).collect();
    let [root, steps, out] = args.as_slice() else {
        return Err(ErrorKind::InvalidInput.into());
    };
    let started = Instant::now();
    let mut session = Session::spawn(Path::new(root), 610, &["/bin/bash", "-c", START])?;
    let mut control = Control::attach(session.channel())?;
    let end = Instant::now() + Duration::from_secs(60);
    while control.poll(Duration::from_millis(100))?.is_none() {
        if Instant::now() >= end {
            return Err(ErrorKind::TimedOut.into());
        }
    }
    println!("first_frame ms={}", started.elapsed().as_millis());
    {
        let (keys, frames) = control.split();
        let mut desk = Desk {
            keys,
            frames,
            session: &session,
            acted: started,
            changed: Instant::now(),
            busy_acted: busy(),
            busy_changed: busy(),
        };
        for line in fs::read_to_string(steps)?.lines() {
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            match desk.run(line, Path::new(out)) {
                Ok(result) => println!("ok {line} {result}"),
                Err(error) => println!("failed {line}: {error}"),
            }
            // A closed desktop (Return to Hub) stops the frames.
            if desk.wait(Duration::from_millis(200)).is_err() {
                println!("frames stopped");
                break;
            }
        }
    }
    sleep(Duration::from_secs(1));
    match session.try_wait()? {
        Some(status) => println!("session ended by itself: {status}"),
        None => println!("session still running, stopped: {}", session.stop()?),
    }
    Ok(())
}
