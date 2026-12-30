// SPDX-License-Identifier: GPL-2.0-or-later
//! Synthetic ARM guest copy cost, no arguments. Direct TCP is the control.
//! The two-hop case adds an adapter and a relay joined by a Unix stream.
//! No DNS, proxy negotiation, TLS or policy work is included.
#[path = "../src/offline.rs"]
mod offline;

use std::ffi::CStr;
use std::io::{Error, ErrorKind, Read, Result, Write};
use std::net::{Ipv4Addr, TcpListener, TcpStream};
use std::os::unix::net::UnixStream;
use std::sync::mpsc;
use std::thread::{self, ScopedJoinHandle};
use std::time::{Duration, Instant};

const PERIOD: Duration = Duration::from_millis(20);
const WARM: usize = 50;
const SAMPLES: usize = 4 * WARM;
const BUFFER: usize = 16 * 1024;
const TIMEOUT: Duration = Duration::from_secs(8);

fn private_loopback() -> Result<()> {
    if !cfg!(all(target_arch = "arm", target_endian = "little")) || std::env::args_os().len() != 1 {
        return Err(ErrorKind::InvalidInput.into());
    }
    // SAFETY: uname fills a writable utsname with terminated strings.
    unsafe {
        let mut info: libc::utsname = std::mem::zeroed();
        if libc::getuid() != 0
            || libc::geteuid() != 0
            || libc::uname(&mut info) != 0
            || CStr::from_ptr(info.machine.as_ptr()).to_bytes() != b"armv7l"
            || !CStr::from_ptr(info.release.as_ptr())
                .to_bytes()
                .starts_with(b"3.10.")
        {
            return Err(ErrorKind::PermissionDenied.into());
        }
    }
    offline::isolate(0, true)?;
    let routes = std::fs::read_to_string("/proc/net/route")?;
    if !(routes.is_empty() || routes.starts_with("Iface") && routes.lines().count() == 1) {
        return Err(Error::other("unexpected route in private guest"));
    }
    Ok(())
}

fn tcp() -> Result<(TcpStream, TcpStream)> {
    let listener = TcpListener::bind((Ipv4Addr::LOCALHOST, 0))?;
    let tx = TcpStream::connect(listener.local_addr()?)?;
    let (rx, peer) = listener.accept()?;
    if peer != tx.local_addr()? {
        return Err(ErrorKind::InvalidData.into());
    }
    tx.set_nodelay(true)?;
    tx.set_write_timeout(Some(TIMEOUT))?;
    rx.set_read_timeout(Some(TIMEOUT))?;
    Ok((tx, rx))
}

fn cpu() -> Result<Duration> {
    // SAFETY: clock_gettime fills one writable timespec, including on ARM.
    unsafe {
        let mut t: libc::timespec = std::mem::zeroed();
        if libc::clock_gettime(libc::CLOCK_THREAD_CPUTIME_ID, &mut t) != 0 {
            return Err(Error::last_os_error());
        }
        Ok(Duration::new(t.tv_sec as u64, t.tv_nsec as u32))
    }
}

fn eof(input: &mut impl Read) -> Result<()> {
    if input.read(&mut [0])? != 0 {
        return Err(Error::other("extra bytes"));
    }
    Ok(())
}

fn forward(mut input: impl Read, mut output: impl Write, size: usize) -> Result<Duration> {
    let mut buffer = [0u8; BUFFER];
    let mut copy = |mut left: usize| -> Result<()> {
        while left > 0 {
            let n = match input.read(&mut buffer[..left.min(BUFFER)]) {
                Ok(0) => return Err(ErrorKind::UnexpectedEof.into()),
                Ok(n) => n,
                Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                Err(e) => return Err(e),
            };
            output.write_all(&buffer[..n])?;
            left -= n;
        }
        Ok(())
    };
    copy(WARM * size)?;
    let start = cpu()?;
    copy(SAMPLES * size)?;
    let cost = cpu()? - start;
    eof(&mut input)?;
    Ok(cost)
}

fn pattern(size: usize) -> Vec<u8> {
    (0..size)
        .map(|i| (i ^ (i >> 8) ^ (i >> 16)) as u8)
        .collect()
}

fn sink(mut stream: TcpStream, size: usize, ready: mpsc::Sender<()>) -> Result<Instant> {
    let mut expected = pattern(size);
    let mut received = vec![0; size];
    let mut last = Instant::now();
    for i in 0..WARM + SAMPLES {
        stream.read_exact(&mut received)?;
        last = Instant::now();
        expected[0] = i as u8;
        if received != expected {
            return Err(Error::other("payload mismatch"));
        }
        if i + 1 == WARM {
            ready.send(()).map_err(|_| ErrorKind::BrokenPipe)?;
        }
    }
    eof(&mut stream)?;
    Ok(last)
}

fn send(mut stream: TcpStream, size: usize, ready: mpsc::Receiver<()>) -> Result<Instant> {
    let mut bytes = pattern(size);
    let mut start = Instant::now();
    for i in 0..WARM + SAMPLES {
        if i == WARM {
            // All warmup bytes must reach the sink before the measured run.
            ready
                .recv_timeout(TIMEOUT)
                .map_err(|_| ErrorKind::TimedOut)?;
            start = Instant::now();
        }
        // Submit one packet budget at the beginning of each measured
        // interval so its delivery time is part of that interval.
        let periods = if i < WARM { i + 1 } else { i - WARM };
        let deadline = start + PERIOD * periods as u32;
        if let Some(delay) = deadline.checked_duration_since(Instant::now()) {
            thread::sleep(delay);
        }
        bytes[0] = i as u8;
        stream.write_all(&bytes)?;
    }
    Ok(start)
}

fn finish<T>(handle: ScopedJoinHandle<'_, Result<T>>) -> Result<T> {
    handle.join().map_err(|_| Error::other("thread failed"))?
}

fn trial(rate: usize, via_relay: bool) -> Result<()> {
    let size = rate * 1_000_000 / 8 / WARM;
    let bytes = SAMPLES * size;
    thread::scope(|scope| {
        let (browser, first) = tcp()?;
        let (last, hops) = if via_relay {
            let (left, right) = UnixStream::pair()?;
            left.set_write_timeout(Some(TIMEOUT))?;
            right.set_read_timeout(Some(TIMEOUT))?;
            let (remote, last) = tcp()?;
            let adapter = scope.spawn(move || forward(first, left, size));
            let relay = scope.spawn(move || forward(right, remote, size));
            (last, Some((adapter, relay)))
        } else {
            (first, None)
        };
        let (ready, wait) = mpsc::channel();
        let receiver = scope.spawn(move || sink(last, size, ready));
        let start = send(browser, size, wait)?;
        let last = finish(receiver)? - start;
        let elapsed = last.max(PERIOD * SAMPLES as u32);
        let (path, adapter, relay) = match hops {
            Some((a, r)) => ("two-hop", finish(a)?, finish(r)?),
            None => ("direct", Duration::ZERO, Duration::ZERO),
        };
        // Never claim more than the offered rate. Include any spill past
        // the last interval. Count only the two forwarding threads.
        let seconds = elapsed.as_secs_f64();
        let cores = |d: Duration| d.as_secs_f64() / seconds;
        println!(
            "path={path} target_mbps={rate} bytes={bytes} last_us={} elapsed_us={} delivered_mbps={:.4} \
             adapter_cpu_us={} relay_cpu_us={} total_cpu_us={} \
             adapter_cores={:.5} relay_cores={:.5} total_cores={:.5} verified=yes",
            last.as_micros(),
            elapsed.as_micros(),
            bytes as f64 * 8.0 / seconds / 1_000_000.0,
            adapter.as_micros(),
            relay.as_micros(),
            (adapter + relay).as_micros(),
            cores(adapter),
            cores(relay),
            cores(adapter + relay),
        );
        Ok(())
    })
}

fn main() -> Result<()> {
    private_loopback()?;
    println!("private_loopback=yes routes=0 warmup_s=1 measured_s=4 period_ms=20 buffer={BUFFER}");
    for rate in [5, 15, 30] {
        trial(rate, false)?;
        trial(rate, true)?;
    }
    Ok(())
}
