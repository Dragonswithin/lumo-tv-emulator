// SPDX-License-Identifier: GPL-2.0-or-later
//! Private ARM lab. Force the TCP FIN to arrive while a slow reader still
//! has 64 KiB left. Run both copies with the real 60 s timeout.
#[path = "../src/offline.rs"]
mod offline;
#[allow(dead_code)]
#[path = "../src/network/pump.rs"]
mod pump;

use std::io::{self, ErrorKind, Read, Write};
use std::net::{Ipv4Addr, Shutdown, TcpListener, TcpStream};
use std::os::fd::{AsFd, AsRawFd};
use std::os::unix::net::UnixStream;
use std::thread;
use std::time::{Duration, Instant};

const TOTAL: usize = 4 * 1024 * 1024;
const TAIL: usize = 64 * 1024;
const CHUNK: usize = 512;
const SECONDS: u64 = 90;
const WAIT: Duration = Duration::from_secs(12);
const BUILD: &str = match option_env!("LUMO_DRAIN_BUILD") {
    Some(s) => s,
    None => "current",
};

fn require(ok: bool) -> io::Result<()> {
    ok.then_some(())
        .ok_or_else(|| ErrorKind::InvalidData.into())
}

fn setbuf(s: &impl AsRawFd, kind: i32, size: i32) -> io::Result<()> {
    // SAFETY: each option takes one integer. Only our own endpoints.
    if unsafe {
        libc::setsockopt(
            s.as_raw_fd(),
            libc::SOL_SOCKET,
            kind,
            (&raw const size).cast(),
            std::mem::size_of_val(&size) as _,
        )
    } != 0
    {
        return Err(io::Error::last_os_error());
    }
    Ok(())
}

fn checksum(bytes: &[u8]) -> u32 {
    let (mut a, mut b) = (1u32, 0u32);
    for &c in bytes {
        a = (a + c as u32) % 65521;
        b = (b + a) % 65521;
    }
    (b << 16) | a
}

fn main() -> io::Result<()> {
    require(
        cfg!(target_arch = "arm")
            && std::env::args_os().len() == 1
            && std::fs::read_to_string("/proc/sys/kernel/osrelease")?.trim() == "3.10.0",
    )?;
    offline::isolate(0, true)?;
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0))?;
    let upstream = TcpStream::connect(listener.local_addr()?)?;
    let (mut server, _) = listener.accept()?;
    server.set_write_timeout(Some(WAIT))?;
    setbuf(&upstream, libc::SO_RCVBUF, 128 * 1024)?;
    let monitor = upstream.try_clone()?;
    let (reader, downstream) = UnixStream::pair()?;
    let (front, back) = UnixStream::pair()?;
    setbuf(&downstream, libc::SO_SNDBUF, 4096)?;
    setbuf(&back, libc::SO_SNDBUF, 4096)?;
    reader.set_read_timeout(Some(WAIT))?;
    let (_guard, cancel) = UnixStream::pair()?;
    let path = pump::BrowserStream::new([
        downstream.into(),
        front.into(),
        back.into(),
        upstream.into(),
    ]);
    let payload: Vec<u8> = (0..TOTAL)
        .map(|i| ((i * 29) ^ (i >> 8) ^ (i >> 16)) as u8)
        .collect();
    let mut got = vec![0; TOTAL];
    let begin = Instant::now();
    thread::scope(|s| {
        let mut reader = reader;
        let a = s.spawn(|| path.run(0, cancel.as_fd(), Duration::from_secs(300)));
        let b = s.spawn(|| path.run(1, cancel.as_fd(), Duration::from_secs(300)));
        let data = &payload;
        let writer = s.spawn(move || {
            server.write_all(data)?;
            server.shutdown(Shutdown::Write)
        });
        let mut n = TOTAL - TAIL;
        reader.read_exact(&mut got[..n])?;
        writer.join().unwrap()?;
        // A control that never saw FIN until the reader finished would
        // give a false pass. Require POLLRDHUP before slowing down.
        let mut p = libc::pollfd {
            fd: monitor.as_raw_fd(),
            events: libc::POLLRDHUP,
            revents: 0,
        };
        // SAFETY: one poll entry with a live duplicate of our receiver.
        let ready = unsafe { libc::poll(&mut p, 1, 2000) };
        drop(monitor);
        if ready != 1 || p.revents & libc::POLLRDHUP == 0 {
            reader.shutdown(Shutdown::Both)?;
            return Err(io::Error::other("FIN was not visible before slow tail"));
        }
        let fin = begin.elapsed();
        eprintln!(
            "download build={BUILD} fin_ms={} remaining={TAIL}",
            fin.as_millis()
        );
        let pace = begin + Duration::from_secs(SECONDS);
        let slice = pace.saturating_duration_since(Instant::now()) / (TAIL / CHUNK) as u32;
        'slow: while n < TOTAL {
            let tick = pace - slice * ((TOTAL - n - CHUNK) / CHUNK) as u32;
            thread::sleep(tick.saturating_duration_since(Instant::now()));
            let end = n + CHUNK;
            while n < end {
                let count = reader.read(&mut got[n..end])?;
                if count == 0 {
                    break 'slow;
                }
                n += count;
            }
        }
        let duration = begin.elapsed();
        let _ = reader.shutdown(Shutdown::Write);
        let result_a = a.join().unwrap();
        let result_b = b.join().unwrap();
        let expected = checksum(&payload);
        let received = checksum(&got[..n]);
        eprintln!(
            "download build={BUILD} bytes={n} elapsed_ms={} sent={expected:08x} received={received:08x} frontend={result_a:?} backend={result_b:?}",
            duration.as_millis()
        );
        require(
            fin < Duration::from_secs(25)
                && duration >= Duration::from_secs(SECONDS)
                && n == TOTAL
                && received == expected
                && got == payload,
        )?;
        result_a?;
        result_b?;
        require(reader.read(&mut [0])? == 0)
    })
}
