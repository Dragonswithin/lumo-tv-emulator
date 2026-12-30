// SPDX-License-Identifier: GPL-2.0-or-later
//! Per-client FIFO. Only the head is notified when there is capacity.
//! New requests cannot skip earlier waiters, even under thread scheduling
//! delays. Dropping the last writer makes a waiting socket readable.
use super::{Grant, connect::wait};
use std::collections::VecDeque;
use std::io::{self, ErrorKind};
use std::os::fd::{AsFd, BorrowedFd};
use std::os::unix::net::UnixStream;
use std::sync::{Arc, Mutex};
use std::time::Instant;

struct State {
    running: usize,
    opening: usize,
    next: u64,
    pending: VecDeque<(u64, UnixStream)>,
}

pub(super) struct Queue {
    active: usize,
    opening: usize,
    capacity: usize,
    state: Mutex<State>,
}

pub(super) struct Ticket {
    queue: Arc<Queue>,
    id: u64,
    pending: Option<UnixStream>,
    opening: bool,
}

impl Queue {
    pub fn new(active: usize, opening: usize, capacity: usize) -> Arc<Self> {
        Arc::new(Self {
            active,
            opening,
            capacity,
            state: Mutex::new(State {
                running: 0,
                opening: 0,
                next: 0,
                pending: VecDeque::new(),
            }),
        })
    }

    fn free(&self, state: &State) -> bool {
        state.running < self.active && state.opening < self.opening
    }

    pub fn enter(self: &Arc<Self>) -> io::Result<Ticket> {
        let mut state = self.state.lock().unwrap();
        let id = state.next;
        state.next = state.next.wrapping_add(1);
        let pending = if state.pending.is_empty() && self.free(&state) {
            state.running += 1;
            state.opening += 1;
            None
        } else {
            if state.pending.len() >= self.capacity {
                return Err(ErrorKind::WouldBlock.into());
            }
            let (read, write) = UnixStream::pair()?;
            state.pending.push_back((id, write));
            Some(read)
        };
        Ok(Ticket {
            queue: self.clone(),
            id,
            pending,
            opening: true,
        })
    }

    fn promote(&self, state: &mut State) {
        while self.free(state) && !state.pending.is_empty() {
            state.running += 1;
            state.opening += 1;
            // Dropping just this writer grants the next ticket. If the
            // peer already cancelled, Ticket::drop returns the grant.
            state.pending.pop_front();
        }
    }
}

impl Ticket {
    pub fn wait(&mut self, grant: &Grant, peer: BorrowedFd<'_>, until: Instant) -> io::Result<()> {
        if let Some(rx) = self.pending.as_ref() {
            wait(rx.as_fd(), libc::POLLIN, grant, Some(peer), until)?;
            self.pending = None;
        }
        if !grant.valid() {
            return Err(ErrorKind::PermissionDenied.into());
        }
        if Instant::now() >= until {
            return Err(ErrorKind::TimedOut.into());
        }
        Ok(())
    }

    pub fn connected(&mut self) {
        assert!(self.opening && self.pending.is_none());
        let mut state = self.queue.state.lock().unwrap();
        self.opening = false;
        state.opening -= 1;
        self.queue.promote(&mut state);
    }
}

impl Drop for Ticket {
    fn drop(&mut self) {
        let mut state = self.queue.state.lock().unwrap();
        if self.pending.is_some()
            && let Some(index) = state.pending.iter().position(|(n, _)| *n == self.id)
        {
            state.pending.remove(index);
            return;
        }
        state.running -= 1;
        state.opening -= usize::from(self.opening);
        self.queue.promote(&mut state);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::network::{Client, Consent, Dialog};
    use std::time::Duration;
    #[test]
    fn fifo_cancellation_full_and_timeout() {
        let mut guard = Consent::default();
        guard.dialog(Dialog::FirstUse, b"A\0").unwrap();
        let grant = guard.grant(Client::Browser).unwrap();
        let q = Queue::new(2, 1, 2);
        let (s, _peer) = UnixStream::pair().unwrap();
        let until = Instant::now() + Duration::from_secs(1);
        let mut a = q.enter().unwrap();
        let mut b = q.enter().unwrap();
        let mut c = q.enter().unwrap();
        assert!(matches!(q.enter(),Err(e) if e.kind()==ErrorKind::WouldBlock));
        a.connected();
        assert!(b.wait(&grant, s.as_fd(), until).is_ok());
        assert_eq!(
            c.wait(&grant, s.as_fd(), Instant::now())
                .unwrap_err()
                .kind(),
            ErrorKind::TimedOut
        );
        drop(c);
        let mut d = q.enter().unwrap();
        drop(a);
        b.connected();
        d.wait(&grant, s.as_fd(), until).unwrap();
        let mut e = q.enter().unwrap();
        guard.invalidate();
        assert_eq!(
            e.wait(&grant, s.as_fd(), until).unwrap_err().kind(),
            ErrorKind::PermissionDenied
        );
        drop((b, d, e));
        assert_eq!(q.state.lock().unwrap().running, 0);
    }
}
