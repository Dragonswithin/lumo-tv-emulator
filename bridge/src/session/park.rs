// SPDX-License-Identifier: GPL-2.0-or-later
use super::*;
use crate::channel::Sender;
use std::sync::atomic::Ordering;
use std::time::{Duration, Instant};

pub const PRESSURE_MIB: u32 = 250;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum End {
    Memory,
    Web,
    Update,
    Eco,
}
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum Decision {
    OpenDesktop,
    CloseAnyway,
}
#[derive(Clone, Copy, Debug)]
pub struct Prompt {
    reason: End,
    since: Instant,
}

impl Prompt {
    pub const MESSAGE: &'static str = "Desktop has unsaved changes.";
    pub const BUTTONS: [&'static str; 2] = ["Open Desktop", "Close Anyway"];
    pub fn initial(&self) -> Decision {
        Decision::OpenDesktop
    }
    /// Only a deliberate Eco power-off has a destructive timeout.
    pub fn timeout(&self, now: Instant) -> Option<Decision> {
        (self.reason == End::Eco
            && now.saturating_duration_since(self.since) >= Duration::from_secs(30))
        .then_some(Decision::CloseAnyway)
    }
    pub fn help(&self) -> &'static str {
        match self.reason {
            End::Memory => "Lumo Player needs the memory.",
            End::Web => "A web app needs the memory.",
            End::Update => "An update is waiting.",
            End::Eco => "The TV is about to turn off.",
        }
    }
    pub fn reason(&self) -> End {
        self.reason
    }
}

pub(super) fn pressure(reserve: u32) -> bool {
    let needed = (u64::from(PRESSURE_MIB) + u64::from(reserve)) * MIB;
    memory::available().is_none_or(|available| available < needed)
}

impl Session {
    fn state(&self) -> String {
        format!("/proc/self/fd/{}/freezer.state", self.freezer.as_raw_fd())
    }
    pub fn frozen(&self) -> Result<bool> {
        Ok(fs::read_to_string(self.state())?.trim() == "FROZEN")
    }
    pub fn visible(&self) -> bool {
        !self.hidden.load(Ordering::Acquire)
    }
    /// Start of the current uninterrupted interval on screen. The freezer
    /// suspends tasks but does not stop the monotonic clock. Thawing for
    /// a close request alone must never start a visible deadline.
    pub fn visible_since(&self) -> Option<Instant> {
        let shown = self.shown.lock().unwrap_or_else(|e| e.into_inner());
        self.visible().then_some(*shown)
    }
    fn reveal(&self) {
        let mut shown = self.shown.lock().unwrap_or_else(|e| e.into_inner());
        *shown = Instant::now();
        self.hidden.store(false, Ordering::Release);
    }
    pub fn card(&self) -> &'static str {
        if self.visible() { "Ready" } else { "Open" }
    }
    pub fn freeze(&self) -> Result<()> {
        self.hidden.store(true, Ordering::Release);
        let result = self.freeze_group();
        if result.is_err() && self.thaw().is_ok() {
            self.reveal();
        }
        result
    }
    fn freeze_group(&self) -> Result<()> {
        let until = Instant::now() + Duration::from_secs(1);
        fs::write(self.state(), "FROZEN")?;
        while !self.frozen()? {
            if Instant::now() >= until {
                self.thaw()?;
                return Err(ErrorKind::TimedOut.into());
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        Ok(())
    }
    /// Thaw alone grants no input or display. A hidden close runs this way.
    pub fn thaw(&self) -> Result<()> {
        fs::write(self.state(), "THAWED")
    }
    pub fn resume(&self) -> Result<()> {
        self.thaw()?;
        self.reserve(0)?;
        self.reveal();
        Ok(())
    }
    /// Base detaches its layer, PCM and physical grabs on the remote event.
    /// Call on the seat worker, never the remote dispatch thread.
    pub fn park(&self, keys: &mut Sender) -> Result<()> {
        self.hidden.store(true, Ordering::Release);
        if self.frozen()? {
            return Ok(());
        }
        let release = keys.release();
        self.freeze()?;
        self.reserve(0)?;
        release
    }
    /// Tell the guard how much the next app expects to allocate, in MiB.
    /// It also estimates available memory twice per second without any request.
    pub fn reserve(&self, mb: u32) -> Result<()> {
        let ticket = self.ticket.fetch_add(1, Ordering::AcqRel).wrapping_add(1);
        let mut command = [0; 8];
        command[..4].copy_from_slice(&ticket.to_ne_bytes());
        command[4..].copy_from_slice(&mb.to_ne_bytes());
        (&self.stop).write_all(&command)
    }
    /// Register this with the Hub event loop. Readability means service
    /// memory pressure (or an exited supervisor), even in Quick Start.
    pub fn notification(&self) -> impl AsFd + '_ {
        self.stop.as_fd()
    }
    pub fn pressure_pending(&self, timeout: Duration) -> Result<bool> {
        let mut fd = libc::pollfd {
            fd: self.stop.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        // SAFETY: one live pollfd.
        let n = unsafe { libc::poll(&mut fd, 1, timeout.as_millis().min(i32::MAX as u128) as i32) };
        check(n)?;
        if n == 0 {
            return Ok(false);
        }
        let mut byte = [0; 4];
        (&self.stop).read_exact(&mut byte)?;
        Ok(u32::from_ne_bytes(byte) == self.ticket.load(Ordering::Acquire) && self.frozen()?)
    }
    /// Only a positive empty-window reply permits automatic teardown.
    /// An unresponsive client or any missing reply must preserve the session.
    pub fn ask_end(&self, keys: &mut Sender, reason: End) -> Result<Option<Prompt>> {
        if self.visible() {
            self.park(keys)?;
        }
        self.thaw()?;
        if keys.close_windows().unwrap_or(false) {
            self.request_stop()?;
            return Ok(None);
        }
        self.freeze()?;
        Ok(Some(Prompt {
            reason,
            since: Instant::now(),
        }))
    }
    pub fn choose(&self, decision: Decision) -> Result<()> {
        match decision {
            Decision::OpenDesktop => self.resume(),
            Decision::CloseAnyway => self.request_stop(),
        }
    }
    pub fn request_stop(&self) -> Result<()> {
        self.hidden.store(true, Ordering::Release);
        self.thaw()?;
        self.stop.shutdown(Shutdown::Write)
    }
}
#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn no_unattended_discard_except_eco() {
        for reason in [End::Memory, End::Web, End::Eco, End::Update] {
            let since = Instant::now();
            let p = Prompt { reason, since };
            assert_eq!(p.initial(), Decision::OpenDesktop);
            assert_eq!(p.timeout(since + Duration::from_millis(29999)), None);
            assert_eq!(
                p.timeout(since + Duration::from_secs(30)),
                (reason == End::Eco).then_some(Decision::CloseAnyway)
            );
        }
    }
}
