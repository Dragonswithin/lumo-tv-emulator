// SPDX-License-Identifier: GPL-2.0-or-later
use crate::session::Session;
use std::io::Result;
use std::net::Shutdown;
use std::os::unix::net::UnixStream;

/// Owned by Base's remote listener, outside the desktop. Never inherited by
/// applications. Capture this before handing the data channel to the worker.
/// Home or Exit requests teardown without waiting on a blocked frame, client
/// or input grab. Reap the session in its owner with Session::wait().
pub struct RemoteExit(UnixStream);

impl RemoteExit {
    pub fn new(session: &Session) -> Result<Self> {
        Ok(Self(session.stop_handle()?))
    }

    /// Only physical remote down events from Base's controller (keys.rs).
    /// A keyboard event, including evdev KEY_HOME, stays on the HID path.
    pub fn remote_down(&self, code: u8) -> Result<bool> {
        self.stop_if(matches!(code, 0x12 | 0x23 | 0xb5))
    }

    /// Only a remote keypress already authenticated by the owner (home/remote.rs).
    pub fn remote_press(&self, set: u8, code: u8) -> Result<bool> {
        self.stop_if(matches!((set, code), (4, 3) | (4, 15)))
    }

    fn stop_if(&self, stop: bool) -> Result<bool> {
        if stop {
            self.0.shutdown(Shutdown::Write)?;
        }
        Ok(stop)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{ErrorKind, Read};

    #[test]
    fn trusted_exit_bypasses_data_stream() -> Result<()> {
        for code in [0x12, 0x23, 0xb5, 3, 15] {
            let (owner, mut monitor) = UnixStream::pair()?;
            let exit = RemoteExit(owner.try_clone()?);
            monitor.set_nonblocking(true)?;
            assert!(!exit.remote_down(0x13)?);
            assert!(!exit.remote_down(102)?);
            assert!(!exit.remote_press(3, 3)?);
            assert_eq!(
                monitor.read(&mut [0]).unwrap_err().kind(),
                ErrorKind::WouldBlock
            );
            if code <= 15 {
                assert!(exit.remote_press(4, code)?);
            } else {
                assert!(exit.remote_down(code)?);
            }
            assert_eq!(monitor.read(&mut [0])?, 0);
        }
        Ok(())
    }
}
