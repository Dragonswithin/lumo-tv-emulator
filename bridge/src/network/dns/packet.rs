// SPDX-License-Identifier: GPL-2.0-or-later
//! One absolute A or AAAA question. Keep wire labels separate until their
//! syntax is checked. C string expansion can lose an embedded dot or NUL.
//! The child sends no EDNS options and never accepts glue as an answer.
use crate::network::address::valid_name;
use std::io::{self, ErrorKind};
use std::net::IpAddr;

const A: u16 = 1;
const CNAME: u16 = 5;
const AAAA: u16 = 28;
const IN: u16 = 1;
const BAD: ErrorKind = ErrorKind::InvalidData;

#[derive(Debug, PartialEq, Eq)]
pub(super) enum Reply {
    /// An unrelated datagram. Continue waiting within the existing deadline.
    Ignore,
    Truncated,
    Refused,
    Negative,
    /// If addresses is empty, continue at the last alias. The caller also
    /// bounds the chain across packets, including the minimum TTL.
    Records {
        addresses: Vec<IpAddr>,
        aliases: Vec<String>,
        ttl: u32,
    },
}

pub(super) fn question(name: &str, v6: bool, id: u16) -> io::Result<Vec<u8>> {
    if !valid_name(name) {
        return Err(ErrorKind::InvalidInput.into());
    }
    let mut out = Vec::with_capacity(name.len() + 18);
    for item in [id, 0x0100, 1, 0, 0, 0] {
        out.extend(item.to_be_bytes());
    }
    for label in name.split('.') {
        out.push(label.len() as u8);
        out.extend(label.bytes().map(|b| b.to_ascii_lowercase()));
    }
    out.push(0);
    out.extend(if v6 { AAAA } else { A }.to_be_bytes());
    out.extend(IN.to_be_bytes());
    Ok(out)
}

struct Reader<'a> {
    bytes: &'a [u8],
    pos: usize,
    // DNS compression uses 14-bit offsets. A pointer can refer only to
    // a known label boundary in a previously decoded name.
    labels: [u64; 256],
}

impl<'a> Reader<'a> {
    fn take(&mut self, n: usize) -> io::Result<&'a [u8]> {
        let data = self.bytes.get(self.pos..self.pos + n).ok_or(BAD)?;
        self.pos += n;
        Ok(data)
    }

    fn word(&mut self) -> io::Result<u16> {
        let bytes = self.take(2)?;
        Ok(u16::from_be_bytes([bytes[0], bytes[1]]))
    }

    fn name(&mut self) -> io::Result<String> {
        let mut out = String::new();
        let mut at = self.pos;
        let mut before = at;
        let mut resume = None;
        // 127 one-byte labels fit in a name. Allow compressed suffixes
        // too, while keeping the work per record bounded.
        for _ in 0..256 {
            let length = *self.bytes.get(at).ok_or(BAD)?;
            if at < 16384 {
                self.labels[at / 64] |= 1 << (at % 64);
            }
            match length {
                0 => {
                    self.pos = resume.unwrap_or(at + 1);
                    return Ok(out);
                }
                1..=63 => {
                    let end = at + 1 + usize::from(length);
                    let label = self.bytes.get(at + 1..end).ok_or(BAD)?;
                    if !label.is_ascii() || label.contains(&b'.') || label.contains(&0) {
                        return Err(BAD.into());
                    }
                    if !out.is_empty() {
                        out.push('.');
                    }
                    out.extend(label.iter().map(|b| char::from(b.to_ascii_lowercase())));
                    if out.len() > 253 {
                        return Err(BAD.into());
                    }
                    at = end;
                }
                192..=255 => {
                    let offset = usize::from(u16::from_be_bytes([
                        length & 63,
                        *self.bytes.get(at + 1).ok_or(BAD)?,
                    ]));
                    if offset >= before || self.labels[offset / 64] & (1 << (offset % 64)) == 0 {
                        return Err(BAD.into());
                    }
                    resume.get_or_insert(at + 2);
                    before = offset;
                    at = offset;
                }
                _ => return Err(BAD.into()),
            }
        }
        Err(BAD.into())
    }
}

pub(super) fn parse(packet: &[u8], name: &str, v6: bool, id: u16) -> io::Result<Reply> {
    if !valid_name(name) {
        return Err(ErrorKind::InvalidInput.into());
    }
    if !(12..=65535).contains(&packet.len()) || packet[..2] != id.to_be_bytes() {
        return Ok(Reply::Ignore);
    }
    let mut r = Reader {
        bytes: packet,
        pos: 2,
        labels: [0; 256],
    };
    let flags = r.word()?;
    if flags & 0xf800 != 0x8000 || r.word()? != 1 {
        return Ok(Reply::Ignore);
    }
    let count = r.word()?;
    let authority = r.word()?;
    let additional = r.word()?;
    let expected = if v6 { AAAA } else { A };
    // Until the whole question matches this packet cannot affect the
    // lookup, even if it reuses our ID or sets TC.
    let Ok(origin) = r.name() else {
        return Ok(Reply::Ignore);
    };
    if !origin.eq_ignore_ascii_case(name)
        || r.word().ok() != Some(expected)
        || r.word().ok() != Some(IN)
    {
        return Ok(Reply::Ignore);
    }
    if flags & 0x0040 != 0 {
        return Err(BAD.into());
    }
    if flags & 0x0200 != 0 {
        return Ok(Reply::Truncated);
    }
    if flags & 15 != 0 {
        return Ok(Reply::Refused);
    }
    if count > 64 + 8 {
        return Err(BAD.into());
    }
    let mut links = Vec::new();
    let mut data = Vec::new();
    let mut ttl = u32::MAX;
    let mut ns = false;
    let mut soa = false;
    let mut opt = false;
    for i in 0..u32::from(count) + u32::from(authority) + u32::from(additional) {
        let owner = r.name()?;
        let ty = r.word()?;
        let class = r.word()?;
        let seconds = (u32::from(r.word()?) << 16) | u32::from(r.word()?);
        let len = usize::from(r.word()?);
        let end = r.pos + len;
        if i < u32::from(count) {
            if class != IN || !valid_name(&owner) {
                return Err(BAD.into());
            }
            ttl = ttl.min(if seconds > i32::MAX as u32 {
                0
            } else {
                seconds
            });
            if ty == CNAME && links.len() < 8 {
                let target = r.name()?;
                if !valid_name(&target) {
                    return Err(BAD.into());
                }
                links.push((owner, target));
            } else if ty == expected && data.len() < 64 {
                let bytes = r.take(len)?;
                let ip = match bytes.len() {
                    4 if !v6 => IpAddr::from(<[u8; 4]>::try_from(bytes).map_err(|_| BAD)?),
                    16 if v6 => IpAddr::from(<[u8; 16]>::try_from(bytes).map_err(|_| BAD)?),
                    _ => return Err(BAD.into()),
                };
                data.push((owner, ip));
            } else {
                return Err(BAD.into());
            }
        } else if i < u32::from(count) + u32::from(authority) && (ty == 2 || ty == 6) {
            if class != IN {
                return Err(BAD.into());
            }
            r.name()?;
            if ty == 6 {
                soa = true;
                r.name()?;
                r.take(20)?;
            } else {
                ns = true;
            }
        } else {
            if ty == 41 {
                if opt
                    || i < u32::from(count) + u32::from(authority)
                    || !owner.is_empty()
                    || seconds >> 16 != 0
                {
                    return Err(BAD.into());
                }
                opt = true;
            }
            r.take(len)?;
        }
        if r.pos != end {
            return Err(BAD.into());
        }
    }
    if r.pos != packet.len() || (ns && !soa && count == 0) {
        return Err(BAD.into());
    }
    if count == 0 {
        return Ok(Reply::Negative);
    }
    // RR order is arbitrary. Accept exactly one chain rooted at the
    // requested name and all addresses at its terminal owner, in wire order.
    let mut aliases = Vec::new();
    while !links.is_empty() {
        let current = aliases.last().unwrap_or(&origin);
        let k = links
            .iter()
            .position(|(from, _)| from == current)
            .ok_or(BAD)?;
        let (_, target) = links.swap_remove(k);
        if target == origin || aliases.contains(&target) {
            return Err(BAD.into());
        }
        aliases.push(target);
    }
    let terminal = aliases.last().unwrap_or(&origin);
    if data.iter().any(|(owner, _)| owner != terminal) {
        return Err(BAD.into());
    }
    Ok(Reply::Records {
        aliases,
        addresses: data.into_iter().map(|(_, ip)| ip).collect(),
        ttl,
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    const ID: u16 = 0x71a8;
    const NAME: &str = "clip.test";
    const OWNER: &[u8] = &[0xc0, 12];

    fn response(count: u16, v6: bool) -> Vec<u8> {
        let mut p = question(NAME, v6, ID).unwrap();
        p[2..4].copy_from_slice(&[0x81, 0x80]);
        p[6..8].copy_from_slice(&count.to_be_bytes());
        p
    }

    fn add(p: &mut Vec<u8>, owner: &[u8], ty: u16, ttl: u32, payload: &[u8]) {
        p.extend(owner);
        p.extend(ty.to_be_bytes());
        p.extend(IN.to_be_bytes());
        p.extend(ttl.to_be_bytes());
        p.extend((payload.len() as u16).to_be_bytes());
        p.extend(payload);
    }

    fn parse4(p: &[u8]) -> io::Result<Reply> {
        parse(p, NAME, false, ID)
    }

    #[test]
    fn absolute_question_and_unrelated_packets() {
        assert_eq!(
            question("Clip.TEST", false, ID).unwrap(),
            b"\x71\xa8\x01\x00\x00\x01\x00\x00\x00\x00\x00\x00\x04clip\x04test\0\0\x01\0\x01"
        );
        for invalid in ["a", "a.test.", "a.local", "2.0.0.1", "a..b", "a\0b.com"] {
            assert!(question(invalid, false, ID).is_err());
        }
        let mut p = response(1, false);
        let n = p.len();
        add(&mut p, OWNER, A, 30, &[192, 0, 2, 1]);
        // A mismatched reply must not end the exchange.
        for len in 0..n {
            assert_eq!(parse4(&p[..len]).unwrap(), Reply::Ignore);
        }
        for at in [0, 2, 13, n - 3, n - 1] {
            let mut wrong = p.clone();
            wrong[at] ^= if at == 13 { 1 } else { 0x80 };
            assert_eq!(parse4(&wrong).unwrap(), Reply::Ignore);
        }
        assert_eq!(parse4(&response(0, true)).unwrap(), Reply::Ignore);
        p[13] = b'C';
        assert!(matches!(parse4(&p), Ok(Reply::Records { ttl: 30, .. })));
    }

    #[test]
    fn no_data_refusal_and_truncation_are_distinct() {
        let mut p = response(0, false);
        assert_eq!(parse4(&p).unwrap(), Reply::Negative);
        p[3] |= 5;
        assert_eq!(parse4(&p).unwrap(), Reply::Refused);
        let mut p = response(2, false);
        p[2] |= 2;
        assert_eq!(parse4(&p).unwrap(), Reply::Truncated);
        assert_eq!(parse(&p, NAME, false, 9).unwrap(), Reply::Ignore);
    }

    #[test]
    fn compressed_aliases_with_minimum_ttl_and_complete_address_set() {
        let mut p = response(4, false);
        // Owners may appear before the CNAME which points at them.
        let start = p.len() as u8;
        add(&mut p, b"\x03end\xc0\x11", A, 150, &[192, 0, 2, 2]);
        add(&mut p, &[0xc0, start], A, 80, &[10, 0, 0, 6]);
        add(&mut p, b"\x03hop\xc0\x11", CNAME, 10, &[0xc0, start]);
        add(&mut p, OWNER, CNAME, 60, b"\x03HOP\xc0\x11");
        assert_eq!(
            parse4(&p).unwrap(),
            Reply::Records {
                addresses: vec![IpAddr::from([192, 0, 2, 2]), IpAddr::from([10, 0, 0, 6])],
                aliases: vec!["hop.test".into(), "end.test".into()],
                ttl: 10,
            }
        );
        for len in question(NAME, false, ID).unwrap().len()..p.len() {
            assert!(parse4(&p[..len]).is_err());
        }
        p.push(0);
        assert!(parse4(&p).is_err());
    }

    #[test]
    fn alias_continuation_and_aaaa() {
        let mut p = response(1, true);
        add(&mut p, OWNER, CNAME, 14, b"\x03aaa\xc0\x11");
        assert_eq!(
            parse(&p, NAME, true, ID).unwrap(),
            Reply::Records {
                addresses: vec![],
                aliases: vec!["aaa.test".into()],
                ttl: 14,
            }
        );
        let mut p = response(1, true);
        add(&mut p, OWNER, AAAA, 50, &[42; 16]);
        assert_eq!(
            parse(&p, NAME, true, ID).unwrap(),
            Reply::Records {
                addresses: vec![IpAddr::from([42; 16])],
                aliases: vec![],
                ttl: 50,
            }
        );
    }

    #[test]
    fn no_partial_success_for_bad_answers_or_incomplete_sections() {
        for (owner, ty, bytes) in [
            (OWNER, A, &[1, 2, 3][..]),
            (OWNER, AAAA, &[0; 16][..]),
            (OWNER, CNAME, b"\x03new\xc0\x11"),
            (&[0xc0, 0][..], A, &[1, 2, 3, 4]),
            (&[0xc0, 13][..], A, &[1, 2, 3, 4]),
            (b"\x03new\xc0\x11", A, &[1, 2, 3, 4]),
        ] {
            let mut p = response(2, false);
            add(&mut p, OWNER, A, 60, &[1, 2, 3, 4]);
            add(&mut p, owner, ty, 60, bytes);
            assert!(parse4(&p).is_err());
        }
        let mut p = response(1, false);
        add(&mut p, OWNER, A, 60, &[1, 2, 3, 4]);
        p[11] = 1;
        assert!(parse4(&p).is_err());
        add(&mut p, OWNER, A, 60, &[192, 0, 2, 1]);
        let Reply::Records { addresses, .. } = parse4(&p).unwrap() else {
            panic!()
        };
        assert_eq!(addresses, [IpAddr::from([1, 2, 3, 4])]);
    }

    #[test]
    fn refuse_alias_loops_ambiguous_labels_and_bad_compression() {
        for target in [
            OWNER,
            b"\x03a.b\xc0\x11",
            b"\x03a\0b\xc0\x11",
            b"\x03new\x05local\0",
            b"\x03new\xc0\x11\0",
            b"\xc0\x27",
            b"\xc0\xff",
            b"\x40",
            b"\xc0",
        ] {
            let mut p = response(1, false);
            add(&mut p, OWNER, CNAME, 15, target);
            assert!(parse4(&p).is_err());
        }
        let mut p = response(2, false);
        add(&mut p, OWNER, CNAME, 20, b"\x03one\xc0\x11");
        add(&mut p, OWNER, CNAME, 20, b"\x03two\xc0\x11");
        assert!(parse4(&p).is_err());
    }

    #[test]
    fn never_return_only_the_first_64() {
        let mut p = response(64, false);
        for i in 1..=64 {
            add(&mut p, OWNER, A, 20, &[192, 0, 2, i]);
        }
        let Reply::Records { addresses, .. } = parse4(&p).unwrap() else {
            panic!()
        };
        assert_eq!(addresses.len(), 64);
        p[7] += 1;
        add(&mut p, OWNER, A, 20, &[192, 168, 1, 10]);
        assert!(parse4(&p).is_err());
    }
}
