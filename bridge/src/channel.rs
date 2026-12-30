// SPDX-License-Identifier: GPL-2.0-or-later
//! Optional process boundary for Session::channel(). Use a dedicated Unix
//! stream. Only a read-only image FD, damage and typed seat reports cross it.
//! Local byte order. Start with a single 'L' plus one SCM_RIGHTS descriptor.
//! Then use requests of three u32s. A poll reply is a count followed by that
//! many x,y,width,height tuples. A new poll acknowledges the previous frame.
//! Any I/O or validation error terminates the session.
use crate::{Bridge, FRAME_BYTES, HEIGHT, Input, Rect, WIDTH, invalid, wire};
use std::fs::File;
use std::io::{self, Read, Result, Write};
use std::mem::{size_of, zeroed};
use std::os::fd::{AsFd, AsRawFd, FromRawFd};
use std::os::unix::fs::FileExt;
use std::os::unix::net::UnixStream;
use std::time::Duration;

fn image(stream: &UnixStream) -> Result<File> {
    let mut marker = 0u8;
    let mut iov = libc::iovec {
        iov_base: (&mut marker as *mut u8).cast(),
        iov_len: 1,
    };
    let mut control = [0usize; 8];
    // SAFETY: The aligned buffer is larger than one cmsghdr and one int.
    // Set msg_controllen to precisely that length so the kernel closes any
    // extra descriptors. Adopt even a truncated message's first FD for drop.
    let file = unsafe {
        let mut msg: libc::msghdr = zeroed();
        msg.msg_iov = &mut iov;
        msg.msg_iovlen = 1;
        let len = libc::CMSG_LEN(size_of::<i32>() as u32);
        msg.msg_control = control.as_mut_ptr().cast();
        msg.msg_controllen = len as _;
        let n = libc::recvmsg(stream.as_raw_fd(), &mut msg, libc::MSG_CMSG_CLOEXEC);
        if n < 0 {
            return Err(io::Error::last_os_error());
        }
        let hdr = libc::CMSG_FIRSTHDR(&msg);
        if hdr.is_null()
            || (*hdr).cmsg_level != libc::SOL_SOCKET
            || (*hdr).cmsg_type != libc::SCM_RIGHTS
            || (*hdr).cmsg_len != len as _
        {
            return Err(invalid("missing desktop frame descriptor"));
        }
        let fd = libc::CMSG_DATA(hdr).cast::<i32>().read_unaligned();
        let file = File::from_raw_fd(fd);
        if n != 1
            || marker != b'L'
            || msg.msg_flags & libc::MSG_CTRUNC != 0
            || libc::fcntl(fd, libc::F_GETFL) & libc::O_ACCMODE != libc::O_RDONLY
        {
            return Err(invalid("invalid desktop frame descriptor"));
        }
        file
    };
    let meta = file.metadata()?;
    if !meta.is_file() || meta.len() != FRAME_BYTES as u64 {
        return Err(invalid("bad frame size"));
    }
    Ok(file)
}

fn number(stream: &mut &UnixStream) -> Result<u32> {
    let mut raw = [0; 4];
    stream.read_exact(&mut raw)?;
    Ok(u32::from_ne_bytes(raw))
}

fn word(bytes: &mut Vec<u8>, num: u32) {
    bytes.extend(num.to_ne_bytes());
}

/// Inside the desktop. Give only this process the trusted endpoint.
pub fn serve(mut stream: &UnixStream, mut bridge: Bridge) -> Result<()> {
    wire::send_raw(stream, b"L", Some(bridge.layer.reader.as_fd()))?;
    loop {
        let op = number(&mut stream)?;
        let a = number(&mut stream)?;
        let b = number(&mut stream)?;
        let event = match op {
            0 => return Ok(()),
            1 if a < 768 && b <= 2 => Input::Key {
                code: a as u16,
                value: b as i32,
            },
            2 => Input::Motion {
                dx: a as i32,
                dy: b as i32,
            },
            3 => Input::Wheel {
                x: a as i32,
                y: b as i32,
            },
            4 => Input::Cancel,
            5 => {
                let frame = bridge.poll(Duration::from_millis(a.min(250) as u64))?;
                let damage = frame.as_ref().map_or(&[][..], |f| f.damage);
                let mut reply = Vec::with_capacity(4 + 16 * damage.len());
                word(&mut reply, damage.len() as u32);
                for d in damage {
                    for value in [d.x, d.y, d.width, d.height] {
                        word(&mut reply, value);
                    }
                }
                stream.write_all(&reply)?;
                continue;
            }
            _ => return Err(invalid("bad desktop input")),
        };
        bridge.input(event)?;
    }
}

/// Outside the desktop. Keep this on a worker so a delayed reply cannot
/// interfere with the owner's separate stop path.
pub struct Control<'s> {
    stream: &'s UnixStream,
    pixels: File,
}

impl<'s> Control<'s> {
    pub fn attach(stream: &'s UnixStream) -> Result<Self> {
        stream.set_read_timeout(Some(Duration::from_secs(15)))?;
        let pixels = image(stream)?;
        let timeout = Some(Duration::from_secs(2));
        stream.set_read_timeout(timeout)?;
        stream.set_write_timeout(timeout)?;
        Ok(Self { stream, pixels })
    }

    fn request(&mut self, op: u32, a: i32, b: i32) -> Result<()> {
        let mut bytes = [0; 12];
        bytes[..4].copy_from_slice(&op.to_ne_bytes());
        bytes[4..8].copy_from_slice(&a.to_ne_bytes());
        bytes[8..].copy_from_slice(&b.to_ne_bytes());
        self.stream.write_all(&bytes)
    }

    pub fn input(&mut self, event: Input) -> Result<()> {
        match event {
            Input::Key { code, value } if code < 768 && (0..=2).contains(&value) => {
                self.request(1, i32::from(code), value)
            }
            Input::Motion { dx, dy } => self.request(2, dx, dy),
            Input::Wheel { x, y } => self.request(3, x, y),
            Input::Cancel => self.request(4, 0, 0),
            _ => Ok(()),
        }
    }

    pub fn stop(mut self) -> Result<()> {
        self.request(0, 0, 0)
    }

    /// Bounded at 250 ms in the bridge. None means no new frame.
    pub fn poll(&mut self, timeout: Duration) -> Result<Option<Update<'_>>> {
        self.request(5, timeout.as_millis().min(250) as i32, 0)?;
        let n = number(&mut self.stream)?;
        if n == 0 {
            return Ok(None);
        }
        if n > 4096 {
            return Err(invalid("excessive damage"));
        }
        let mut damage = Vec::with_capacity(n as usize);
        for _ in 0..n {
            let d = Rect {
                x: number(&mut self.stream)?,
                y: number(&mut self.stream)?,
                width: number(&mut self.stream)?,
                height: number(&mut self.stream)?,
            };
            if d.x >= WIDTH
                || d.y >= HEIGHT
                || d.width == 0
                || d.height == 0
                || d.width > WIDTH - d.x
                || d.height > HEIGHT - d.y
            {
                return Err(invalid("invalid desktop damage"));
            }
            damage.push(d);
        }
        Ok(Some(Update {
            damage,
            pixels: &self.pixels,
        }))
    }
}

pub struct Update<'a> {
    pub damage: Vec<Rect>,
    pixels: &'a File,
}

impl Update<'_> {
    /// Read into a row of Base's ordinary memory. Never mmap a file supplied
    /// by the less privileged process. A shortened file returns an error.
    pub fn row(&self, x: u32, y: u32, out: &mut [u32]) -> Result<()> {
        if x >= WIDTH || y >= HEIGHT || out.len() > (WIDTH - x) as usize {
            return Err(invalid("row outside frame"));
        }
        // SAFETY: Identical byte length. All bit patterns are valid u32s.
        let dst = unsafe {
            std::slice::from_raw_parts_mut(out.as_mut_ptr().cast(), std::mem::size_of_val(out))
        };
        self.pixels
            .read_exact_at(dst, u64::from((y * WIDTH + x) * 4))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::os::unix::fs::FileExt;

    #[test]
    fn read_only_frame_and_bounded_rows() -> Result<()> {
        let (a, b) = UnixStream::pair()?;
        let (writer, reader) = crate::private_file(&std::env::temp_dir(), FRAME_BYTES as u64)?;
        writer.write_all_at(&0xff812345u32.to_ne_bytes(), 4)?;
        wire::send_raw(&a, b"L", Some(reader.as_fd()))?;
        let mut owner = Control::attach(&b)?;
        owner.input(Input::Key {
            code: 102,
            value: 1,
        })?;
        let mut s = &a;
        assert_eq!(
            (number(&mut s)?, number(&mut s)?, number(&mut s)?),
            (1, 102, 1)
        );
        let mut reply = vec![];
        for field in [1, 1, 0, 1, 1] {
            word(&mut reply, field);
        }
        s.write_all(&reply)?;
        let frame = owner.poll(Duration::ZERO)?.unwrap();
        assert_eq!(frame.damage[0].x, 1);
        let mut pixel = [0];
        frame.row(1, 0, &mut pixel)?;
        assert_eq!(pixel, [0xff812345]);
        assert!(frame.row(WIDTH, 0, &mut pixel).is_err());
        writer.set_len(0)?;
        assert_eq!(
            frame.row(1, 0, &mut pixel).unwrap_err().kind(),
            io::ErrorKind::UnexpectedEof
        );
        Ok(())
    }

    #[test]
    fn reject_mutable_frame() -> Result<()> {
        let (a, b) = UnixStream::pair()?;
        let (writer, _) = crate::private_file(&std::env::temp_dir(), FRAME_BYTES as u64)?;
        wire::send_raw(&a, b"L", Some(writer.as_fd()))?;
        assert!(Control::attach(&b).is_err());
        Ok(())
    }
}
