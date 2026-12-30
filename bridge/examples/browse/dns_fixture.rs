// SPDX-License-Identifier: GPL-2.0-or-later
//! Start only after netlab::setup in the disposable ARM guest. HOME:53
//! answers the study's fixed names. TV:53 only counts unintended arrivals.
//! No external interfaces, forwarding, configured DNS or search suffixes.
//! Under .test, dual, trail, lake and many0..39 answer both families.
//! change switches its A answer to home before sending the first public
//! response. home and tv are fixed witnesses for the relay. only, silent
//! and refused give AAAA no data, silence or refusal. silent4 drops A.
//! slow drops both, mixed returns private AAAA, trunc forces TCP, misid
//! precedes the valid reply with a wrong ID, and share waits 80 ms.
//! retry* names have one lookup each. Check source, bytes and schedule
//! at the synthetic resolver, independently of the client's counters.
use crate::netlab::{HOME, HOME6, PUBLIC, PUBLIC6, TV, require};
use std::collections::{HashMap, VecDeque};
use std::fs;
use std::io::{self, ErrorKind, Read, Write};
use std::net::{IpAddr, SocketAddr, TcpListener, UdpSocket};
use std::os::fd::{AsRawFd, RawFd};
use std::os::unix::net::UnixStream;
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

#[derive(Default)]
struct Counts {
    by_name: HashMap<String, [usize; 2]>,
    total: usize,
    tcp: usize,
    other: usize,
}

pub struct Fixture {
    counts: Arc<Mutex<Counts>>,
    stop: UnixStream,
    job: Option<JoinHandle<io::Result<()>>>,
}

impl Fixture {
    /// Includes the original UDP question and a possible TCP retry.
    pub fn count(&self, name: &str, v6: bool) -> usize {
        self.counts
            .lock()
            .unwrap()
            .by_name
            .get(name)
            .map_or(0, |pair| pair[usize::from(v6)])
    }

    pub fn total(&self) -> usize {
        self.counts.lock().unwrap().total
    }

    pub fn tcp(&self) -> usize {
        self.counts.lock().unwrap().tcp
    }

    pub fn wrong_server(&self) -> usize {
        self.counts.lock().unwrap().other
    }
}

impl Drop for Fixture {
    fn drop(&mut self) {
        let _ = self.stop.shutdown(std::net::Shutdown::Write);
        if let Some(job) = self.job.take() {
            let outcome = job.join();
            if !thread::panicking() {
                outcome
                    .expect("DNS fixture thread")
                    .expect("DNS fixture I/O");
            }
        }
    }
}

pub fn private_guest() -> io::Result<()> {
    require(
        cfg!(all(target_arch = "arm", target_endian = "little"))
            && fs::read_to_string("/proc/sys/kernel/osrelease")?.trim() == "3.10.0"
            && fs::read_to_string("/proc/self/net/route")?.lines().count() <= 1,
    )?;
    let devices = fs::read_to_string("/proc/self/net/dev")?;
    let mut names = devices
        .lines()
        .skip(2)
        .map(|line| line.split(':').next().unwrap_or_default().trim());
    require(names.clone().any(|s| s == "lo") && names.all(|s| matches!(s, "lo" | "sit0")))
}

pub fn start() -> io::Result<Fixture> {
    private_guest()?;
    let udp = UdpSocket::bind((HOME, 53))?;
    let tcp = TcpListener::bind((HOME, 53))?;
    let other_udp = UdpSocket::bind((TV, 53))?;
    let other_tcp = TcpListener::bind((TV, 53))?;
    let (stop, wake) = UnixStream::pair()?;
    let counts = Arc::new(Mutex::new(Counts::default()));
    let tally = counts.clone();
    let job = thread::Builder::new()
        .stack_size(128 * 1024)
        .spawn(move || serve(wake, udp, tcp, other_udp, other_tcp, &tally))?;
    Ok(Fixture {
        counts,
        stop,
        job: Some(job),
    })
}

// The test client emits one uncompressed IN question for <label>.test.
// Keep the packet count even when an unexpected question is discarded.
fn question(q: &[u8]) -> Option<(String, bool)> {
    let len = usize::from(*q.get(12)?);
    if !(1..=63).contains(&len)
        || q.len() != 13 + len + 10
        || q[2] & 0xf8 != 0
        || q[4..12] != [0, 1, 0, 0, 0, 0, 0, 0]
        || &q[13 + len..19 + len] != b"\x04test\0"
    {
        return None;
    }
    let label = std::str::from_utf8(&q[13..13 + len]).ok()?;
    let v6 = match q[19 + len..] {
        [0, 1, 0, 1] => false,
        [0, 28, 0, 1] => true,
        _ => return None,
    };
    Some((format!("{label}.test"), v6))
}

fn answer(q: &[u8], flags: u16, address: Option<IpAddr>) -> Vec<u8> {
    let mut bytes = q.to_vec();
    bytes[2..4].copy_from_slice(&flags.to_be_bytes());
    if let Some(ip) = address {
        bytes[7] = 1;
        bytes.extend([0xc0, 12]); // Owner is the question name.
        bytes.extend_from_slice(&q[q.len() - 4..]);
        bytes.extend(12_u32.to_be_bytes());
        match ip {
            IpAddr::V4(v4) => {
                bytes.extend(4_u16.to_be_bytes());
                bytes.extend(v4.octets());
            }
            IpAddr::V6(v6) => {
                bytes.extend(16_u16.to_be_bytes());
                bytes.extend(v6.octets());
            }
        }
    }
    bytes
}

fn many(name: &str) -> bool {
    name.strip_prefix("many")
        .and_then(|s| s.strip_suffix(".test"))
        .is_some_and(|s| matches!(s.as_bytes(), [b'0'..=b'9'] | [b'1'..=b'3', b'0'..=b'9']))
}

enum Response {
    Now(Vec<u8>),
    Delayed { data: Vec<u8>, duplicate: bool },
    MismatchThenGood(Vec<u8>, Vec<u8>),
}

fn respond(q: &[u8], tcp: bool, counts: &Mutex<Counts>) -> Option<Response> {
    counts.lock().unwrap().total += 1;
    let (name, v6) = question(q)?;
    // Commit the new answer here, before serve can send the first reply.
    // The relay cannot have received that reply or started its dial yet.
    let attempt = {
        let mut counts = counts.lock().unwrap();
        let n = &mut counts.by_name.entry(name.clone()).or_default()[usize::from(v6)];
        *n += 1;
        *n
    };
    let good = || answer(q, 0x8180, Some(if v6 { PUBLIC6 } else { PUBLIC }));
    match (name.as_str(), v6) {
        ("change.test", false) if attempt == 1 => Some(Response::Now(good())),
        ("change.test" | "home.test", false) => Some(Response::Now(answer(q, 0x8180, Some(HOME)))),
        ("tv.test", false) => Some(Response::Now(answer(q, 0x8180, Some(TV)))),
        ("slow.test", _) | ("silent.test", true) | ("silent4.test", false) => None,
        ("only.test", true) | ("empty.test", true) => Some(Response::Now(answer(q, 0x8180, None))),
        ("empty.test", false) | ("cancel.test", _) => None,
        ("refused.test", true) => Some(Response::Now(answer(q, 0x8185, None))),
        ("mixed.test", true) => Some(Response::Now(answer(q, 0x8180, Some(HOME6)))),
        ("trunc.test" | "retrytcp.test", _) if !tcp => Some(Response::Now(answer(q, 0x8380, None))),
        ("retryall.test", _) => None,
        ("retrydual.test", false) => Some(Response::Delayed {
            data: good(),
            duplicate: true,
        }),
        ("retry1.test" | "retrydual.test", _) if attempt == 1 => None,
        ("retry2.test" | "retryalias.test" | "retryend.test", _) if attempt < 3 => None,
        ("retryalias.test", _) => {
            let mut reply = answer(q, 0x8180, None);
            reply[7] = 1;
            reply.extend(b"\xc0\x0c\0\x05\0\x01\0\0\0\x0c\0\x0f\x08retryend\x04test\0");
            Some(Response::Now(reply))
        }
        (
            "retry1.test" | "retry2.test" | "retrydual.test" | "retryend.test" | "retrytcp.test",
            _,
        ) => Some(Response::Now(good())),
        ("share.test" | "remain.test", _) => Some(Response::Delayed {
            data: good(),
            duplicate: false,
        }),
        ("misid.test", _) => {
            // The same fixture socket gives its own client a mismatched
            // private answer followed by the correct public one.
            let mut wrong = answer(q, 0x8180, Some(if v6 { HOME6 } else { HOME }));
            wrong[1] ^= 1;
            Some(Response::MismatchThenGood(wrong, good()))
        }
        (
            "dual.test" | "only.test" | "silent.test" | "silent4.test" | "refused.test"
            | "mixed.test" | "trunc.test" | "trail.test" | "lake.test" | "public.test",
            _,
        ) => Some(Response::Now(good())),
        (name, _) if many(name) => Some(Response::Now(good())),
        _ => None,
    }
}

fn tcp_reply(listener: &TcpListener, counts: &Mutex<Counts>) -> io::Result<()> {
    let (mut conn, _) = listener.accept()?;
    counts.lock().unwrap().tcp += 1;
    let timeout = Some(Duration::from_millis(300));
    conn.set_read_timeout(timeout)?;
    conn.set_write_timeout(timeout)?;
    let mut size = [0; 2];
    conn.read_exact(&mut size)?;
    let mut packet = [0; 512];
    let len = usize::from(u16::from_be_bytes(size));
    require(len <= packet.len())?;
    conn.read_exact(&mut packet[..len])?;
    if question(&packet[..len]).is_some_and(|(name, _)| name == "retrytcp.test") {
        // Hold the TCP response across the first UDP retry time.
        conn.set_read_timeout(Some(Duration::from_millis(500)))?;
        require(
            matches!(conn.peek(&mut [0]), Err(e) if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut)),
        )?;
    }
    if let Some(Response::Now(reply)) = respond(&packet[..len], true, counts) {
        conn.write_all(&(reply.len() as u16).to_be_bytes())?;
        conn.write_all(&reply)?;
    }
    Ok(())
}

fn read_event(fd: RawFd) -> libc::pollfd {
    libc::pollfd {
        fd,
        events: libc::POLLIN,
        revents: 0,
    }
}

fn serve(
    stop: UnixStream,
    udp: UdpSocket,
    tcp: TcpListener,
    other_udp: UdpSocket,
    other_tcp: TcpListener,
    counts: &Mutex<Counts>,
) -> io::Result<()> {
    let mut sockets = [
        read_event(stop.as_raw_fd()),
        read_event(udp.as_raw_fd()),
        read_event(tcp.as_raw_fd()),
        read_event(other_udp.as_raw_fd()),
        read_event(other_tcp.as_raw_fd()),
    ];
    let mut delayed: VecDeque<(Instant, SocketAddr, Vec<u8>)> = VecDeque::new();
    let mut probes = HashMap::new();
    let mut buf = [0; 512];
    loop {
        while delayed.front().is_some_and(|e| e.0 <= Instant::now()) {
            let (_, peer, bytes) = delayed.pop_front().unwrap();
            udp.send_to(&bytes, peer)?;
        }
        let wait = delayed.front().map_or(-1, |e| {
            e.0.saturating_duration_since(Instant::now())
                .as_nanos()
                .div_ceil(1_000_000) as i32
        });
        // SAFETY: the five sockets live for this thread's entire run.
        if unsafe { libc::poll(sockets.as_mut_ptr(), sockets.len() as _, wait) } < 0 {
            let err = io::Error::last_os_error();
            if err.kind() == ErrorKind::Interrupted {
                continue;
            }
            return Err(err);
        }
        if sockets[0].revents != 0 {
            return Ok(());
        }
        if sockets[1].revents != 0 {
            let (n, peer) = udp.recv_from(&mut buf)?;
            if let Some(key) = question(&buf[..n])
                && key.0.starts_with("retry")
            {
                let (first, source, wire, sent) = probes
                    .entry(key)
                    .or_insert_with(|| (Instant::now(), peer, buf[..n].to_vec(), 0_usize));
                require(*source == peer && wire.as_slice() == &buf[..n] && *sent < 3)?;
                let target = [0, 400, 1200][*sent];
                require(first.elapsed().as_millis().abs_diff(target) < 150)?;
                *sent += 1;
            }
            match respond(&buf[..n], false, counts) {
                Some(Response::Now(data)) => {
                    udp.send_to(&data, peer)?;
                }
                Some(Response::Delayed { data, duplicate }) => {
                    if duplicate {
                        udp.send_to(&data, peer)?;
                    }
                    require(delayed.len() < 128)?;
                    delayed.push_back((Instant::now() + Duration::from_millis(80), peer, data));
                }
                Some(Response::MismatchThenGood(wrong, right)) => {
                    udp.send_to(&wrong, peer)?;
                    udp.send_to(&right, peer)?;
                }
                None => (),
            }
        }
        if sockets[2].revents != 0 {
            tcp_reply(&tcp, counts)?;
        }
        if sockets[3].revents != 0 {
            other_udp.recv_from(&mut buf)?;
            counts.lock().unwrap().other += 1;
        }
        if sockets[4].revents != 0 {
            drop(other_tcp.accept()?);
            counts.lock().unwrap().other += 1;
        }
    }
}
