// SPDX-License-Identifier: GPL-2.0-or-later
//! One SOCKS5 CONNECT per private tab stream. The caller supplies the
//! handshake deadline and applies destination policy before replying.
use super::address::valid_name;
use std::io::{self, ErrorKind, Read, Write};
use std::net::IpAddr;

#[derive(Debug, PartialEq, Eq)]
pub(super) enum Host {
    Address(IpAddr),
    Name(String),
}

#[derive(Debug, PartialEq, Eq)]
pub(super) struct Request {
    pub host: Host,
    pub port: u16,
}

fn field<const N: usize>(stream: &mut impl Read) -> io::Result<[u8; N]> {
    let mut bytes = [0; N];
    stream.read_exact(&mut bytes)?;
    Ok(bytes)
}

/// Negotiate no authentication and consume exactly the request header.
/// Drop the stream on error. Only a parsed request gets a CONNECT reply.
pub(super) fn read<T: Read + Write>(stream: &mut T) -> io::Result<Request> {
    let [5, count] = field::<2>(stream)? else {
        return Err(ErrorKind::InvalidData.into());
    };
    if count != 1 || field::<1>(stream)? != [0] {
        stream.write_all(&[5, 0xff])?;
        stream.flush()?;
        return Err(ErrorKind::InvalidData.into());
    }
    stream.write_all(&[5, 0])?;
    stream.flush()?;

    let [5, 1, 0, kind] = field::<4>(stream)? else {
        return Err(ErrorKind::InvalidData.into());
    };
    let host = match kind {
        1 => Host::Address(IpAddr::from(field::<4>(stream)?)),
        4 => Host::Address(IpAddr::from(field::<16>(stream)?)),
        3 => {
            let [len] = field::<1>(stream)?;
            let mut bytes = vec![0; usize::from(len)];
            stream.read_exact(&mut bytes)?;
            let name = String::from_utf8(bytes).map_err(|_| ErrorKind::InvalidData)?;
            if !valid_name(&name) {
                return Err(ErrorKind::InvalidData.into());
            }
            Host::Name(name)
        }
        _ => return Err(ErrorKind::InvalidData.into()),
    };
    let port = u16::from_be_bytes(field(stream)?);
    if port == 0 {
        return Err(ErrorKind::InvalidData.into());
    }
    Ok(Request { host, port })
}

pub(super) fn reply(stream: &mut impl Write, success: bool) -> io::Result<()> {
    // Report a generic failure or success without exposing the relay's address.
    stream.write_all(&[5, u8::from(!success), 0, 1, 0, 0, 0, 0, 0, 0])?;
    stream.flush()
}

#[cfg(test)]
mod tests {
    use super::*;

    struct Wire<'a>(&'a [u8], Vec<u8>);

    impl Read for Wire<'_> {
        fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
            let n = buf.len().min(1);
            self.0.read(&mut buf[..n])
        }
    }

    impl Write for Wire<'_> {
        fn write(&mut self, buf: &[u8]) -> io::Result<usize> {
            self.1.write(buf)
        }
        fn flush(&mut self) -> io::Result<()> {
            Ok(())
        }
    }

    #[test]
    fn fragmented_name_leaves_payload_untouched() {
        let input = b"\x05\x01\0\x05\x01\0\x03\x09Lake.test\x20\xfbTLS";
        let mut wire = Wire(input, vec![]);
        let request = read(&mut wire).unwrap();
        assert_eq!(request.host, Host::Name("Lake.test".into()));
        assert_eq!(request.port, 8443);
        assert_eq!(wire.0, b"TLS");
        assert_eq!(wire.1, [5, 0]);
        for n in 0..input.len() - 3 {
            assert!(read(&mut Wire(&input[..n], vec![])).is_err());
        }
    }

    #[test]
    fn binary_addresses_and_replies() {
        for (kind, bytes, expected) in [
            (1, &[1, 2, 3, 4][..], "1.2.3.4"),
            (4, &[1; 16][..], "101:101:101:101:101:101:101:101"),
        ] {
            let input = [&[5, 1, 0, 5, 1, 0, kind][..], bytes, &[0, 80]].concat();
            let request = read(&mut Wire(&input, vec![])).unwrap();
            assert_eq!(request.host, Host::Address(expected.parse().unwrap()));
            assert_eq!(request.port, 80);
        }
        for (success, code) in [(true, 0), (false, 1)] {
            let mut out = vec![];
            reply(&mut out, success).unwrap();
            assert_eq!(out, [5, code, 0, 1, 0, 0, 0, 0, 0, 0]);
        }
    }

    #[test]
    fn rejects_other_methods_commands_and_ambiguous_destinations() {
        let valid = [5, 1, 0, 5, 1, 0, 1, 1, 2, 3, 4, 0, 80];
        for (index, byte) in [
            (0, 4),
            (1, 0),
            (1, 2),
            (2, 2),
            (3, 4),
            (4, 2),
            (4, 3),
            (5, 1),
            (6, 2),
            (12, 0),
        ] {
            let mut input = valid;
            input[index] = byte;
            assert!(read(&mut Wire(&input, vec![])).is_err());
        }
        for name in [
            "",
            "127.0.0.1",
            "0177.1",
            "0x7f000001",
            "::1",
            "é.test",
            "x.test\0",
        ] {
            let mut input = vec![5, 1, 0, 5, 1, 0, 3, name.len() as u8];
            input.extend_from_slice(name.as_bytes());
            input.extend_from_slice(&[0, 80]);
            assert!(read(&mut Wire(&input, vec![])).is_err());
        }
    }
}
