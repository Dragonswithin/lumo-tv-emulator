// SPDX-License-Identifier: GPL-2.0-or-later
//! Admission decisions for the visible tab. Quantities are bytes except
//! for the WebKit hint. The session's browser group stays at 256 MiB.
use crate::session::{MIB, PRESSURE_MIB, TAB_SIZE};
use std::time::{Duration, Instant};

const MAX: u64 = 256 * MIB;
const STEP: u64 = 16 * MIB;
const RESERVE: u64 = PRESSURE_MIB as u64 * MIB;

pub(super) fn available() -> Option<u64> {
    memfree(&std::fs::read_to_string("/proc/meminfo").ok()?)
}

// The watcher enforces this deadline even if Qt has stopped reading.
// Wake the broker one step before it. At the normal allocation rate that
// leaves time to retire another tab and to ask WebKit for a cache purge.
#[derive(Debug)]
pub(super) struct Budget {
    pub cap: u64,
    pub adaptive: bool,
    pub pending: bool,
    pub trimmed: bool,
    since: Option<Instant>,
}

impl Budget {
    pub fn new(cap: u64, adaptive: bool) -> Self {
        Self {
            cap,
            adaptive,
            pending: false,
            trimmed: false,
            since: None,
        }
    }

    pub fn should_stop(&mut self, rss: u64, free: Option<u64>, now: Instant) -> bool {
        let stop = threshold(self.cap);
        if !self.adaptive {
            return rss >= stop;
        }
        let low = free.is_none_or(|f| f < RESERVE + STEP);
        self.pending = low || rss >= stop - STEP;
        if !self.pending {
            self.trimmed = false;
        }
        if rss < stop && free.is_some_and(|f| f >= RESERVE) {
            self.since = None;
            return false;
        }
        // A continuing rise can consume the remaining headroom faster
        // than the grace interval. The kernel enforces the hard ceiling.
        rss >= stop + STEP
            || now.duration_since(*self.since.get_or_insert(now)) >= Duration::from_millis(1250)
    }
}

/// Linux 3.10 reports MemFree in KiB. Never pledge reclaim of file cache.
pub(super) fn memfree(text: &str) -> Option<u64> {
    let mut rows = text
        .lines()
        .filter_map(|line| line.strip_prefix("MemFree:"));
    let mut words = rows.next()?.split_ascii_whitespace();
    let value = words.next()?;
    if !value.bytes().all(|b| b.is_ascii_digit())
        || words.next()? != "kB"
        || words.next().is_some()
        || rows.next().is_some()
    {
        return None;
    }
    value.parse::<u64>().ok()?.checked_mul(1024)
}

/// WebKit receives a startup hint. Only the guard changes the hard limit.
pub(super) fn hint_mib(free: Option<u64>, eligible: bool) -> u32 {
    let hint = if eligible && free.is_some_and(|n| n >= RESERVE + MAX) {
        MAX
    } else {
        TAB_SIZE
    };
    (hint / MIB) as u32
}

/// Cover both reservations before launching another 128 MiB worker.
/// The caller reads sibling usage first, then MemFree.
pub(super) fn admit(free: Option<u64>, unspent: u64) -> bool {
    free.is_some_and(|n| n.saturating_sub(unspent) >= RESERVE + TAB_SIZE)
}

/// Keep 32 MiB for charges absent from 3.10's RSS and for sample latency.
/// The fixed burst control must still trip the kernel below 96 MiB.
pub(super) fn threshold(cap: u64) -> u64 {
    cap.max(TAB_SIZE) - 32 * MIB
}

fn expandable(cap: u64) -> bool {
    (TAB_SIZE..MAX).contains(&cap) && cap.is_multiple_of(STEP)
}

/// Start retiring a background tab one step before the sampled stop.
pub(super) fn wants_growth(cap: u64, anon: u64) -> bool {
    expandable(cap) && anon >= threshold(cap) - STEP
}

/// Sample charge first and MemFree last, after retiring any sibling.
/// The existing limit may still have unused room. Cover it as well as
/// the new step and leave at least the TV reserve outside that promise.
pub(super) fn next(
    cap: u64,
    charge: u64,
    free: Option<u64>,
    visible_and_alone: bool,
) -> Option<u64> {
    if !visible_and_alone || !expandable(cap) {
        return None;
    }
    let unused = cap.saturating_sub(charge);
    (free? >= RESERVE + unused + STEP).then_some(cap + STEP)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn use_only_unambiguous_memfree() {
        let text = "MemFree:        272384 kB\nCached: 90112 kB\nBuffers: 4096 kB\n";
        assert_eq!(memfree(text), Some(266 * MIB));
        for text in [
            "MemAvailable: 999999 kB",
            "MemFree: 300 MB",
            "MemFree: 999999",
            "MemFree: 999999 kB extra",
            "MemFree: -2 kB",
            "MemFree: 18446744073709551615 kB",
            "MemFree: 999999 kB\nMemFree: 123 kB",
        ] {
            assert_eq!(memfree(text), None);
        }
    }

    #[test]
    fn hint_requires_the_entire_maximum_at_launch() {
        let enough = 506 * MIB;
        assert_eq!(hint_mib(Some(enough), true), 256);
        assert_eq!(hint_mib(Some(enough - 1024), true), 128);
        assert_eq!(hint_mib(Some(enough), false), 128);
        assert_eq!(hint_mib(None, true), 128);
    }

    #[test]
    fn first_and_second_tab_cover_outstanding_reservations() {
        assert!(!admit(None, 0));
        assert!(!admit(Some(300 * MIB), 0));
        assert!(admit(Some(378 * MIB), 0));
        assert!(!admit(Some(410 * MIB - 1024), 32 * MIB));
        assert!(admit(Some(410 * MIB), 32 * MIB));
        assert!(!admit(Some(810 * MIB), u64::MAX));
    }

    #[test]
    fn charge_cannot_spend_the_reserve_twice() {
        let cap = 128 * MIB;
        for charged_mib in [0, 80, 112, 128, 129] {
            let charge = charged_mib * MIB;
            let floor = (266 + 128 - charged_mib.min(128)) * MIB;
            assert_eq!(next(cap, charge, Some(floor), true), Some(144 * MIB));
            assert_eq!(next(cap, charge, Some(floor - 1024), true), None);
        }
        assert_eq!(next(cap, cap, None, true), None);
        assert_eq!(next(cap, cap, Some(810 * MIB), false), None);
    }

    #[test]
    fn visible_runaway_reaches_a_finite_stop_and_burst_stays_fixed() {
        let enough = Some(810 * MIB);
        let mut cap = 128 * MIB;
        for step in 0..8 {
            let target = (80 + step * 16) * MIB;
            assert!(!wants_growth(cap, target - 1));
            assert!(wants_growth(cap, target));
            assert_eq!(threshold(cap), target + 16 * MIB);
            cap = next(cap, target, enough, true).unwrap();
        }
        assert_eq!(cap, 256 * MIB);
        assert_eq!(threshold(cap), 224 * MIB);
        assert_eq!(threshold(80 * MIB), 96 * MIB);
        for fixed in [cap, 80 * MIB, 129 * MIB] {
            assert!(!wants_growth(fixed, fixed));
            assert_eq!(next(fixed, fixed, enough, true), None);
        }
    }

    #[test]
    fn relief_can_recover_but_not_restart_the_deadline_on_every_poll() {
        let t = Instant::now();
        let mut b = Budget::new(TAB_SIZE, true);
        let free = Some(600 * MIB);
        assert!(!b.should_stop(80 * MIB, free, t) && b.pending);
        assert!(!b.should_stop(97 * MIB, free, t));
        b.trimmed = true;
        assert!(!b.should_stop(70 * MIB, free, t + Duration::from_secs(1)));
        assert!(!b.pending && !b.trimmed);
        let again = t + Duration::from_secs(2);
        assert!(!b.should_stop(97 * MIB, free, again));
        assert!(b.should_stop(98 * MIB, free, again + Duration::from_millis(1250)));
        assert!(!b.should_stop(75 * MIB, free, again + Duration::from_secs(2)));
        assert!(b.should_stop(112 * MIB, free, again + Duration::from_secs(2)));
    }

    #[test]
    fn unrelated_memory_pressure_wakes_the_guard_without_a_large_tab() {
        let t = Instant::now();
        let mut b = Budget::new(TAB_SIZE, true);
        assert!(!b.should_stop(40 * MIB, Some(265 * MIB), t) && b.pending);
        assert!(!b.should_stop(40 * MIB, Some(249 * MIB), t));
        assert!(b.should_stop(40 * MIB, Some(249 * MIB), t + Duration::from_secs(2)));
    }
}
