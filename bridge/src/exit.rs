// SPDX-License-Identifier: GPL-2.0-or-later
use crate::session::Session;
use std::io::Result;
use std::sync::{
    Arc,
    atomic::{AtomicBool, Ordering},
};

/// Owned by Base's remote listener, outside the desktop. Never inherited by
/// applications. Capture this before handing the data channel to the worker.
/// Hide immediately, independently of any pending frame. The owner now
/// drops device grants and queues Session::park on the input worker.
pub struct RemoteExit(Arc<AtomicBool>);

impl RemoteExit {
    pub fn new(session: &Session) -> Result<Self> {
        Ok(Self(Arc::clone(&session.hidden)))
    }

    /// Only physical remote down events from Base's controller (keys.rs).
    /// A keyboard event, including evdev KEY_HOME, stays on the HID path.
    pub fn remote_down(&self, code: u8) -> Result<bool> {
        self.hide_if(matches!(code, 0x12 | 0x23 | 0xb5))
    }

    /// Only a remote keypress already authenticated by the owner (home/remote.rs).
    pub fn remote_press(&self, set: u8, code: u8) -> Result<bool> {
        self.hide_if(matches!((set, code), (4, 3) | (4, 15)))
    }

    fn hide_if(&self, stop: bool) -> Result<bool> {
        if stop {
            self.0.store(true, Ordering::Release);
        }
        Ok(stop)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn trusted_exit_bypasses_data_stream() -> Result<()> {
        for code in [0x12, 0x23, 0xb5, 3, 15] {
            let exit = RemoteExit(Arc::new(AtomicBool::new(false)));
            assert!(!exit.remote_down(0x13)?);
            assert!(!exit.remote_down(102)?);
            assert!(!exit.remote_press(3, 3)?);
            assert!(!exit.0.load(Ordering::Acquire));
            if code <= 15 {
                assert!(exit.remote_press(4, code)?);
            } else {
                assert!(exit.remote_down(code)?);
            }
            assert!(exit.0.load(Ordering::Acquire));
        }
        Ok(())
    }
}
