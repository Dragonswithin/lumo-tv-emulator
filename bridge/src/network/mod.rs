// SPDX-License-Identifier: GPL-2.0-or-later
//! Desktop Internet permission belongs to the outer guard. Never pass a
//! route, UID, signed-in profile or external socket to a browser process.
//! The caller must replace a scope when the trusted route snapshot changes.
pub mod address;
pub mod firewall;
mod pump;
mod relay;
mod request;
pub use relay::{Relay, Resolver};

use std::io::{self, ErrorKind};
use std::sync::{
    Arc,
    atomic::{AtomicBool, Ordering},
};

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Client {
    Browser,
    Desktop,
}

#[derive(Clone, Copy)]
pub enum Dialog {
    FirstUse,
    Settings,
}

/// Per desktop session. Home consent is independent for the browser and
/// SSH. Turning Internet off clears both. Default and malformed input deny.
#[derive(Default)]
pub struct Consent {
    flags: u8,
    revoked: Arc<AtomicBool>,
}

#[derive(Clone)]
pub struct Grant {
    client: Client,
    home: bool,
    revoked: Arc<AtomicBool>,
}

impl Grant {
    pub fn valid(&self) -> bool {
        !self.revoked.load(Ordering::Acquire)
    }
    pub fn uid(&self) -> u32 {
        if self.home {
            firewall::HOME_UID
        } else {
            firewall::INTERNET_UID
        }
    }
}

impl Consent {
    pub fn grant(&self, client: Client) -> io::Result<Grant> {
        if self.flags & 1 == 0 {
            return Err(ErrorKind::PermissionDenied.into());
        }
        let bit = match client {
            Client::Browser => 2,
            Client::Desktop => 4,
        };
        Ok(Grant {
            client,
            home: self.flags & bit != 0,
            revoked: self.revoked.clone(),
        })
    }

    /// Use only with the guard's own modal settings window over its inherited
    /// socket pair. An application, website or relay cannot authorize itself.
    pub fn dialog(&mut self, mode: Dialog, packet: &[u8]) -> io::Result<[u8; 2]> {
        let flags = match (mode, packet) {
            (_, [b'Q', 0]) => self.flags,
            (Dialog::FirstUse, [b'A', 0]) => self.flags | 1,
            (Dialog::FirstUse, [b'N', 0]) => 0,
            (Dialog::Settings, [b'S', m @ (0 | 1 | 3 | 5 | 7)]) => *m,
            _ => return Err(ErrorKind::InvalidData.into()),
        };
        if flags != self.flags {
            self.invalidate();
            self.flags = flags;
        }
        Ok([b'S', self.flags])
    }

    /// Close live streams and discard DNS results on route or policy change.
    pub fn invalidate(&mut self) {
        self.revoked.store(true, Ordering::Release);
        self.revoked = Arc::default();
    }
}
impl Drop for Consent {
    fn drop(&mut self) {
        self.revoked.store(true, Ordering::Release);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn grants_are_private_to_one_generation() {
        let mut c = Consent::default();
        assert!(c.grant(Client::Browser).is_err());
        assert!(c.dialog(Dialog::FirstUse, &[b'S', 7]).is_err());
        assert!(c.dialog(Dialog::Settings, &[b'S', 6]).is_err());
        assert_eq!(c.dialog(Dialog::FirstUse, b"N\0").unwrap(), [b'S', 0]);
        assert_eq!(c.dialog(Dialog::FirstUse, b"A\0").unwrap(), [b'S', 1]);
        let first = c.grant(Client::Browser).unwrap();
        assert!(!first.home);
        c.dialog(Dialog::Settings, &[b'S', 5]).unwrap();
        assert!(!first.valid());
        assert!(!c.grant(Client::Browser).unwrap().home);
        let ssh = c.grant(Client::Desktop).unwrap();
        assert!(ssh.home);
        c.dialog(Dialog::Settings, &[b'S', 3]).unwrap();
        assert!(!ssh.valid());
        assert!(!c.grant(Client::Desktop).unwrap().home);
        let tab = c.grant(Client::Browser).unwrap();
        assert!(tab.home);
        c.invalidate();
        assert!(!tab.valid());
        c.dialog(Dialog::Settings, b"S\0").unwrap();
        assert!(c.grant(Client::Desktop).is_err());
    }
}
