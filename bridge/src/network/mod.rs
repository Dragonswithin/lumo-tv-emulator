// SPDX-License-Identifier: GPL-2.0-or-later
//! Desktop Internet permission belongs to the outer guard. Never pass a
//! route, UID, signed-in profile or external socket to a browser process.
//! The caller must replace a scope when the trusted route snapshot changes.
//!
//! Each relay inherits the read end of a dedicated unnamed Unix stream.
//! The guard sends the client class and its home bit once, retaining the
//! sole writer with CLOEXEC. Never give the writer to a worker or the UI.
//! Dropping that writer wakes the accept loop, queue, DNS, connect and
//! data pumps. A killed guard also closes it in the kernel. The relay's
//! main thread then exits, including any outstanding name-service calls.
//! A changed home bit closes only that class of grants. Internet off,
//! route changes and session teardown close both classes.
pub mod address;
mod connect;
pub mod dns;
pub mod firewall;
mod pump;
mod queue;
mod relay;
mod request;
pub use relay::{Relay, Resolver};

use std::cell::RefCell;
use std::io::{self, ErrorKind, Read, Write};
use std::os::fd::{AsFd, AsRawFd, BorrowedFd};
use std::os::unix::net::UnixStream;
use std::sync::Arc;
use std::time::Duration;

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Client {
    Browser,
    Desktop,
}

impl Client {
    fn bit(self) -> u8 {
        match self {
            Self::Browser => 2,
            Self::Desktop => 4,
        }
    }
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
    writers: RefCell<Vec<(Client, UnixStream)>>,
}

#[derive(Clone)]
pub struct Grant {
    client: Client,
    home: bool,
    control: Arc<UnixStream>,
}

// After the initial two bytes the control stream is silent until EOF.
// Treat unexpected input, errors and hangup as revocation. Never consume
// this notification, since all in-flight workers share the reader.
fn quiet(stream: &UnixStream) -> bool {
    let mut p = libc::pollfd {
        fd: stream.as_raw_fd(),
        events: libc::POLLIN | libc::POLLRDHUP,
        revents: 0,
    };
    // SAFETY: poll borrows the live stream for this call only.
    unsafe { libc::poll(&mut p, 1, 0) == 0 }
}

impl Grant {
    /// Called once by the relay child on the endpoint supplied by its guard.
    pub fn receive(client: Client, mut control: UnixStream) -> io::Result<Self> {
        if !control.peer_addr()?.is_unnamed() || !control.local_addr()?.is_unnamed() {
            return Err(ErrorKind::PermissionDenied.into());
        }
        let mut message = [0u8; 2];
        control.set_read_timeout(Some(Duration::from_secs(1)))?;
        control.read_exact(&mut message)?;
        control.set_read_timeout(None)?;
        if message[0] != client.bit() || message[1] > 1 || !quiet(&control) {
            return Err(ErrorKind::PermissionDenied.into());
        }
        Ok(Self {
            client,
            home: message[1] == 1,
            control: Arc::new(control),
        })
    }

    pub fn cancellation(&self) -> BorrowedFd<'_> {
        self.control.as_fd()
    }

    pub fn valid(&self) -> bool {
        quiet(&self.control)
    }

    /// Wait in the relay's main loop. EOF always wins over a new client.
    pub fn wait(&self, fd: BorrowedFd<'_>) -> io::Result<bool> {
        let mut p = [
            libc::pollfd {
                fd: fd.as_raw_fd(),
                events: libc::POLLIN,
                revents: 0,
            },
            libc::pollfd {
                fd: self.control.as_raw_fd(),
                events: libc::POLLIN | libc::POLLRDHUP,
                revents: 0,
            },
        ];
        loop {
            // SAFETY: both descriptors stay borrowed for this entire call.
            if unsafe { libc::poll(p.as_mut_ptr(), 2, -1) } < 0 {
                let e = io::Error::last_os_error();
                if e.kind() == ErrorKind::Interrupted {
                    continue;
                }
                return Err(e);
            }
            if p[1].revents != 0 {
                return Ok(false);
            }
            if p[0].revents != libc::POLLIN {
                return Err(ErrorKind::BrokenPipe.into());
            }
            return Ok(true);
        }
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
        Grant::receive(client, self.channel(client)?)
    }

    pub fn channel(&self, client: Client) -> io::Result<UnixStream> {
        if self.flags & 1 == 0 {
            return Err(ErrorKind::PermissionDenied.into());
        }
        let mut writers = self.writers.borrow_mut();
        writers.retain(|(_, stream)| quiet(stream));
        if writers.len() >= 16 {
            return Err(ErrorKind::WouldBlock.into());
        }
        let (mut guard, relay) = UnixStream::pair()?;
        guard.write_all(&[client.bit(), u8::from(self.flags & client.bit() != 0)])?;
        writers.push((client, guard));
        Ok(relay)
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
            let changed = self.flags ^ flags;
            self.writers
                .get_mut()
                .retain(|(client, _)| changed & (1 | client.bit()) == 0);
            self.flags = flags;
        }
        Ok([b'S', self.flags])
    }

    /// Close live streams and discard DNS results on route or policy change.
    pub fn invalidate(&mut self) {
        self.writers.get_mut().clear();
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
        assert!(first.valid());
        assert!(!c.grant(Client::Browser).unwrap().home);
        let ssh = c.grant(Client::Desktop).unwrap();
        assert!(ssh.home);
        c.dialog(Dialog::Settings, &[b'S', 3]).unwrap();
        assert!(!first.valid());
        assert!(!ssh.valid());
        assert!(!c.grant(Client::Desktop).unwrap().home);
        let tab = c.grant(Client::Browser).unwrap();
        assert!(tab.home);
        let second = c.grant(Client::Desktop).unwrap();
        c.dialog(Dialog::Settings, &[b'S', 1]).unwrap();
        assert!(second.valid());
        assert!(!tab.valid());
        c.invalidate();
        assert!(!second.valid());
        c.dialog(Dialog::Settings, b"S\0").unwrap();
        assert!(c.grant(Client::Desktop).is_err());
    }
}
