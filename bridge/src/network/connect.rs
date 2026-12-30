// SPDX-License-Identifier: GPL-2.0-or-later
//! Pinned numeric destinations only. The single deadline covers all
//! candidates. A disconnected client or a revoked grant wakes every wait.
use super::Grant;
use std::io::{self, Error, ErrorKind};
use std::mem::size_of_val;
use std::net::{IpAddr, SocketAddr, TcpStream};
use std::os::fd::{AsFd, AsRawFd, BorrowedFd, FromRawFd};
use std::time::{Duration, Instant};

pub(super) fn wait(
    fd: BorrowedFd<'_>,
    events: i16,
    grant: &Grant,
    peer: Option<BorrowedFd<'_>>,
    until: Instant,
) -> io::Result<()> {
    let mut fds = [
        libc::pollfd {
            fd: fd.as_raw_fd(),
            events,
            revents: 0,
        },
        libc::pollfd {
            fd: grant.cancellation().as_raw_fd(),
            events: libc::POLLIN | libc::POLLRDHUP,
            revents: 0,
        },
        libc::pollfd {
            fd: peer.map_or(-1, |p| p.as_raw_fd()),
            events: libc::POLLRDHUP,
            revents: 0,
        },
    ];
    loop {
        let remaining = until
            .checked_duration_since(Instant::now())
            .filter(|d| !d.is_zero())
            .ok_or(ErrorKind::TimedOut)?;
        let ms = remaining
            .as_nanos()
            .div_ceil(1_000_000)
            .min(i32::MAX as u128) as i32;
        // SAFETY: all nonnegative descriptors remain borrowed for this call.
        let n = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as _, ms) };
        if n < 0 {
            let e = Error::last_os_error();
            if e.kind() == ErrorKind::Interrupted {
                continue;
            }
            return Err(e);
        }
        if fds[1].revents != 0 {
            return Err(ErrorKind::PermissionDenied.into());
        }
        if fds[2].revents != 0 {
            return Err(ErrorKind::BrokenPipe.into());
        }
        if n == 0 || Instant::now() >= until {
            return Err(ErrorKind::TimedOut.into());
        }
        if fds[0].revents & libc::POLLNVAL != 0 {
            return Err(ErrorKind::InvalidInput.into());
        }
        return Ok(());
    }
}

fn single(
    addr: SocketAddr,
    grant: &Grant,
    peer: BorrowedFd<'_>,
    until: Instant,
) -> io::Result<TcpStream> {
    let family = if addr.is_ipv4() {
        libc::AF_INET
    } else {
        libc::AF_INET6
    };
    // SAFETY: create a dedicated stream, with no sharing across exec.
    let fd = unsafe {
        libc::socket(
            family,
            libc::SOCK_STREAM | libc::SOCK_NONBLOCK | libc::SOCK_CLOEXEC,
            0,
        )
    };
    if fd < 0 {
        return Err(Error::last_os_error());
    }
    // SAFETY: sole owner of the new fd, closed on every error or timeout.
    let socket = unsafe { TcpStream::from_raw_fd(fd) };
    if !grant.valid() {
        return Err(ErrorKind::PermissionDenied.into());
    }
    let rc = match addr.ip() {
        IpAddr::V4(ip) => {
            // SAFETY: fully zeroed IPv4 structure with no pointers.
            let mut a: libc::sockaddr_in = unsafe { std::mem::zeroed() };
            a.sin_family = libc::AF_INET as _;
            a.sin_port = addr.port().to_be();
            a.sin_addr.s_addr = u32::from_ne_bytes(ip.octets());
            // SAFETY: a lives through the syscall and matches the socket family.
            unsafe { libc::connect(fd, (&raw const a).cast(), size_of_val(&a) as _) }
        }
        IpAddr::V6(ip) => {
            // SAFETY: no flow or scope id for these unicast destinations.
            let mut a: libc::sockaddr_in6 = unsafe { std::mem::zeroed() };
            a.sin6_family = libc::AF_INET6 as _;
            a.sin6_port = addr.port().to_be();
            a.sin6_addr.s6_addr = ip.octets();
            // SAFETY: a lives through the syscall and matches the socket family.
            unsafe { libc::connect(fd, (&raw const a).cast(), size_of_val(&a) as _) }
        }
    };
    if rc != 0 {
        let e = Error::last_os_error();
        if e.raw_os_error() != Some(libc::EINPROGRESS) {
            return Err(e);
        }
        wait(socket.as_fd(), libc::POLLOUT, grant, Some(peer), until)?;
        if let Some(e) = socket.take_error()? {
            return Err(e);
        }
    }
    if !grant.valid() || socket.peer_addr()? != addr {
        return Err(ErrorKind::PermissionDenied.into());
    }
    Ok(socket)
}

pub(super) fn open(
    set: &[IpAddr],
    port: u16,
    grant: &Grant,
    peer: BorrowedFd<'_>,
) -> io::Result<TcpStream> {
    let until = Instant::now() + Duration::from_secs(10);
    let count = set.len().min(3);
    let mut error = Error::from(ErrorKind::NetworkUnreachable);
    for (i, &ip) in set.iter().take(count).enumerate() {
        let now = Instant::now();
        let left = until
            .checked_duration_since(now)
            .ok_or(ErrorKind::TimedOut)?;
        let slice = left / (count - i) as u32;
        match single((ip, port).into(), grant, peer, now + slice) {
            Ok(s) => return Ok(s),
            Err(e)
                if matches!(
                    e.kind(),
                    ErrorKind::PermissionDenied | ErrorKind::BrokenPipe
                ) =>
            {
                return Err(e);
            }
            Err(e) => error = e,
        }
    }
    Err(error)
}

pub(super) fn keepalive(socket: &TcpStream) -> io::Result<()> {
    for (level, option, value) in [
        (libc::SOL_SOCKET, libc::SO_KEEPALIVE, 1i32),
        (libc::IPPROTO_TCP, libc::TCP_KEEPIDLE, 60),
        (libc::IPPROTO_TCP, libc::TCP_KEEPINTVL, 15),
        (libc::IPPROTO_TCP, libc::TCP_KEEPCNT, 4),
    ] {
        // SAFETY: Linux takes one native integer for each of these options.
        let rc = unsafe {
            libc::setsockopt(
                socket.as_raw_fd(),
                level,
                option,
                (&raw const value).cast(),
                size_of_val(&value) as _,
            )
        };
        if rc != 0 {
            return Err(Error::last_os_error());
        }
    }
    Ok(())
}
