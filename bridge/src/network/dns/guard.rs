// SPDX-License-Identifier: GPL-2.0-or-later
//! One guard thread per grant. The relay already queues DNS in FIFO
//! order. Its two tickets each own one channel until reply or cancel.
use super::{Answer, Grant, LIMIT, Pinned, valid_name, wire, worker};
use std::collections::VecDeque;
use std::io::{self, ErrorKind};
use std::os::fd::{AsRawFd, OwnedFd};
use std::os::unix::net::UnixStream;
use std::process::Child;
use std::sync::{
    Arc,
    atomic::{AtomicUsize, Ordering},
};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

const CAPACITY: usize = 128;
type Id = [u8; 4];

// The isolated browser fixture runs one grant per process. Only count
// its own DNS children. Server, relay and firewall helpers are excluded.
#[cfg(feature = "dns-fixture")]
static PEAK: AtomicUsize = AtomicUsize::new(0);
#[cfg(feature = "dns-fixture")]
static REAPED: AtomicUsize = AtomicUsize::new(0);
#[cfg(feature = "dns-fixture")]
static RSS: AtomicUsize = AtomicUsize::new(0);
#[cfg(feature = "dns-fixture")]
pub fn fixture_usage() -> (usize, usize, usize) {
    (
        PEAK.load(Ordering::Relaxed),
        REAPED.load(Ordering::Relaxed),
        RSS.load(Ordering::Relaxed),
    )
}

#[derive(Default)]
struct Cache(VecDeque<(String, Instant, Answer)>);

impl Cache {
    fn get(&mut self, name: &str, now: Instant) -> Option<&Answer> {
        self.0.retain(|(_, expires, _)| *expires > now);
        self.0
            .iter()
            .find(|(key, _, _)| key == name)
            .map(|(_, _, answer)| answer)
    }

    fn put(&mut self, name: String, answer: Answer, now: Instant) {
        // A surviving single family is usable now. A failed sibling must
        // get another chance the next time the name is requested.
        if !answer.complete || answer.addresses.is_empty() {
            return;
        }
        let lifetime = Duration::from_secs(u64::from(answer.ttl.clamp(5, 60)));
        self.0
            .retain(|(key, expires, _)| *expires > now && key != &name);
        if self.0.len() == CAPACITY {
            self.0.pop_front();
        }
        self.0.push_back((name, now + lifetime, answer));
    }
}

// A killed child must have been reaped before the slot is reused, even
// when both requesters cancel or the grant disappears during a lookup.
struct Lookup {
    child: Child,
    fd: OwnedFd,
    name: String,
    until: Instant,
    pending: [Option<Id>; 2],
    ready: bool,
}

impl Drop for Lookup {
    fn drop(&mut self) {
        let _ = self.child.kill();
        #[cfg(feature = "dns-fixture")]
        {
            // SAFETY: this is our own direct child, with no other waiter.
            // On success Child::drop does not signal or wait a second time.
            let mut usage = std::mem::MaybeUninit::<libc::rusage>::uninit();
            let pid = self.child.id() as libc::pid_t;
            if unsafe { libc::wait4(pid, std::ptr::null_mut(), 0, usage.as_mut_ptr()) } == pid {
                REAPED.fetch_add(1, Ordering::Relaxed);
                RSS.fetch_max(
                    unsafe { usage.assume_init().ru_maxrss } as usize,
                    Ordering::Relaxed,
                );
                return;
            }
        }
        let _ = self.child.wait();
    }
}

pub struct Guard {
    stop: UnixStream,
    thread: Option<JoinHandle<()>>,
    launched: Arc<AtomicUsize>,
}

impl Guard {
    pub fn start(pin: Pinned, grant: &Grant) -> io::Result<(Self, [OwnedFd; 2])> {
        if !grant.valid() {
            return Err(ErrorKind::PermissionDenied.into());
        }
        let [a, first] = wire::pair()?;
        let [b, second] = wire::pair()?;
        let (stop, wake) = UnixStream::pair()?;
        let launched = Arc::new(AtomicUsize::new(0));
        let mut service = Service {
            pin,
            grant: grant.clone(),
            channels: [a, b],
            launched: launched.clone(),
            cache: Cache::default(),
            jobs: Vec::with_capacity(2),
        };
        let thread = thread::Builder::new()
            .stack_size(128 * 1024)
            .spawn(move || {
                // A broken or malformed channel closes both endpoints.
                let _ = service.run(wake);
            })?;
        Ok((
            Self {
                stop,
                thread: Some(thread),
                launched,
            },
            [first, second],
        ))
    }

    pub fn launched(&self) -> usize {
        self.launched.load(Ordering::Relaxed)
    }
}

impl Drop for Guard {
    fn drop(&mut self) {
        let _ = self.stop.shutdown(std::net::Shutdown::Write);
        if let Some(thread) = self.thread.take() {
            let _ = thread.join();
        }
    }
}

struct Service {
    pin: Pinned,
    grant: Grant,
    channels: [OwnedFd; 2],
    launched: Arc<AtomicUsize>,
    cache: Cache,
    jobs: Vec<Lookup>,
}

fn respond(channel: &OwnedFd, id: Id, answer: Option<&Answer>) -> io::Result<()> {
    let mut packet = id.to_vec();
    if let Some(answer) = answer {
        packet.extend(wire::encode(answer));
    }
    wire::send(channel, &packet)
}

impl Service {
    fn receive(&mut self, slot: usize) -> io::Result<()> {
        let data = wire::read(&self.channels[slot])?;
        let (id, raw) = data
            .split_first_chunk::<4>()
            .ok_or(ErrorKind::InvalidData)?;
        if raw.is_empty() {
            // A late cancellation is harmless. The other channel may
            // still be waiting for exactly the same answer.
            self.jobs.retain_mut(|job| {
                if job.pending[slot] == Some(*id) {
                    job.pending[slot] = None;
                }
                job.pending != [None, None]
            });
            return Ok(());
        }
        if self.jobs.iter().any(|job| job.pending[slot].is_some()) {
            return Err(ErrorKind::InvalidData.into());
        }
        let name = std::str::from_utf8(raw)
            .ok()
            .filter(|s| valid_name(s))
            .ok_or(ErrorKind::InvalidData)?
            .to_ascii_lowercase();
        // A second ticket may have become invalid while spawning the
        // first worker. Apply the same gate to hits and shared lookups.
        if !self.grant.valid() {
            return Err(ErrorKind::PermissionDenied.into());
        }
        let now = Instant::now();
        if let Some(hit) = self.cache.get(&name, now) {
            self.pin.routes.choose(&hit.addresses, self.grant.home)?;
            return respond(&self.channels[slot], *id, Some(hit));
        }
        if let Some(job) = self.jobs.iter_mut().find(|job| job.name == name) {
            job.pending[slot] = Some(*id);
            return Ok(());
        }
        let Ok((child, fd)) = worker::spawn(&self.pin, &name) else {
            return respond(&self.channels[slot], *id, None);
        };
        self.launched.fetch_add(1, Ordering::Relaxed);
        #[cfg(feature = "dns-fixture")]
        PEAK.fetch_max(self.jobs.len() + 1, Ordering::Relaxed);
        let mut pending = [None, None];
        pending[slot] = Some(*id);
        self.jobs.push(Lookup {
            child,
            fd,
            name,
            until: now + LIMIT,
            pending,
            ready: false,
        });
        Ok(())
    }

    fn finish(&mut self, job: Lookup) -> io::Result<()> {
        let now = Instant::now();
        let answer = if job.ready && now < job.until {
            // Only a bounded list of binary addresses can cross back.
            // Include all returned addresses in the policy check here
            // and let the relay check them again at connect time.
            wire::read(&job.fd)
                .and_then(|buf| wire::answer(&buf))
                .ok()
                .filter(|a| {
                    self.pin
                        .routes
                        .choose(&a.addresses, self.grant.home)
                        .is_ok()
                })
        } else {
            None
        };
        let pending = job.pending;
        let name = job.name.clone();
        drop(job);
        if !self.grant.valid() {
            return Err(ErrorKind::PermissionDenied.into());
        }
        for (fd, id) in self.channels.iter().zip(pending) {
            if let Some(id) = id {
                respond(fd, id, answer.as_ref())?;
            }
        }
        if let Some(answer) = answer {
            self.cache.put(name, answer, now);
        }
        Ok(())
    }

    fn run(&mut self, wake: UnixStream) -> io::Result<()> {
        let watch = |fd| libc::pollfd {
            fd,
            events: libc::POLLIN,
            revents: 0,
        };
        loop {
            let mut p = [
                watch(wake.as_raw_fd()),
                watch(self.grant.cancellation().as_raw_fd()),
                watch(self.channels[0].as_raw_fd()),
                watch(self.channels[1].as_raw_fd()),
                watch(-1),
                watch(-1),
            ];
            for (entry, job) in p[4..].iter_mut().zip(&self.jobs) {
                entry.fd = job.fd.as_raw_fd();
            }
            let timeout = self.jobs.iter().map(|j| j.until).min().map_or(-1, |end| {
                end.saturating_duration_since(Instant::now())
                    .as_nanos()
                    .div_ceil(1_000_000) as i32
            });
            // SAFETY: all enabled descriptors are owned throughout poll.
            if unsafe { libc::poll(p.as_mut_ptr(), p.len() as _, timeout) } < 0 {
                let error = io::Error::last_os_error();
                if error.kind() == ErrorKind::Interrupted {
                    continue;
                }
                return Err(error);
            }
            if p[0].revents != 0 || p[1].revents != 0 {
                return Ok(());
            }
            // Bind readiness to the original jobs before a cancel can
            // remove a job and the kernel can reuse its fd number.
            for (job, event) in self.jobs.iter_mut().zip(&p[4..]) {
                job.ready = event.revents != 0;
            }
            for (slot, event) in p[2..4].iter().enumerate() {
                if event.revents != 0 {
                    if event.revents != libc::POLLIN {
                        return Ok(());
                    }
                    self.receive(slot)?;
                }
            }
            while let Some(i) = self
                .jobs
                .iter()
                .position(|job| job.ready || Instant::now() >= job.until)
            {
                let job = self.jobs.swap_remove(i);
                self.finish(job)?;
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::network::{Client, Consent, Dialog, address::Routes};
    use std::net::IpAddr;

    fn answer(ttl: u32) -> Answer {
        Answer {
            addresses: vec![IpAddr::from([11, 1, 2, 3])],
            ttl,
            complete: true,
        }
    }

    #[test]
    fn monotonic_expiry_tracks_ttl_with_both_limits() {
        let start = Instant::now();
        let mut cache = Cache::default();
        for (ttl, limit) in [(0, 5), (12, 12), (u32::MAX, 60)] {
            cache.put("host.test".into(), answer(ttl), start);
            let end = start + Duration::from_secs(limit);
            assert!(
                cache
                    .get("host.test", end - Duration::from_nanos(1))
                    .is_some()
            );
            assert!(cache.get("host.test", end).is_none());
        }
    }

    #[test]
    fn only_positive_complete_answers_occupy_the_128_slots() {
        let now = Instant::now();
        let mut cache = Cache::default();
        cache.put(
            "partial.test".into(),
            Answer {
                complete: false,
                ..answer(20)
            },
            now,
        );
        cache.put(
            "empty.test".into(),
            Answer {
                addresses: Vec::new(),
                ..answer(20)
            },
            now,
        );
        assert!(cache.0.is_empty());
        for i in 0..=128 {
            cache.put(format!("name{i}.test"), answer(20), now);
        }
        assert!(cache.get("name0.test", now).is_none());
        for i in 1..=128 {
            assert!(cache.get(&format!("name{i}.test"), now).is_some());
        }
    }

    #[test]
    fn revoking_the_grant_wakes_an_idle_guard_and_closes_both_tickets() {
        let tv = IpAddr::from([192, 168, 1, 9]);
        let routes = Routes::new(&[tv], &[(tv, 24)], [true, false]).unwrap();
        let pin = Pinned::new(&routes, IpAddr::from([192, 168, 1, 1])).unwrap();
        let mut consent = Consent::default();
        consent.dialog(Dialog::FirstUse, b"A\0").unwrap();
        let grant = consent.grant(Client::Browser).unwrap();
        let (guard, endpoints) = Guard::start(pin.clone(), &grant).unwrap();
        consent.invalidate();
        assert!(Guard::start(pin, &grant).is_err());
        for channel in &endpoints {
            let mut event = libc::pollfd {
                fd: channel.as_raw_fd(),
                events: libc::POLLIN,
                revents: 0,
            };
            // SAFETY: channel stays open for the entire call.
            assert_eq!(unsafe { libc::poll(&mut event, 1, 1000) }, 1);
            assert_ne!(event.revents & libc::POLLHUP, 0);
        }
        assert_eq!(guard.launched(), 0);
    }
}
