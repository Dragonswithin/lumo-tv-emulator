// SPDX-License-Identifier: GPL-2.0-or-later
//! Per-client FIFO. Only the head is notified when there is capacity.
//! New requests cannot skip earlier waiters, even under thread scheduling
//! delays. Dropping the last writer makes a waiting socket readable.
use super::{Grant, connect::wait, pump::BrowserStream};
use std::collections::VecDeque;
use std::io::{self, ErrorKind, Read, Write};
use std::os::fd::{AsFd, BorrowedFd};
use std::os::unix::net::UnixStream;
use std::sync::{Arc, Mutex};
use std::time::Instant;

struct State {
    running: usize,
    opening: usize,
    next: u64,
    pending: VecDeque<(u64, UnixStream)>,
    streams: Vec<(u64, Arc<BrowserStream>)>,
    retiring: Option<u64>,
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
                streams: Vec::new(),
                retiring: None,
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
            write.set_nonblocking(true)?;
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
        // Only the head schedules idle retirement. A promotion, departure
        // or newly connected socket can change who or when that is.
        if let Some((_, w)) = state.pending.front_mut() {
            let _ = w.write(&[1]);
        }
    }

    fn next_check(&self, id: u64, now: Instant, until: Instant) -> Instant {
        let mut s = self.state.lock().unwrap();
        if s.running < self.active
            || s.opening >= self.opening
            || s.retiring.is_some()
            || s.pending.front().map(|p| p.0) != Some(id)
            || s.streams.is_empty()
        {
            return until;
        }
        if now >= until {
            return until;
        }
        let mut next = BrowserStream::eligible(now).min(until);
        let mut candidates: Vec<_> = s
            .streams
            .iter()
            .filter_map(|(n, stream)| Some((stream.last()?, *n, stream)))
            .collect();
        candidates.sort_unstable_by_key(|&(last, n, _)| (last, n));
        for (last, n, stream) in candidates {
            let eligible = BrowserStream::eligible(last);
            if eligible > now {
                return next.min(eligible);
            }
            if stream.retire(last, now) {
                // Do not reserve the slot until both pumps have returned.
                s.retiring = Some(n);
                return until;
            }
            // Kernel output may still await acknowledgement. Recheck
            // while saturated only, never in an idle data pump.
            next = next.min(now + std::time::Duration::from_secs(1));
        }
        next
    }
}

impl Ticket {
    pub fn wait(&mut self, grant: &Grant, peer: BorrowedFd<'_>, until: Instant) -> io::Result<()> {
        if let Some(rx) = self.pending.as_mut() {
            loop {
                if !grant.valid() {
                    return Err(ErrorKind::PermissionDenied.into());
                }
                // A queued client may have given up before the waiting
                // thread was scheduled. Don't retire a stream for it.
                let mut end = libc::pollfd {
                    fd: std::os::fd::AsRawFd::as_raw_fd(&peer),
                    events: libc::POLLRDHUP,
                    revents: 0,
                };
                // SAFETY: the peer stays borrowed for this entire call.
                if unsafe { libc::poll(&mut end, 1, 0) } > 0 {
                    return Err(ErrorKind::BrokenPipe.into());
                }
                let end = self.queue.next_check(self.id, Instant::now(), until);
                match wait(rx.as_fd(), libc::POLLIN, grant, Some(peer), end) {
                    Err(e) if end < until && e.kind() == ErrorKind::TimedOut => continue,
                    Err(e) => return Err(e),
                    Ok(()) => (),
                }
                if rx.read(&mut [0; 64])? == 0 {
                    break;
                }
            }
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

    pub fn browser_connected(&mut self, stream: Arc<BrowserStream>) {
        self.queue
            .state
            .lock()
            .unwrap()
            .streams
            .push((self.id, stream));
        self.connected();
    }
}

impl Drop for Ticket {
    fn drop(&mut self) {
        let mut state = self.queue.state.lock().unwrap();
        if self.pending.is_some()
            && let Some(index) = state.pending.iter().position(|(n, _)| *n == self.id)
        {
            state.pending.remove(index);
            if index == 0 {
                self.queue.promote(&mut state);
            }
            return;
        }
        if state.retiring == Some(self.id) {
            state.retiring = None;
        }
        state.streams.retain(|(id, _)| *id != self.id);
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

    fn resident(q: &Arc<Queue>) -> (Ticket, Arc<BrowserStream>, UnixStream, UnixStream) {
        let (client, tab) = UnixStream::pair().unwrap();
        let (a, b) = UnixStream::pair().unwrap();
        let (server, out) = UnixStream::pair().unwrap();
        let path = Arc::new(BrowserStream::new([
            tab.into(),
            a.into(),
            b.into(),
            out.into(),
        ]));
        let mut ticket = q.enter().unwrap();
        ticket.browser_connected(path.clone());
        (ticket, path, client, server)
    }

    #[test]
    fn retire_only_the_oldest_quiet_path_when_the_head_needs_a_slot() {
        let q = Queue::new(3, 3, 3);
        let (_busy, busy, _tab, mut server) = resident(&q);
        server.write_all(b"unread response").unwrap();
        let (old, path, mut tab, _site) = resident(&q);
        let (_young, _, _other, _peer) = resident(&q);
        let ready = path.last().unwrap() + Duration::from_secs(10);
        let end = ready + Duration::from_secs(4);
        let mut first = q.enter().unwrap();
        let second = q.enter().unwrap();
        assert_eq!(q.next_check(second.id, ready, end), end);
        assert_eq!(
            q.next_check(first.id, ready - Duration::from_nanos(1), end),
            ready
        );
        assert!(q.state.lock().unwrap().retiring.is_none());
        assert_eq!(q.next_check(first.id, ready, end), end);
        assert_eq!(q.state.lock().unwrap().retiring, Some(old.id));
        assert_eq!(tab.read(&mut [0]).unwrap(), 0);
        assert!(busy.last().is_some());
        drop(old);
        let mut guard = Consent::default();
        guard.dialog(Dialog::FirstUse, b"A\0").unwrap();
        let grant = guard.grant(Client::Browser).unwrap();
        let (client, _sender) = UnixStream::pair().unwrap();
        first.wait(&grant, client.as_fd(), end).unwrap();
        assert_eq!(q.state.lock().unwrap().running, 3);
        assert!(q.state.lock().unwrap().retiring.is_none());
    }

    #[test]
    fn an_opening_limit_alone_does_not_retire_a_live_path() {
        let q = Queue::new(3, 1, 3);
        let (_resident, path, _tab, _site) = resident(&q);
        let _opening = q.enter().unwrap();
        let waiting = q.enter().unwrap();
        let now = path.last().unwrap() + Duration::from_secs(12);
        let end = now + Duration::from_secs(3);
        assert_eq!(q.next_check(waiting.id, now, end), end);
        assert!(path.last().is_some());
    }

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
