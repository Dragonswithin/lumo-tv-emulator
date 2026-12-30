// Standalone copy of lumo-tv/line/src/hid.rs for the emulator study.
// SPDX-License-Identifier: GPL-2.0-or-later
//! One local device report. A source keeps its own modifier and button
//! state. Never format reports for an assistant or a log.
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Input {
    /// Linux EV_KEY numbers, including consumer keys and pointer buttons.
    /// Values are 0 on release, 1 on press and 2 for a keyboard repeat.
    Key { code: u16, value: i32 },
    /// Right and down, in pixels on Lumo's 1920 by 1080 layer.
    Motion { dx: i32, dy: i32 },
    /// Right and up, in units of 1/120 of a notch.
    Wheel { x: i32, y: i32 },
    /// Left X,Y then right X,Y with centres at 32768. Triggers span
    /// 0..=1023. The hat is 0 at rest and 1..=8 clockwise from up.
    Controller {
        sticks: [u16; 4],
        triggers: [u16; 2],
        buttons: u16,
        hat: u8,
        share: bool,
    },
    /// Lost report or device. Cancel the gesture without a click.
    Cancel,
}
