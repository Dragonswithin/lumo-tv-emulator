// SPDX-License-Identifier: GPL-2.0-or-later
//! Conservative headroom for Linux 3.10. All public quantities are bytes.
use std::collections::BTreeSet;
use std::fs;

#[derive(Clone, Copy, Debug)]
pub struct Sample {
    pub free: u64,
    pub available: u64,
}

pub(crate) fn available() -> Option<u64> {
    let s = sample()?;
    debug_assert!(s.available >= s.free);
    Some(s.available)
}

pub fn sample() -> Option<Sample> {
    // SAFETY: sysconf takes a constant selector and no pointers.
    let page = unsafe { libc::sysconf(libc::_SC_PAGESIZE) };
    let low = fs::read_to_string("/proc/zoneinfo")
        .ok()
        .and_then(|zones| zone_low(&zones, page.try_into().ok()?));
    // Read the volatile free counter last. A missing watermark loses all credit.
    estimate(&fs::read_to_string("/proc/meminfo").ok()?, low)
}

fn decimal(value: &str) -> Option<u64> {
    if !value.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    value.parse().ok()
}

fn bytes(text: &str, key: &str) -> Option<u64> {
    let mut rows = text
        .lines()
        .filter(|line| line.trim_ascii_start().split([':', ' ', '\t']).next() == Some(key));
    let mut words = rows
        .next()?
        .strip_prefix(key)?
        .strip_prefix(':')?
        .split_ascii_whitespace();
    let kib = decimal(words.next()?)?;
    if words.next()? != "kB" || words.next().is_some() || rows.next().is_some() {
        return None;
    }
    kib.checked_mul(1024)
}

// Each Node/zone pair must contribute exactly one low watermark, even if zero.
fn zone_low(text: &str, page: u64) -> Option<u64> {
    if page < 1024 || !page.is_power_of_two() {
        return None;
    }
    let mut zones = BTreeSet::new();
    let mut pending = false;
    let mut pages = 0u64;
    for line in text.lines() {
        let mut words = line.split_ascii_whitespace();
        match words.next() {
            Some("Node") => {
                let node = decimal(words.next()?.strip_suffix(',')?)?;
                if pending || words.next()? != "zone" || !zones.insert((node, words.next()?)) {
                    return None;
                }
                pending = true;
            }
            Some("low") if pending => {
                pages = pages.checked_add(decimal(words.next()?)?)?;
                pending = false;
            }
            Some("low") => return None,
            _ => continue,
        }
        if words.next().is_some() {
            return None;
        }
    }
    if pending || zones.is_empty() {
        return None;
    }
    pages.checked_mul(page)
}

fn with_cache(text: &str, free: u64, low: u64) -> Option<u64> {
    // 3.10 puts tmpfs and shmem on the anonymous lists. Pinned decoder
    // buffers and unevictable pages add no file-LRU credit. Ignore slab,
    // Buffers and Cached. Reclaiming dirty pages could stall on storage
    // and reclaiming mappings could immediately fault them back in.
    // Discount even the remainder by half for recent use and reserve each
    // zone's low watermark. Overlap in deductions costs only headroom.
    let file = bytes(text, "Active(file)")?.checked_add(bytes(text, "Inactive(file)")?)?;
    if free.checked_add(file)? > bytes(text, "MemTotal")? {
        return None;
    }
    let clean = file
        .checked_sub(bytes(text, "Dirty")?)?
        .checked_sub(bytes(text, "Writeback")?)?
        .checked_sub(bytes(text, "Mapped")?)?;
    free.checked_add((clean / 2).saturating_sub(low))
}

fn estimate(text: &str, low: Option<u64>) -> Option<Sample> {
    let free = bytes(text, "MemFree")?;
    let available = low.and_then(|n| with_cache(text, free, n)).unwrap_or(free);
    Some(Sample { free, available })
}

#[cfg(test)]
mod tests {
    use super::*;

    const MEM: &str = "MemTotal: 32768 kB\nMemFree: 4096 kB\nActive(file): 8192 kB\n\
        Inactive(file): 4096 kB\nDirty: 512 kB\nWriteback: 256 kB\nMapped: 1280 kB\n\
        Cached: 20000 kB\nBuffers: 3000 kB\nShmem: 6000 kB\nSReclaimable: 256 kB\n";
    const ZONES: &str = "Node 0, zone      DMA\n  pages free 1024\n        low 3\n\
        Node 0, zone   Normal\n  low 7\n  high 9\nNode 1, zone   Normal\n  low 6\n";

    #[test]
    fn use_only_unambiguous_memfree() {
        let text = "MemFree:        272384 kB\nCached: 90112 kB\nBuffers: 4096 kB\n";
        assert_eq!(estimate(text, None).unwrap().free, 266 * 1024 * 1024);
        for text in [
            "MemAvailable: 999999 kB",
            "MemFree: 300 MB",
            "MemFree: 999999",
            "MemFree: 999999 kB extra",
            "MemFree: -2 kB",
            "MemFree: 18446744073709551615 kB",
            "MemFree: 999999 kB\nMemFree: 123 kB",
        ] {
            assert!(estimate(text, Some(0)).is_none());
        }
    }

    #[test]
    fn half_the_clean_file_lru_less_every_zone_low() {
        for page in [4096, 65536] {
            let s = estimate(MEM, zone_low(ZONES, page)).unwrap();
            assert_eq!(s.free, 4096 * 1024);
            assert_eq!(s.available, s.free + 5120 * 1024 - 16 * page);
        }
    }

    #[test]
    fn writes_can_turn_a_marginal_admission_into_a_refusal() {
        let mib = 1024 * 1024;
        let text = "MemTotal: 1048576 kB\nMemFree: 143360 kB\nActive(file): 266240 kB\n\
            Inactive(file): 327680 kB\nMapped: 51200 kB\nDirty: 0 kB\nWriteback: 0 kB\n";
        let low = Some(12 * mib);
        let clean = estimate(text, low).unwrap();
        let writing = text
            .replace("Dirty: 0", "Dirty: 20480")
            .replace("Writeback: 0", "Writeback: 12288");
        let busy = estimate(&writing, low).unwrap();
        // The first tab needs 250 MiB plus 128 MiB.
        assert_eq!(clean.available, 393 * mib);
        assert_eq!(busy.available, 377 * mib);
        assert_eq!(clean.free, busy.free);
    }

    #[test]
    fn invalid_or_exhausted_credit_keeps_free() {
        for text in [
            MEM.replace("Dirty: 512 kB", ""),
            MEM.replace("256 kB", "256 MB"),
            MEM.replace("1280 kB", "12800 kB"),
            MEM.replace("32768 kB", "12000 kB"),
            MEM.replace("8192 kB", "18446744073709551615 kB"),
            format!("{MEM}Active(file): 32 kB\n"),
        ] {
            assert_eq!(estimate(&text, Some(0)).unwrap().available, 4096 * 1024);
        }
        for low in [None, Some(6000 * 1024)] {
            assert_eq!(estimate(MEM, low).unwrap().available, 4096 * 1024);
        }
    }

    #[test]
    fn watermarks_require_complete_distinct_zones() {
        assert_eq!(zone_low("Node 0, zone DMA\n low 0", 4096), Some(0));
        assert_eq!(zone_low(ZONES, 0), None);
        for text in [
            "",
            "low 4",
            "Node 0, zone DMA\nlow 1\nlow 2",
            "Node 0, zone DMA\nlow +2",
            "Node 0, zone DMA\nlow 1 kB",
            "Node 0, zone DMA\nlow 18446744073709551615",
            "Node 0, zone DMA\nNode 0, zone Normal\nlow 1",
            "Node 0, zone DMA\nlow 1\nNode 0, zone Normal",
            "Node 0, zone DMA\nlow 1\nNode 0, zone DMA\nlow 2",
        ] {
            assert_eq!(zone_low(text, 4096), None);
        }
    }
}
