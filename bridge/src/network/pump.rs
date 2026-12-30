// SPDX-License-Identifier: GPL-2.0-or-later
//! One bidirectional stream. Each direction waits for its pending write
//! before reading again, so a slow peer cannot grow the relay's queue.
use std::io::{self, Error, ErrorKind};
use std::ops::Range;
use std::os::fd::{AsFd, AsRawFd, BorrowedFd};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

const LIMIT: usize = 16 * 1024;
const CHECK_INTERVAL: Duration = Duration::from_millis(50);

struct Direction<'a> {
    source: BorrowedFd<'a>,
    target: BorrowedFd<'a>,
    buffer: Box<[u8]>,
    pending: Range<usize>,
    done: bool,
}

impl<'a> Direction<'a> {
    fn new(source: BorrowedFd<'a>, target: BorrowedFd<'a>) -> Self {
        Self {
            source,
            target,
            buffer: vec![0; LIMIT].into_boxed_slice(),
            pending: 0..0,
            done: false,
        }
    }

    fn watch(&self) -> libc::pollfd {
        // Poll one operation per direction. An unwatched fd must be
        // negative so that a persistent hangup cannot wake an idle loop.
        let (fd, events) = if self.done {
            (-1, 0)
        } else if self.pending.is_empty() {
            (self.source.as_raw_fd(), libc::POLLIN)
        } else {
            (self.target.as_raw_fd(), libc::POLLOUT)
        };
        libc::pollfd {
            fd,
            events,
            revents: 0,
        }
    }

    fn advance(&mut self, ready: libc::pollfd) -> io::Result<bool> {
        if ready.revents & libc::POLLNVAL != 0 {
            return Err(Error::from_raw_os_error(libc::EBADF));
        }
        // HUP can accompany the last readable bytes. Always try the
        // watched operation before deciding that the stream has ended.
        let reading = self.pending.is_empty();
        let n = if reading {
            // SAFETY: watch selected the borrowed source and the entire
            // initialized buffer is available for this nonblocking read.
            unsafe {
                libc::recv(
                    ready.fd,
                    self.buffer.as_mut_ptr().cast(),
                    self.buffer.len(),
                    libc::MSG_DONTWAIT,
                )
            }
        } else {
            let bytes = &self.buffer[self.pending.clone()];
            // SAFETY: the borrowed target and pending bytes stay live.
            unsafe {
                libc::send(
                    ready.fd,
                    bytes.as_ptr().cast(),
                    bytes.len(),
                    libc::MSG_DONTWAIT | libc::MSG_NOSIGNAL,
                )
            }
        };
        if n < 0 {
            let e = Error::last_os_error();
            return match e.kind() {
                ErrorKind::Interrupted => Ok(false),
                ErrorKind::WouldBlock if ready.revents & (libc::POLLHUP | libc::POLLERR) == 0 => {
                    Ok(false)
                }
                _ => Err(e),
            };
        }
        if !reading {
            if n == 0 {
                return Err(ErrorKind::WriteZero.into());
            }
            self.pending.start += n as usize;
        } else if n > 0 {
            self.pending = 0..n as usize;
        } else {
            // No buffered data remains. Pass EOF downstream and leave
            // the return path open for the peer's response.
            // SAFETY: the target is a borrowed, dedicated stream.
            if unsafe { libc::shutdown(self.target.as_raw_fd(), libc::SHUT_WR) } < 0 {
                let e = Error::last_os_error();
                if e.kind() != ErrorKind::NotConnected {
                    return Err(e);
                }
            }
            self.done = true;
        }
        Ok(true)
    }
}

/// Take both connected sockets. Drop them and any queued bytes on
/// revocation, idle timeout or an I/O error. No background worker survives.
pub(super) fn pump(
    left: impl AsFd,
    right: impl AsFd,
    cancelled: &AtomicBool,
    idle: Duration,
) -> io::Result<()> {
    let mut flows = [
        Direction::new(left.as_fd(), right.as_fd()),
        Direction::new(right.as_fd(), left.as_fd()),
    ];
    let check = |last: Instant| {
        if cancelled.load(Ordering::Acquire) {
            return Err(Error::from(ErrorKind::PermissionDenied));
        }
        idle.checked_sub(last.elapsed())
            .filter(|remaining| !remaining.is_zero())
            .ok_or_else(|| Error::from(ErrorKind::TimedOut))
    };
    let mut last = Instant::now();
    while !flows.iter().all(|flow| flow.done) {
        let mut fds = flows.each_ref().map(Direction::watch);
        let wait = check(last)?.min(CHECK_INTERVAL);
        let ms = wait.as_nanos().div_ceil(1_000_000) as i32;
        // SAFETY: both entries are initialized and borrowed for this poll.
        if unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as _, ms) } < 0 {
            let e = Error::last_os_error();
            if e.kind() == ErrorKind::Interrupted {
                continue;
            }
            return Err(e);
        }
        for (flow, fd) in flows.iter_mut().zip(fds) {
            if fd.revents != 0 {
                check(last)?;
                if flow.advance(fd)? {
                    last = Instant::now();
                }
            }
        }
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Read, Write};
    use std::net::Shutdown;
    use std::os::unix::net::UnixStream;
    use std::sync::Arc;
    use std::thread;

    const LIMIT_TIME: Duration = Duration::from_secs(2);

    fn pair() -> io::Result<(UnixStream, UnixStream)> {
        let (user, worker) = UnixStream::pair()?;
        user.set_read_timeout(Some(LIMIT_TIME))?;
        user.set_write_timeout(Some(LIMIT_TIME))?;
        Ok((user, worker))
    }

    #[test]
    fn drain_then_half_close_and_accept_reply() -> io::Result<()> {
        let (mut a, left) = pair()?;
        let (mut b, right) = pair()?;
        let worker = thread::spawn(move || pump(left, right, &AtomicBool::new(false), LIMIT_TIME));
        let bytes: Vec<_> = (0..LIMIT + 13).map(|i| i as u8).collect();
        a.write_all(&bytes)?;
        a.shutdown(Shutdown::Write)?;
        let mut received = vec![0; bytes.len()];
        b.read_exact(&mut received)?;
        assert_eq!(bytes, received);
        assert_eq!(b.read(&mut [0])?, 0);
        b.write_all(b"yes")?;
        b.shutdown(Shutdown::Write)?;
        let mut reply = [0; 3];
        a.read_exact(&mut reply)?;
        assert_eq!(&reply, b"yes");
        assert_eq!(a.read(&mut [0])?, 0);
        worker.join().unwrap()
    }

    #[test]
    fn idle_expires_and_closes_both_sockets() -> io::Result<()> {
        let (mut a, left) = pair()?;
        let (mut b, right) = pair()?;
        let idle = Duration::from_millis(25);
        let start = Instant::now();
        let error = pump(left, right, &AtomicBool::new(false), idle).unwrap_err();
        assert_eq!(error.kind(), ErrorKind::TimedOut);
        assert!(start.elapsed() >= idle);
        assert_eq!(a.read(&mut [0])?, 0);
        assert_eq!(b.read(&mut [0])?, 0);
        Ok(())
    }

    fn fill(mut output: &UnixStream) -> io::Result<()> {
        let size: libc::c_int = 2048;
        // SAFETY: one integer option on this test pair's write endpoint.
        let rc = unsafe {
            libc::setsockopt(
                output.as_raw_fd(),
                libc::SOL_SOCKET,
                libc::SO_SNDBUF,
                std::ptr::addr_of!(size).cast(),
                std::mem::size_of_val(&size) as _,
            )
        };
        if rc < 0 {
            return Err(Error::last_os_error());
        }
        output.set_nonblocking(true)?;
        for _ in 0..16 {
            match output.write(&[0; 1024]) {
                Err(e) if e.kind() == ErrorKind::WouldBlock => {
                    return output.set_nonblocking(false);
                }
                Err(e) => return Err(e),
                Ok(_) => (),
            }
        }
        Err(Error::other("test send queue did not fill"))
    }

    #[test]
    fn blocked_output_allows_reverse_traffic_and_revocation() -> io::Result<()> {
        let (mut a, left) = pair()?;
        let (mut b, right) = pair()?;
        fill(&right)?;
        a.write_all(b"pending")?;
        let cancelled = Arc::new(AtomicBool::new(false));
        let flag = cancelled.clone();
        let worker = thread::spawn(move || pump(left, right, &flag, LIMIT_TIME));
        b.write_all(b"ping")?;
        let mut reply = [0; 4];
        a.read_exact(&mut reply)?;
        assert_eq!(&reply, b"ping");
        cancelled.store(true, Ordering::Release);
        let error = worker.join().unwrap().unwrap_err();
        assert_eq!(error.kind(), ErrorKind::PermissionDenied);
        let mut prefix = Vec::new();
        b.take((LIMIT + 1) as u64).read_to_end(&mut prefix)?;
        assert!(!prefix.is_empty() && prefix.iter().all(|&byte| byte == 0));
        Ok(())
    }
}
