// SPDX-License-Identifier: GPL-2.0-or-later
use crate::wire::{KEYBOARD_MANAGER, POINTER_MANAGER, SEAT, Wire};
use crate::{HEIGHT, Input, WIDTH, invalid, private_file};
use std::ffi::{CStr, CString, c_char, c_void};
use std::io::{Result, Write};
use std::os::fd::AsFd;
use std::path::Path;
use std::ptr::NonNull;

#[repr(C)]
struct Names {
    rules: *const c_char,
    model: *const c_char,
    layout: *const c_char,
    variant: *const c_char,
    options: *const c_char,
}

type Handle = *mut c_void;
#[link(name = "xkbcommon")]
unsafe extern "C" {
    fn xkb_context_new(flags: u32) -> Handle;
    fn xkb_context_unref(context: Handle);
    fn xkb_keymap_new_from_names(context: Handle, names: *const Names, flags: u32) -> Handle;
    fn xkb_keymap_get_as_string(keymap: Handle, format: u32) -> *mut c_char;
    fn xkb_keymap_unref(keymap: Handle);
    fn xkb_state_new(keymap: Handle) -> Handle;
    fn xkb_state_update_key(state: Handle, key: u32, direction: u32) -> u32;
    fn xkb_state_serialize_mods(state: Handle, components: u32) -> u32;
    fn xkb_state_serialize_layout(state: Handle, components: u32) -> u32;
    fn xkb_state_unref(state: Handle);
}

struct XkbState(NonNull<c_void>);
impl Drop for XkbState {
    fn drop(&mut self) {
        // SAFETY: This uniquely owns the reference returned by xkb_state_new.
        unsafe { xkb_state_unref(self.0.as_ptr()) }
    }
}

impl XkbState {
    fn new(wire: &Wire, device: u32, dir: &Path, layout: &str, variant: &str) -> Result<Self> {
        let valid = |name: &str| {
            name.len() <= 64
                && name
                    .bytes()
                    .all(|b| b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_'))
        };
        if layout.is_empty() || !valid(layout) || !valid(variant) {
            return Err(invalid("invalid XKB layout or variant"));
        }
        let layout = CString::new(layout).unwrap();
        let variant = CString::new(variant).unwrap();
        let names = Names {
            rules: c"evdev".as_ptr(),
            model: c"pc105".as_ptr(),
            layout: layout.as_ptr(),
            variant: variant.as_ptr(),
            options: c"".as_ptr(),
        };
        let (mut file, _) = private_file(dir, 0)?;
        // SAFETY: All strings live beyond keymap construction. The
        // state keeps a keymap reference. The serialized string is malloc'd.
        let (state, text) = unsafe {
            let context = xkb_context_new(0);
            if context.is_null() {
                return Err(invalid("XKB context"));
            }
            let map = xkb_keymap_new_from_names(context, &names, 0);
            xkb_context_unref(context);
            if map.is_null() {
                return Err(invalid("XKB keymap"));
            }
            let state = NonNull::new(xkb_state_new(map));
            let p = xkb_keymap_get_as_string(map, 1);
            xkb_keymap_unref(map);
            let text = if p.is_null() {
                None
            } else {
                let bytes = CStr::from_ptr(p).to_bytes_with_nul().to_vec();
                libc::free(p.cast());
                Some(bytes)
            };
            (Self(state.ok_or_else(|| invalid("XKB state"))?), text)
        };
        let text = text.ok_or_else(|| invalid("keymap text"))?;
        file.write_all(&text)?;
        wire.request(device, 0, &[1, text.len() as u32], Some(file.as_fd()))?;
        Ok(state)
    }

    fn update(&mut self, wire: &Wire, device: u32, code: u32, pressed: u32) -> Result<()> {
        let state = self.0.as_ptr();
        // SAFETY: Only this seat accesses the live XKB state. XKB codes
        // start at eight while both evdev and Wayland keys start at zero.
        let mods = unsafe {
            if xkb_state_update_key(state, code + 8, pressed) == 0 {
                return Ok(());
            }
            [
                xkb_state_serialize_mods(state, 1),
                xkb_state_serialize_mods(state, 2),
                xkb_state_serialize_mods(state, 4),
                xkb_state_serialize_layout(state, 128),
            ]
        };
        wire.send(device, 2, &mods)
    }
}

pub struct Devices {
    keys: XkbState,
    keyboard: u32,
    pointer: u32,
    down: [bool; 768],
    cursor: [i32; 2],
    wheel: [i32; 2],
}

impl Devices {
    pub fn new(wire: &mut Wire, dir: &Path, layout: &str, variant: &str) -> Result<Self> {
        let pointer = wire.id()?;
        wire.send(POINTER_MANAGER, 0, &[SEAT, pointer])?;
        let keyboard = wire.id()?;
        wire.send(KEYBOARD_MANAGER, 0, &[SEAT, keyboard])?;
        let keys = XkbState::new(wire, keyboard, dir, layout, variant)?;
        let devices = Self {
            keys,
            keyboard,
            pointer,
            down: [false; 768],
            cursor: [960, 540],
            wheel: [0, 0],
        };
        devices.motion(wire, 0)?;
        Ok(devices)
    }

    fn motion(&self, wire: &Wire, time: u32) -> Result<()> {
        wire.send(
            self.pointer,
            1,
            &[
                time,
                self.cursor[0] as u32,
                self.cursor[1] as u32,
                WIDTH,
                HEIGHT,
            ],
        )?;
        wire.send(self.pointer, 4, &[])
    }

    fn key(&mut self, wire: &Wire, time: u32, code: u32, pressed: bool) -> Result<()> {
        let Some(held) = self.down.get_mut(code as usize) else {
            return Ok(());
        };
        if *held == pressed {
            return Ok(());
        }
        *held = pressed;
        let args = [time, code, u32::from(pressed)];
        if (0x110..=0x117).contains(&code) {
            wire.send(self.pointer, 2, &args)?;
            wire.send(self.pointer, 4, &[])
        } else {
            wire.send(self.keyboard, 1, &args)?;
            self.keys
                .update(wire, self.keyboard, code, u32::from(pressed))
        }
    }

    pub fn input(&mut self, wire: &mut Wire, time: u32, input: Input) -> Result<()> {
        match input {
            Input::Motion { dx, dy } => {
                self.cursor[0] = self.cursor[0].saturating_add(dx).clamp(0, WIDTH as i32 - 1);
                self.cursor[1] = self.cursor[1]
                    .saturating_add(dy)
                    .clamp(0, HEIGHT as i32 - 1);
                self.motion(wire, time)
            }
            Input::Wheel { x, y } => {
                // wlroots' v1 virtual pointer has no axis_value120. Keep
                // sub-notch deltas until a complete wheel step is available.
                for (i, delta) in [y.saturating_neg(), x].into_iter().enumerate() {
                    self.wheel[i] += delta.clamp(-120 * 200, 120 * 200);
                    // Base merges reports per picture and caps free-spinning
                    // wheels at one notch in either direction.
                    let steps = (self.wheel[i] / 120).clamp(-1, 1);
                    self.wheel[i] %= 120;
                    if steps == 0 {
                        continue;
                    }
                    wire.send(self.pointer, 5, &[0])?;
                    wire.send(
                        self.pointer,
                        7,
                        &[time, i as u32, (steps * 15 * 256) as u32, steps as u32],
                    )?;
                    wire.send(self.pointer, 4, &[])?;
                }
                Ok(())
            }
            Input::Key {
                code,
                value: v @ (0 | 1),
            } => self.key(wire, time, u32::from(code), v == 1),
            // Wayland clients own repeat while a key is down.
            Input::Key { .. } | Input::Controller { .. } => Ok(()),
            Input::Cancel => {
                self.wheel = [0, 0];
                // Disconnect the pointer rather than turn a lost drag into
                // a release over whichever target currently has focus.
                if self.down[0x110..=0x117].contains(&true) {
                    wire.send(self.pointer, 8, &[])?;
                    self.pointer = wire.id()?;
                    wire.send(POINTER_MANAGER, 0, &[SEAT, self.pointer])?;
                    self.down[0x110..=0x117].fill(false);
                    self.motion(wire, time)?;
                }
                for code in 0..self.down.len() {
                    if self.down[code] {
                        self.key(wire, time, code as u32, false)?;
                    }
                }
                Ok(())
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::wire::test_pair;

    unsafe extern "C" {
        fn xkb_state_key_get_one_sym(state: Handle, key: u32) -> u32;
    }

    #[test]
    fn personal_layout_modifiers_home_and_cancel() -> Result<()> {
        let dir = std::env::temp_dir();
        for (layout, sym) in [("us", b'y'), ("de", b'z')] {
            let (mut wire, _peer) = test_pair()?;
            let mut input = Devices::new(&mut wire, &dir, layout, "")?;
            let state = input.keys.0.as_ptr();
            // SAFETY: The Devices instance owns this live state.
            assert_eq!(
                unsafe { xkb_state_key_get_one_sym(state, 21 + 8) },
                u32::from(sym)
            );
            for code in [29, 56, 125, 102] {
                input.input(&mut wire, 1, Input::Key { code, value: 1 })?;
            }
            assert!(input.down[102]);
            // SAFETY: Same live state, XKB_STATE_MODS_DEPRESSED.
            assert_eq!(
                unsafe { xkb_state_serialize_mods(state, 1) },
                (1 << 2) | (1 << 3) | (1 << 6)
            );
            input.input(&mut wire, 2, Input::Wheel { x: 20, y: 40 })?;
            assert_eq!(input.wheel, [-40, 20]);
            input.input(&mut wire, 3, Input::Wheel { x: -140, y: 80 })?;
            assert_eq!(input.wheel, [0, 0]);
            input.input(
                &mut wire,
                4,
                Input::Motion {
                    dx: i32::MAX,
                    dy: i32::MIN,
                },
            )?;
            assert_eq!(input.cursor, [1919, 0]);
            input.input(&mut wire, 5, Input::Cancel)?;
            assert!(!input.down.contains(&true));
            // SAFETY: Same live state after key releases.
            assert_eq!(unsafe { xkb_state_serialize_mods(state, 1) }, 0);
        }
        Ok(())
    }
}
