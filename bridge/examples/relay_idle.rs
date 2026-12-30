// SPDX-License-Identifier: GPL-2.0-or-later
//! Private ARM guest only. Both browser hops use anonymous Unix streams.
#[allow(dead_code)]
#[path = "../src/network/pump.rs"]
mod pump;

use std::ffi::CStr;
use std::io::{Error, ErrorKind, Read, Result, Write};
use std::os::fd::AsFd;
use std::os::unix::net::UnixStream;
use std::thread;
use std::time::{Duration, Instant};

const STREAMS: usize = 60;
const IDLE: Option<Duration> = Some(Duration::from_secs(300));

// /proc reports whole ticks, which can hide small changes across 120 threads.
fn cpu() -> Result<Duration> {
    // SAFETY: clock_gettime fills one writable timespec.
    unsafe {
        let mut t: libc::timespec = std::mem::zeroed();
        if libc::clock_gettime(libc::CLOCK_PROCESS_CPUTIME_ID, &mut t) != 0 {
            return Err(Error::last_os_error());
        }
        Ok(Duration::new(t.tv_sec as u64, t.tv_nsec as u32))
    }
}

// A complete round trip on every path ensures both pumps are live and
// neither has bytes left to forward when the measurement starts.
fn barrier(ends: &mut [(UnixStream, UnixStream)]) -> Result<()> {
    for (i, (a, b)) in ends.iter_mut().enumerate() {
        let mut byte = [0];
        a.write_all(&[i as u8])?;
        b.read_exact(&mut byte)?;
        b.write_all(&byte)?;
        a.read_exact(&mut byte)?;
        if byte != [i as u8] {
            return Err(ErrorKind::InvalidData.into());
        }
    }
    Ok(())
}

fn main() -> Result<()> {
    // SAFETY: uname fills a writable utsname with terminated strings.
    let guest = unsafe {
        let mut info: libc::utsname = std::mem::zeroed();
        cfg!(all(target_arch = "arm", target_endian = "little"))
            && libc::uname(&mut info) == 0
            && CStr::from_ptr(info.machine.as_ptr()).to_bytes() == b"armv7l"
            && CStr::from_ptr(info.release.as_ptr()).to_bytes() == b"3.10.0"
    };
    if !guest || std::env::args_os().len() != 1 || !std::path::Path::new("/data/busybox").is_file()
    {
        return Err(ErrorKind::PermissionDenied.into());
    }
    let (_grant, signal) = UnixStream::pair()?;
    let cancel = signal.as_fd();
    thread::scope(|scope| {
        let mut ends = Vec::new();
        let mut workers = Vec::new();
        for _ in 0..STREAMS {
            let (browser, adapter) = UnixStream::pair()?;
            let (tx, rx) = UnixStream::pair()?;
            let (relay, server) = UnixStream::pair()?;
            for end in [&browser, &server] {
                end.set_read_timeout(Some(Duration::from_secs(5)))?;
            }
            for (left, right) in [(adapter, tx), (rx, relay)] {
                workers.push(scope.spawn(move || pump::pump(left, right, cancel, IDLE)));
            }
            ends.push((browser, server));
        }
        barrier(&mut ends)?;
        thread::sleep(Duration::from_secs(1));
        let wall = Instant::now();
        let start = cpu()?;
        thread::sleep(Duration::from_secs(10));
        let cost = cpu()? - start;
        let elapsed = wall.elapsed();
        barrier(&mut ends)?;
        drop(ends);
        for worker in workers {
            worker.join().map_err(|_| Error::other("pump panicked"))??;
        }
        println!(
            "streams={STREAMS} pumps={} elapsed_ns={} process_cpu_ns={} core_percent={:.6}",
            2 * STREAMS,
            elapsed.as_nanos(),
            cost.as_nanos(),
            100.0 * cost.as_secs_f64() / elapsed.as_secs_f64()
        );
        Ok(())
    })
}
