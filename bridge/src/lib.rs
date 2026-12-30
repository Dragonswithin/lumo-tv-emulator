// SPDX-License-Identifier: GPL-2.0-or-later
//! Lumo's per-session desktop bridge. Use inside the unprivileged desktop,
//! with exactly one headless output. The compositor draws the cursor.
//!
//! Give Base the read-only FD of the first frame. For each subsequent one,
//! transfer the rectangles and wait for Base to consume them before calling
//! poll again. Never expose the Wayland socket to Base. Closing the Bridge
//! drops the connection and all its virtual devices, even mid-capture.
//! After any transport error, discard the bridge and its pending frame.
pub mod browser;
pub mod channel;
mod exit;
pub use exit::RemoteExit;
mod frame;
mod hid;
mod input;
pub mod network;
mod offline;
pub mod pcm;
mod policy;
pub mod session;
pub mod windows;
mod wire;

pub use frame::{FRAME_BYTES, Frame, Rect};
use frame::{Layer, Source};
pub use hid::Input;
use input::Devices;
use std::env;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Result};
use std::os::fd::AsFd;
use std::os::unix::fs::{MetadataExt, OpenOptionsExt};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::{Duration, Instant};
use wire::{COPY, OUTPUT, SHM, Wire};

pub const WIDTH: u32 = 1920;
pub const HEIGHT: u32 = 1080;

fn invalid(s: &'static str) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, s)
}

fn private_file(dir: &Path, len: u64) -> Result<(File, File)> {
    static NEXT: AtomicU64 = AtomicU64::new(0);
    let name = dir.join(format!(
        ".screen-{}-{}",
        std::process::id(),
        NEXT.fetch_add(1, Ordering::Relaxed)
    ));
    let writer = OpenOptions::new()
        .read(true)
        .write(true)
        .create_new(true)
        .mode(0o600)
        .open(&name)?;
    let reader = OpenOptions::new()
        .read(true)
        .custom_flags(libc::O_NOFOLLOW)
        .open(&name);
    fs::remove_file(name)?;
    let reader = reader?;
    let meta = writer.metadata()?;
    let read_meta = reader.metadata()?;
    if meta.ino() != read_meta.ino() || meta.dev() != read_meta.dev() || meta.nlink() != 0 {
        return Err(invalid("unexpected buffer link"));
    }
    writer.set_len(len)?;
    Ok((writer, reader))
}

fn display() -> Result<PathBuf> {
    let dir = PathBuf::from(
        env::var_os("XDG_RUNTIME_DIR").ok_or_else(|| invalid("missing runtime directory"))?,
    );
    let meta = fs::symlink_metadata(&dir)?;
    // SAFETY: geteuid has no arguments and cannot fail.
    if !dir.is_absolute()
        || !meta.is_dir()
        || meta.mode() & 0o077 != 0
        || meta.uid() != unsafe { libc::geteuid() }
    {
        return Err(invalid("private runtime directory required"));
    }
    let display = env::var_os("WAYLAND_DISPLAY").unwrap_or_else(|| "wayland-0".into());
    if Path::new(&display).file_name() != Some(display.as_os_str()) {
        return Err(invalid("expected a local Wayland socket name"));
    }
    Ok(dir.join(display))
}

pub struct Bridge {
    wire: Wire,
    dir: PathBuf,
    devices: Devices,
    clock: Instant,
    layer: Layer,
    source: Option<Source>,
    pool: u32,
    frame: u32,
    buffer: u32,
    damage: Vec<Rect>,
    invert: bool,
    first: bool,
}

impl Bridge {
    /// Connect only to a socket in the desktop account's own runtime directory.
    pub fn connect() -> Result<Self> {
        let layout = env::var("XKB_DEFAULT_LAYOUT").unwrap_or_else(|_| "us".into());
        let variant = env::var("XKB_DEFAULT_VARIANT").unwrap_or_default();
        Self::with_layout(&layout, &variant)
    }

    /// Use the person's XKB layout and variant, e.g. ("de", "nodeadkeys").
    /// Provide only the validated preference, never a path or a keymap file.
    pub fn with_layout(layout: &str, variant: &str) -> Result<Self> {
        let path = display()?;
        let dir = path.parent().ok_or(io::ErrorKind::InvalidInput)?.to_owned();
        let mut wire = Wire::connect(&path)?;
        let devices = Devices::new(&mut wire, &dir, layout, variant)?;
        let layer = Layer::new(&dir)?;
        Ok(Self {
            wire,
            dir,
            devices,
            clock: Instant::now(),
            layer,
            source: None,
            pool: 0,
            frame: 0,
            buffer: 0,
            damage: vec![],
            invert: false,
            first: true,
        })
    }

    /// One logical seat. Cancel on a lost input stream. Never log key data.
    pub fn input(&mut self, event: Input) -> Result<()> {
        self.devices.input(
            &mut self.wire,
            self.clock.elapsed().as_millis() as u32,
            event,
        )
    }

    /// No background threads. A timeout leaves one request outstanding.
    /// Use short timeouts to interleave input or to notice cancellation.
    pub fn poll(&mut self, timeout: Duration) -> Result<Option<Frame<'_>>> {
        if self.frame == 0 {
            self.frame = self.wire.id()?;
            self.wire.send(COPY, 0, &[self.frame, 1, OUTPUT])?;
            self.invert = false;
            self.damage.clear();
        }
        let end = Instant::now() + timeout.min(Duration::from_secs(30));
        // Bound work even if a server floods the connection.
        for _ in 0..8192 {
            let Some(ev) = self.wire.event(end)? else {
                return Ok(None);
            };
            if ev.object != self.frame {
                continue;
            }
            match ev.op {
                0 => {
                    let (format, w, h, stride) = (ev.arg(0)?, ev.arg(1)?, ev.arg(2)?, ev.arg(3)?);
                    if let Some(source) = &self.source {
                        if (format, w, h, stride)
                            != (source.format, source.w, source.h, source.stride)
                        {
                            return Err(invalid("output changed; reconnect"));
                        }
                    } else {
                        let source = Source::new(&self.dir, format, w, h, stride)?;
                        self.pool = self.wire.id()?;
                        self.wire.request(
                            SHM,
                            0,
                            &[self.pool, h * stride],
                            Some(source.file.as_fd()),
                        )?;
                        self.source = Some(source);
                    }
                }
                1 => self.invert = ev.arg(0)? & 1 != 0,
                2 => {
                    if self.buffer == 0 {
                        return Err(invalid("early frame"));
                    }
                    let source = self.source.as_ref().ok_or_else(|| invalid("no SHM"))?;
                    self.wire.send(self.buffer, 0, &[])?;
                    self.wire.send(self.frame, 1, &[])?;
                    self.buffer = 0;
                    self.frame = 0;
                    self.layer
                        .paint(source, &self.damage, self.invert, self.first)?;
                    self.first = false;
                    return Ok(Some(self.layer.view(source)));
                }
                3 => return Err(invalid("compositor refused capture")),
                4 => {
                    if self.damage.len() >= 4096 {
                        return Err(invalid("excessive damage"));
                    }
                    self.damage.push(Rect {
                        x: ev.arg(0)?,
                        y: ev.arg(1)?,
                        width: ev.arg(2)?,
                        height: ev.arg(3)?,
                    });
                }
                5 => {} // CPU path. Ignore DMA-BUF offers.
                6 => {
                    if self.buffer != 0 {
                        return Err(invalid("duplicate buffer offer"));
                    }
                    let s = self
                        .source
                        .as_ref()
                        .ok_or_else(|| invalid("no SHM offered"))?;
                    self.buffer = self.wire.id()?;
                    self.wire.send(
                        self.pool,
                        0,
                        &[self.buffer, 0, s.w, s.h, s.stride, s.format],
                    )?;
                    self.wire
                        .send(self.frame, if self.first { 0 } else { 2 }, &[self.buffer])?;
                }
                _ => return Err(invalid("unknown screencopy event")),
            }
        }
        Err(invalid("excessive Wayland events"))
    }
}

#[cfg(test)]
mod tests;
