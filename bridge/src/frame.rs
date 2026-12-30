// SPDX-License-Identifier: GPL-2.0-or-later
//! A single shared 1920x1080 frame for Base. Capture storage is separate.
//! Only the bridge can write the output. Read changed rows before allowing
//! another poll, or arrange the same acknowledgement across a process boundary.
use crate::{HEIGHT, WIDTH, invalid, private_file};
use std::fs::File;
use std::io::{self, Result};
use std::os::fd::{AsFd, AsRawFd, BorrowedFd};
use std::os::unix::fs::FileExt;
use std::path::Path;
use std::ptr;

pub const FRAME_BYTES: usize = (WIDTH * HEIGHT * 4) as usize;
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct Rect {
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
}

impl Rect {
    fn scaled(self, small: bool) -> Self {
        if !small {
            return self;
        }
        let scale = |v: u32| (v * 3).div_ceil(2);
        let (x, y) = (scale(self.x), scale(self.y));
        Self {
            x,
            y,
            width: scale(self.x + self.width) - x,
            height: scale(self.y + self.height) - y,
        }
    }
}

pub struct Frame<'a> {
    /// Opaque A8R8G8B8 pixels, row length 1920 words.
    pub pixels: &'a [u32],
    /// Read-only file starting at offset zero. Pass to the trusted receiver once.
    pub fd: BorrowedFd<'a>,
    /// Coordinates on the 1920x1080 layer. First frame covers it all.
    pub damage: &'a [Rect],
    pub source: (u32, u32),
}

pub(crate) struct Layer {
    pixels: *mut u32,
    pub(crate) reader: File,
    damage: Vec<Rect>,
}

impl Layer {
    pub fn new(dir: &Path) -> Result<Self> {
        let (writer, reader) = private_file(dir, FRAME_BYTES as u64)?;
        // SAFETY: Private fixed-size file. The only writable handle is closed
        // here. We never pass this mapping or its backing file to Wayland.
        let p = unsafe {
            libc::mmap(
                ptr::null_mut(),
                FRAME_BYTES,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                writer.as_raw_fd(),
                0,
            )
        };
        if p == libc::MAP_FAILED {
            return Err(io::Error::last_os_error());
        }
        Ok(Self {
            pixels: p.cast(),
            reader,
            damage: Vec::new(),
        })
    }

    pub fn paint(
        &mut self,
        source: &Source,
        damage: &[Rect],
        invert: bool,
        first: bool,
    ) -> Result<()> {
        self.damage.clear();
        let all = [Rect {
            x: 0,
            y: 0,
            width: source.w,
            height: source.h,
        }];
        let damage = if first || damage.is_empty() {
            &all[..]
        } else {
            damage
        };
        // SAFETY: Exactly FRAME_BYTES of page-aligned writable memory, never
        // borrowed concurrently. A prior Frame cannot outlive this &mut borrow.
        let pixels = unsafe { std::slice::from_raw_parts_mut(self.pixels, FRAME_BYTES / 4) };
        for &rect in damage {
            source.blit(rect, invert, pixels)?;
            self.damage.push(rect.scaled(source.w == 1280));
        }
        Ok(())
    }

    pub fn view(&self, source: &Source) -> Frame<'_> {
        // SAFETY: The mapping is valid and immutable until this borrow ends.
        let pixels = unsafe { std::slice::from_raw_parts(self.pixels, FRAME_BYTES / 4) };
        Frame {
            pixels,
            fd: self.reader.as_fd(),
            damage: &self.damage,
            source: (source.w, source.h),
        }
    }
}

impl Drop for Layer {
    fn drop(&mut self) {
        // SAFETY: Same address and length returned by mmap in new.
        unsafe {
            libc::munmap(self.pixels.cast(), FRAME_BYTES);
        }
    }
}

pub(crate) struct Source {
    pub file: File,
    pub format: u32,
    pub w: u32,
    pub h: u32,
    pub stride: u32,
}

impl Source {
    pub fn new(dir: &Path, format: u32, w: u32, h: u32, stride: u32) -> Result<Self> {
        if !matches!((w, h), (1280, 720) | (1920, 1080))
            || !(4 * w..=8192).contains(&stride)
            || !stride.is_multiple_of(4)
            || !matches!(format, 0 | 1 | 0x34324241 | 0x34324258)
        {
            return Err(invalid("unsupported screencopy layout"));
        }
        let (file, _) = private_file(dir, u64::from(stride * h))?;
        Ok(Self {
            file,
            format,
            w,
            h,
            stride,
        })
    }

    fn blit(&self, r: Rect, invert: bool, pixels: &mut [u32]) -> Result<()> {
        if r.x >= self.w
            || r.y >= self.h
            || r.width > self.w - r.x
            || r.height > self.h - r.y
            || r.height == 0
            || r.width == 0
        {
            return Err(invalid("screencopy damage outside image"));
        }
        let small = self.w == 1280;
        let out = r.scaled(small);
        let mut line = [0u32; WIDTH as usize];
        let line = &mut line[..r.width as usize];
        let mut top = out.y;
        for y in r.y..r.y + r.height {
            let row = if invert { self.h - 1 - y } else { y };
            // Read only damaged spans. A compositor can shorten its unsealed
            // file on 3.10. A short read is recoverable, SIGBUS is not.
            // SAFETY: A u32 array accepts every byte pattern. No other borrow
            // of the row is used while read_exact_at fills it.
            let bytes = unsafe {
                std::slice::from_raw_parts_mut(line.as_mut_ptr().cast(), r.width as usize * 4)
            };
            self.file
                .read_exact_at(bytes, u64::from(row * self.stride + 4 * r.x))?;
            if self.format > 1 {
                for p in line.iter_mut() {
                    *p = (*p & 0xff00) | ((*p & 255) << 16) | ((*p >> 16) & 255);
                }
            }
            let end = if small {
                ((y + 1) * 3).div_ceil(2)
            } else {
                y + 1
            };
            let at = (top * WIDTH + out.x) as usize;
            let width = out.width as usize;
            let dst = &mut pixels[at..at + width];
            if small {
                let mut src = line.iter();
                let mut next = dst;
                if !r.x.is_multiple_of(2) {
                    next[0] = *src.next().unwrap() | 0xff000000;
                    next = &mut next[1..];
                }
                for (pair, run) in src.as_slice().chunks(2).zip(next.chunks_mut(3)) {
                    let color = pair[0] | 0xff000000;
                    run[0] = color;
                    run[1] = color;
                    if pair.len() == 2 {
                        run[2] = pair[1] | 0xff000000;
                    }
                }
            } else {
                for (a, b) in dst.iter_mut().zip(line.iter()) {
                    *a = *b | 0xff000000;
                }
            }
            if end == top + 2 {
                pixels.copy_within(at..at + width, at + WIDTH as usize);
            }
            top = end;
        }
        Ok(())
    }
}
