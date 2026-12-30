// SPDX-License-Identifier: GPL-2.0-or-later
//! One bidirectional stream. Each direction waits for its pending write
//! before reading again, so a slow peer cannot grow the relay's queue.
use std::io::{self, Error, ErrorKind};
use std::ops::Range;
use std::os::fd::{AsFd, AsRawFd, BorrowedFd, OwnedFd};
use std::sync::Mutex;
use std::time::{Duration, Instant};

const LIMIT: usize = 16 * 1024;
const HALF_CLOSE: Duration = Duration::from_secs(60);
const MIN_QUIET: Duration = Duration::from_secs(10);

struct Activity {
    last: Instant,
    forwarded: Instant,
    pending: [bool; 2],
    draining: bool,
    retired: bool,
}

/// The two pumps hold this same lock only around nonblocking transfers.
/// Both relay buffers and kernel queues must be empty at retirement.
pub(super) struct BrowserStream {
    ports: [OwnedFd; 4],
    activity: Mutex<Activity>,
}

impl BrowserStream {
    pub fn new(ports: [OwnedFd; 4]) -> Self {
        Self {
            ports,
            activity: Mutex::new(Activity {
                last: Instant::now(),
                forwarded: Instant::now(),
                pending: [false; 2],
                draining: false,
                retired: false,
            }),
        }
    }

    pub fn run(&self, hop: usize, cancel: BorrowedFd<'_>, idle: Duration) -> io::Result<()> {
        let result = transfer(
            &self.ports[2 * hop],
            &self.ports[2 * hop + 1],
            cancel,
            Some(idle),
            HALF_CLOSE,
            Some((&self.activity, hop)),
        );
        // An error or timeout in either pump must release the other, even
        // while the FIFO holds a reference for the idle decision.
        if result.is_err() {
            self.shutdown();
        }
        result
    }

    pub fn last(&self) -> Option<Instant> {
        let a = self.activity.lock().unwrap();
        (!a.draining && !a.retired && !a.pending.contains(&true)).then_some(a.last)
    }

    pub fn eligible(last: Instant) -> Instant {
        last + MIN_QUIET
    }

    pub fn retire(&self, last: Instant, now: Instant) -> bool {
        let mut a = self.activity.lock().unwrap();
        if a.last != last
            || now < Self::eligible(last)
            || a.retired
            || a.draining
            || a.pending.contains(&true)
        {
            return false;
        }
        let mut poll = self.ports.each_ref().map(|p| libc::pollfd {
            fd: p.as_raw_fd(),
            events: libc::POLLIN | libc::POLLRDHUP,
            revents: 0,
        });
        for fd in &poll {
            let mut bytes: libc::c_int = 0;
            // SAFETY: each owned descriptor is a stream. Linux returns the
            // number of bytes still queued for transmission in one integer.
            if unsafe { libc::ioctl(fd.fd, libc::TIOCOUTQ as _, &mut bytes) } != 0 || bytes != 0 {
                return false;
            }
        }
        // SAFETY: the zero-time poll covers both TCP and both Unix endpoints.
        if unsafe { libc::poll(poll.as_mut_ptr(), 4, 0) } != 0 {
            return false;
        }
        a.retired = true;
        self.shutdown();
        true
    }

    fn shutdown(&self) {
        for fd in &self.ports {
            // SAFETY: ownership and close remain with this stream.
            unsafe {
                libc::shutdown(fd.as_raw_fd(), libc::SHUT_RDWR);
            }
        }
    }
}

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
            buffer: Box::default(),
            pending: 0..0,
            done: false,
        }
    }

    fn watch(&self, reverse: &Self, draining: bool) -> libc::pollfd {
        // Watch the read half for FIN even when downstream back-pressure
        // prevents a read. Stop asking once the drain period starts.
        let mut events = if draining { 0 } else { libc::POLLRDHUP };
        if !self.done && self.pending.is_empty() {
            events |= libc::POLLIN;
        }
        if !reverse.pending.is_empty() {
            events |= libc::POLLOUT;
        }
        libc::pollfd {
            fd: if events == 0 {
                -1
            } else {
                self.source.as_raw_fd()
            },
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
            if self.buffer.is_empty() {
                self.buffer = vec![0; LIMIT].into_boxed_slice();
            }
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
            if reading {
                self.release();
            }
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
        if self.pending.is_empty() {
            self.release();
        }
        Ok(true)
    }

    fn release(&mut self) {
        self.buffer = Box::default();
    }
}

// poll uses -1 for an indefinite wait. Round up sub-millisecond waits
// and check the monotonic clock again before forwarding any data.
fn timeout_ms(
    idle: Option<Duration>,
    inactive: Duration,
    stalled_after_fin: Option<Duration>,
    drain: Duration,
) -> io::Result<libc::c_int> {
    let idle_left = idle.map(|limit| limit.saturating_sub(inactive));
    let drain_left = stalled_after_fin.map(|elapsed| drain.saturating_sub(elapsed));
    let wait = match (idle_left, drain_left) {
        (None, None) => return Ok(-1),
        (Some(t), None) | (None, Some(t)) => t,
        (Some(a), Some(b)) => a.min(b),
    };
    if wait.is_zero() {
        return Err(ErrorKind::TimedOut.into());
    }
    Ok(wait.as_nanos().div_ceil(1_000_000).min(i32::MAX as u128) as i32)
}

/// Take both connected sockets. SSH has no idle limit. Either direction's
/// FIN starts a no-progress deadline. A successful send in either
/// direction, including the other pump of a browser path, renews it.
/// Never consume the cancellation signal, which may wake several streams.
pub(super) fn pump(
    left: impl AsFd,
    right: impl AsFd,
    cancel: BorrowedFd<'_>,
    idle: Option<Duration>,
) -> io::Result<()> {
    transfer(left, right, cancel, idle, HALF_CLOSE, None)
}

fn transfer(
    left: impl AsFd,
    right: impl AsFd,
    cancel: BorrowedFd<'_>,
    idle: Option<Duration>,
    drain: Duration,
    stream: Option<(&Mutex<Activity>, usize)>,
) -> io::Result<()> {
    let mut flows = [
        Direction::new(left.as_fd(), right.as_fd()),
        Direction::new(right.as_fd(), left.as_fd()),
    ];
    let revoke = libc::pollfd {
        fd: cancel.as_raw_fd(),
        events: libc::POLLIN,
        revents: 0,
    };
    let timeout = |last: Instant, eof: Option<Instant>, sent: Instant| {
        let now = Instant::now();
        timeout_ms(
            idle,
            now - last.max(sent),
            eof.map(|start| now - start.max(sent)),
            drain,
        )
    };
    let mut last = Instant::now();
    let mut sent = last;
    let mut eof = None;
    while !flows.iter().all(|flow| flow.done) {
        let mut fds = [
            flows[0].watch(&flows[1], eof.is_some()),
            flows[1].watch(&flows[0], eof.is_some()),
            revoke,
        ];
        // Even after EINTR the other pump may have renewed an apparently
        // expired deadline. Only decide under the lock after polling.
        let ms = timeout(last, eof, sent).unwrap_or(0);
        // SAFETY: all three entries are initialized and borrowed for this poll.
        if unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as _, ms) } < 0 {
            let e = Error::last_os_error();
            if e.kind() == ErrorKind::Interrupted {
                continue;
            }
            return Err(e);
        }
        // Readability, hangup or failure takes priority over ready traffic.
        if fds[2].revents != 0 {
            return Err(ErrorKind::PermissionDenied.into());
        }
        let mut activity = stream.map(|(state, hop)| (state.lock().unwrap(), hop));
        if activity.as_ref().is_some_and(|(a, _)| a.retired) {
            return Ok(());
        }
        // A poll timeout may be stale. Read the other pump's latest
        // send before deciding that the entire stream has stalled.
        if let Some((a, _)) = activity.as_ref() {
            sent = sent.max(a.forwarded);
        }
        timeout(last, eof, sent)?;
        if fds[..2]
            .iter()
            .any(|fd| fd.revents & (libc::POLLRDHUP | libc::POLLHUP) != 0)
        {
            eof.get_or_insert_with(Instant::now);
        }
        for (i, flow) in flows.iter_mut().enumerate() {
            let (fd, event) = if flow.pending.is_empty() {
                (fds[i], libc::POLLIN)
            } else {
                (fds[1 - i], libc::POLLOUT)
            };
            if !flow.done
                && fd.revents & (event | libc::POLLERR | libc::POLLHUP | libc::POLLNVAL) != 0
            {
                timeout(last, eof, sent)?;
                if flow.advance(fd)? {
                    last = Instant::now();
                    if event == libc::POLLOUT {
                        sent = last;
                    }
                    if flow.done {
                        eof.get_or_insert(last);
                    }
                }
            }
        }
        if let Some((a, hop)) = activity.as_mut() {
            a.pending[*hop] = flows.iter().any(|f| !f.pending.is_empty());
            a.draining |= eof.is_some();
            a.last = a.last.max(last);
            a.forwarded = a.forwarded.max(sent);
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
    use std::thread;

    const LIMIT_TIME: Duration = Duration::from_secs(2);

    fn pair() -> io::Result<(UnixStream, UnixStream)> {
        let (user, worker) = UnixStream::pair()?;
        user.set_read_timeout(Some(LIMIT_TIME))?;
        user.set_write_timeout(Some(LIMIT_TIME))?;
        Ok((user, worker))
    }

    #[test]
    fn idle_retirement_waits_for_both_pumps_and_kernel_writes() -> io::Result<()> {
        let (mut client, tab) = pair()?;
        let (a, b) = pair()?;
        let (mut server, out) = pair()?;
        let mut to_client = tab.try_clone()?;
        let mut to_server = out.try_clone()?;
        let stream = BrowserStream::new([tab.into(), a.into(), b.into(), out.into()]);
        let last = stream.last().unwrap();
        let now = BrowserStream::eligible(last);
        for hop in 0..2 {
            stream.activity.lock().unwrap().pending[hop] = true;
            assert!(stream.last().is_none());
            assert!(!stream.retire(last, now));
            stream.activity.lock().unwrap().pending[hop] = false;
        }
        for (writer, reader) in [(&mut to_client, &mut client), (&mut to_server, &mut server)] {
            writer.write_all(b"q")?;
            assert!(!stream.retire(last, now));
            reader.read_exact(&mut [0])?;
        }
        assert!(stream.retire(last, now));
        Ok(())
    }

    #[test]
    fn browser_idle_and_unlimited_ssh_wait() -> io::Result<()> {
        let idle = Duration::from_secs(300);
        let tick = Duration::from_nanos(1);
        assert_eq!(timeout_ms(None, Duration::MAX, None, HALF_CLOSE)?, -1);
        assert_eq!(
            timeout_ms(Some(idle), Duration::ZERO, None, HALF_CLOSE)?,
            300_000
        );
        assert_eq!(timeout_ms(Some(idle), idle - tick, None, HALF_CLOSE)?, 1);
        let error = timeout_ms(Some(idle), idle, None, HALF_CLOSE).unwrap_err();
        assert_eq!(error.kind(), ErrorKind::TimedOut);
        Ok(())
    }

    #[test]
    fn half_close_deadline_counts_stalled_time() -> io::Result<()> {
        let minute = Duration::from_secs(60);
        let tick = Duration::from_nanos(1);
        for idle in [None, Some(Duration::from_secs(300))] {
            // The elapsed interval starts at FIN or the latest send.
            let wait = |elapsed| timeout_ms(idle, Duration::ZERO, Some(elapsed), HALF_CLOSE);
            assert_eq!(wait(Duration::ZERO)?, 60_000);
            assert_eq!(wait(minute - tick)?, 1);
            assert_eq!(wait(minute).unwrap_err().kind(), ErrorKind::TimedOut);
        }
        Ok(())
    }

    #[test]
    fn each_forwarded_byte_renews_the_half_close_deadline() -> io::Result<()> {
        let (mut a, left) = pair()?;
        let (mut b, right) = pair()?;
        let (_grant, cancel) = pair()?;
        let drain = Duration::from_millis(200);
        let worker =
            thread::spawn(move || transfer(left, right, cancel.as_fd(), None, drain, None));
        a.shutdown(Shutdown::Write)?;
        assert_eq!(b.read(&mut [0])?, 0);
        let start = Instant::now();
        for i in 0..7 {
            thread::sleep(Duration::from_millis(50));
            b.write_all(&[i])?;
            let mut byte = [0];
            a.read_exact(&mut byte)?;
            assert_eq!(byte, [i]);
        }
        assert!(start.elapsed() > drain);
        let last = Instant::now();
        assert_eq!(a.read(&mut [0])?, 0);
        assert!(last.elapsed() >= drain - Duration::from_millis(30));
        assert_eq!(
            worker.join().unwrap().unwrap_err().kind(),
            ErrorKind::TimedOut
        );
        Ok(())
    }

    #[test]
    fn drain_then_half_close_and_accept_reply() -> io::Result<()> {
        let (mut a, left) = pair()?;
        let (mut b, right) = pair()?;
        let (_grant, cancel) = pair()?;
        let worker = thread::spawn(move || pump(left, right, cancel.as_fd(), Some(LIMIT_TIME)));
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
        let (_grant, cancel) = pair()?;
        let idle = Duration::from_millis(25);
        let start = Instant::now();
        let error = pump(left, right, cancel.as_fd(), Some(idle)).unwrap_err();
        assert_eq!(error.kind(), ErrorKind::TimedOut);
        assert!(start.elapsed() >= idle);
        assert_eq!(a.read(&mut [0])?, 0);
        assert_eq!(b.read(&mut [0])?, 0);
        Ok(())
    }

    #[test]
    fn readable_revocation_stays_pending_for_the_whole_grant() -> io::Result<()> {
        let (mut cancel, mut grant) = pair()?;
        grant.write_all(b"x")?;
        for _ in 0..2 {
            let (mut a, left) = pair()?;
            let (mut b, right) = pair()?;
            a.write_all(b"discard")?;
            let error = pump(left, right, cancel.as_fd(), Some(LIMIT_TIME)).unwrap_err();
            assert_eq!(error.kind(), ErrorKind::PermissionDenied);
            assert_eq!(b.read(&mut [0])?, 0);
        }
        let mut signal = [0];
        cancel.read_exact(&mut signal)?;
        assert_eq!(&signal, b"x");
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
    fn fin_starts_drain_even_when_last_bytes_cannot_be_forwarded() -> io::Result<()> {
        for idle in [None, Some(Duration::from_secs(300))] {
            let (mut a, left) = pair()?;
            let (_b, right) = pair()?;
            fill(&right)?;
            let (_grant, cancel) = pair()?;
            a.write_all(b"last bytes")?;
            a.shutdown(Shutdown::Write)?;
            let drain = Duration::from_millis(25);
            let start = Instant::now();
            let worker =
                thread::spawn(move || transfer(left, right, cancel.as_fd(), idle, drain, None));
            // Bound the test even if the worker misses the FIN.
            let _ = a.read(&mut [0])?;
            assert_eq!(
                worker.join().unwrap().unwrap_err().kind(),
                ErrorKind::TimedOut
            );
            assert!((drain..LIMIT_TIME).contains(&start.elapsed()));
        }
        Ok(())
    }

    #[test]
    fn blocked_ssh_output_allows_reverse_traffic_and_revocation_by_close() -> io::Result<()> {
        let (mut a, left) = pair()?;
        let (mut b, right) = pair()?;
        fill(&right)?;
        a.write_all(b"pending")?;
        let (grant, cancel) = pair()?;
        let worker = thread::spawn(move || pump(left, right, cancel.as_fd(), None));
        b.write_all(b"ping")?;
        let mut reply = [0; 4];
        a.read_exact(&mut reply)?;
        assert_eq!(&reply, b"ping");
        drop(grant);
        let mut prefix = Vec::new();
        b.take((LIMIT + 1) as u64).read_to_end(&mut prefix)?;
        assert!(!prefix.is_empty() && prefix.iter().all(|&byte| byte == 0));
        let error = worker.join().unwrap().unwrap_err();
        assert_eq!(error.kind(), ErrorKind::PermissionDenied);
        Ok(())
    }
}
