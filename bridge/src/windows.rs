// SPDX-License-Identifier: GPL-2.0-or-later
//! Polite shutdown of normal labwc windows, inside the desktop account.
//! Every query has its own connection. Layer surfaces are outside this protocol.
use crate::wire::{DISPLAY, TOPLEVEL, Wire};
use crate::{display, invalid};
use std::collections::BTreeSet;
use std::io::{ErrorKind, Result};
use std::time::{Duration, Instant};

// wlr-foreign-toplevel-management-unstable-v1, bound at version 1.
const TOPLEVEL_EVENT: u16 = 0;
const CLOSE: u16 = 5;
const CLOSED: u16 = 6;
const DESTROY: u16 = 7;
const SERVER_IDS: u32 = 0xff00_0000;

/// Request closure once for each window in the initial snapshot. A dialog,
/// cancellation or unresponsive app must keep the desktop alive.
pub fn close_all(wait: Duration) -> Result<bool> {
    query(wait, true)
}

/// Check again after the user responds. Never issue another close request.
pub fn empty() -> Result<bool> {
    query(Duration::from_secs(3), false)
}

/// The in-desktop menu leaves the native dialog visible. Wait for its
/// response, but never close another window the user opens afterwards.
pub fn return_to_hub() -> Result<bool> {
    let end = Instant::now() + Duration::from_secs(2);
    let mut wire = Wire::connect_until(&display()?, end)?;
    manage(&mut wire, end, true, true)
}

fn query(wait: Duration, close: bool) -> Result<bool> {
    if wait.is_zero() {
        return Ok(false);
    }
    let end = Instant::now()
        .checked_add(wait)
        .ok_or(ErrorKind::InvalidInput)?;
    let result =
        Wire::connect_until(&display()?, end).and_then(|mut wire| track(&mut wire, end, close));
    match result {
        Err(e) if matches!(e.kind(), ErrorKind::TimedOut | ErrorKind::WouldBlock) => Ok(false),
        other => other,
    }
}

fn barrier(wire: &mut Wire) -> Result<u32> {
    let callback = wire.id()?;
    wire.send(DISPLAY, 0, &[callback])?;
    Ok(callback)
}

fn track(wire: &mut Wire, end: Instant, close: bool) -> Result<bool> {
    manage(wire, end, close, false)
}
fn manage(wire: &mut Wire, mut end: Instant, close: bool, interactive: bool) -> Result<bool> {
    let mut dialogs = BTreeSet::new();
    let mut live = BTreeSet::new();
    // Bind has already been sent. A wl_display.sync orders the initial list
    // before our close requests, even if it spans several socket reads.
    let mut sync = Some(barrier(wire)?);
    let mut sent = false;
    while Instant::now() < end {
        let Some(event) = wire.event(end)? else { break };
        if Some(event.object) == sync {
            if event.op != 0 {
                return Err(invalid("unexpected window snapshot reply"));
            }
            event.arg(0)?; // wl_callback.done
            sync = None;
            if live.is_empty() || !close {
                return Ok(live.is_empty());
            }
            if !sent {
                for &handle in &live {
                    if Instant::now() >= end {
                        return Ok(false);
                    }
                    wire.send(handle, CLOSE, &[])?;
                }
                sent = true;
            }
        } else if event.object == TOPLEVEL {
            if event.op != TOPLEVEL_EVENT {
                return Err(invalid("window manager stopped"));
            }
            let handle = event.arg(0)?;
            if interactive && sent {
                dialogs.insert(handle);
                end = Instant::now() + Duration::from_secs(24 * 3600);
            }
            if handle < SERVER_IDS || !live.insert(handle) {
                return Err(invalid("invalid window handle"));
            }
        } else if event.op == CLOSED && live.remove(&event.object) {
            if dialogs.remove(&event.object) && dialogs.is_empty() {
                // Cancel leaves the editor mapped. Give a closing editor time
                // to unmap after the dialog, then abandon the request.
                end = Instant::now() + Duration::from_millis(350);
            }
            // Release only the local handle for a window already closed.
            wire.send(event.object, DESTROY, &[])?;
            if sent && live.is_empty() && sync.is_none() {
                // A replacement window or save prompt might already be queued.
                // Include it in the decision but never in the original request.
                sync = Some(barrier(wire)?);
            }
        }
    }
    Ok(false)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::wire::test_pair;
    use std::io::{Read, Write};

    const A: u32 = SERVER_IDS;
    const B: u32 = A + 1;
    const DIALOG: u32 = A + 2;

    // The socket pair has no other users or delete_id events. Provide the
    // compositor's ordered callbacks in advance and inspect every request.
    fn exercise(close: bool, events: &[u32]) -> Result<(bool, Vec<(u32, u16)>)> {
        let (mut wire, mut peer) = test_pair()?;
        let mut callback = wire.id()? + 1;
        for &value in events {
            let (id, op, arg) = match value {
                0 => {
                    callback += 1;
                    (callback - 1, 0, Some(0u32))
                }
                A..=DIALOG => (TOPLEVEL, TOPLEVEL_EVENT, Some(value)),
                _ => (!value, CLOSED, None),
            };
            let size = if arg.is_some() { 12u32 } else { 8 };
            peer.write_all(&id.to_ne_bytes())?;
            peer.write_all(&((size << 16) | u32::from(op)).to_ne_bytes())?;
            if let Some(word) = arg {
                peer.write_all(&word.to_ne_bytes())?;
            }
        }
        let result = track(&mut wire, Instant::now() + Duration::from_millis(40), close)?;
        drop(wire);
        let mut bytes = Vec::new();
        peer.read_to_end(&mut bytes)?;
        let mut handles = vec![];
        while !bytes.is_empty() {
            let id = u32::from_ne_bytes(bytes[..4].try_into().unwrap());
            let header = u32::from_ne_bytes(bytes[4..8].try_into().unwrap());
            if id != DISPLAY {
                handles.push((id, header as u16));
            }
            bytes.drain(..(header >> 16) as usize);
        }
        Ok((result, handles))
    }

    #[test]
    fn snapshot_closes_each_surviving_window_once() -> Result<()> {
        assert_eq!(
            exercise(true, &[A, B, 0, !B, !A, 0])?,
            (
                true,
                vec![(A, CLOSE), (B, CLOSE), (B, DESTROY), (A, DESTROY)]
            )
        );
        assert_eq!(exercise(true, &[A, !A, 0])?, (true, vec![(A, DESTROY)]));
        Ok(())
    }

    #[test]
    fn late_dialog_is_observed_without_a_second_close() -> Result<()> {
        assert_eq!(
            exercise(true, &[A, 0, !A, DIALOG, 0])?,
            (false, vec![(A, CLOSE), (A, DESTROY)])
        );
        assert_eq!(
            exercise(true, &[A, 0, !A, DIALOG, 0, !DIALOG, 0])?,
            (true, vec![(A, CLOSE), (A, DESTROY), (DIALOG, DESTROY)])
        );
        Ok(())
    }

    #[test]
    fn refusal_timeout_and_read_only_recheck() -> Result<()> {
        assert_eq!(exercise(true, &[A, 0])?, (false, vec![(A, CLOSE)]));
        assert_eq!(exercise(true, &[A])?, (false, vec![]));
        assert_eq!(exercise(false, &[A, 0])?, (false, vec![]));
        assert_eq!(exercise(false, &[0])?, (true, vec![]));
        Ok(())
    }
}
