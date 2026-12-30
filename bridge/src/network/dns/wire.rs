// SPDX-License-Identifier: GPL-2.0-or-later
//! Private packet channels. The guard never parses a DNS record or a name
//! supplied by the child. One reply fits in a single Unix socket packet.
use super::Answer;
use std::io::{self, ErrorKind};
use std::net::IpAddr;
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd};

const LIMIT: usize = 4 + 5 + 64 * 17; // request ID, TTL + completion, IPv6 entries

pub(super) fn pair() -> io::Result<[OwnedFd; 2]> {
    let mut raw = [-1; 2];
    if unsafe {
        libc::socketpair(
            libc::AF_UNIX,
            libc::SOCK_SEQPACKET | libc::SOCK_CLOEXEC,
            0,
            raw.as_mut_ptr(),
        )
    } < 0
    {
        return Err(io::Error::last_os_error());
    }
    Ok(raw.map(|fd| unsafe { OwnedFd::from_raw_fd(fd) }))
}

pub(super) fn send(socket: &impl AsRawFd, data: &[u8]) -> io::Result<()> {
    if data.is_empty() || data.len() > LIMIT {
        return Err(ErrorKind::InvalidInput.into());
    }
    let n = unsafe {
        libc::send(
            socket.as_raw_fd(),
            data.as_ptr().cast(),
            data.len(),
            libc::MSG_NOSIGNAL | libc::MSG_DONTWAIT,
        )
    };
    if n < 0 {
        return Err(io::Error::last_os_error());
    }
    if n as usize != data.len() {
        return Err(ErrorKind::WriteZero.into());
    }
    Ok(())
}

pub(super) fn read(socket: &impl AsRawFd) -> io::Result<Vec<u8>> {
    // One byte of headroom also rejects truncation on kernels that
    // do not support MSG_TRUNC on Unix seqpacket sockets.
    let mut buf = vec![0u8; LIMIT + 1];
    let n = unsafe {
        libc::recv(
            socket.as_raw_fd(),
            buf.as_mut_ptr().cast(),
            buf.len(),
            libc::MSG_DONTWAIT,
        )
    };
    if n < 0 {
        return Err(io::Error::last_os_error());
    }
    if n == 0 || n as usize > LIMIT {
        return Err(ErrorKind::InvalidData.into());
    }
    buf.truncate(n as usize);
    Ok(buf)
}

pub(super) fn encode(answer: &Answer) -> Vec<u8> {
    let mut buf = answer.ttl.to_be_bytes().to_vec();
    buf.push(answer.complete.into());
    for addr in &answer.addresses {
        match addr {
            IpAddr::V4(v4) => {
                buf.push(4);
                buf.extend(v4.octets());
            }
            IpAddr::V6(v6) => {
                buf.push(6);
                buf.extend(v6.octets());
            }
        }
    }
    buf
}

pub(super) fn answer(buf: &[u8]) -> io::Result<Answer> {
    let Some((ttl, [complete @ 0..=1, tail @ ..])) = buf.split_first_chunk::<4>() else {
        return Err(ErrorKind::InvalidData.into());
    };
    let mut data = tail;
    let mut addresses = Vec::new();
    while let Some((&family, rest)) = data.split_first() {
        if addresses.len() >= 64 {
            return Err(ErrorKind::InvalidData.into());
        }
        match family {
            4 => {
                let (v4, next) = rest
                    .split_first_chunk::<4>()
                    .ok_or(ErrorKind::InvalidData)?;
                addresses.push(IpAddr::from(*v4));
                data = next;
            }
            6 => {
                let (v6, next) = rest
                    .split_first_chunk::<16>()
                    .ok_or(ErrorKind::InvalidData)?;
                addresses.push(IpAddr::from(*v6));
                data = next;
            }
            _ => return Err(ErrorKind::InvalidData.into()),
        }
    }
    if addresses.is_empty() {
        return Err(ErrorKind::InvalidData.into());
    }
    Ok(Answer {
        ttl: u32::from_be_bytes(*ttl),
        complete: *complete != 0,
        addresses,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn single_packet_and_rejected_partial_entries() -> io::Result<()> {
        let [a, b] = pair()?;
        let v6 = IpAddr::from([7; 16]);
        let old = Answer {
            addresses: vec![v6; 64],
            ttl: 29,
            complete: true,
        };
        let mut bytes = encode(&old);
        send(&a, &bytes)?;
        let decoded = answer(&read(&b)?)?;
        assert_eq!(decoded.addresses, old.addresses);
        assert!(decoded.complete);
        assert_eq!(decoded.ttl, 29);
        assert!(answer(&bytes[..bytes.len() - 1]).is_err());
        assert!(answer(&bytes[..5]).is_err());
        bytes.extend([4, 1, 2, 3, 4]);
        assert!(answer(&bytes).is_err());
        assert!(send(&a, &bytes).is_err());
        Ok(())
    }
}
