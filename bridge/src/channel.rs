// SPDX-License-Identifier: GPL-2.0-or-later
//! Optional process boundary for Session::channel(). Use a dedicated Unix
//! stream. Only a read-only image FD, damage and typed seat reports cross it.
//! Local byte order. Start with a single 'L' plus one SCM_RIGHTS descriptor.
//! Base sends a separate socket for seat requests (three u32s) with marker I.
//! Each unsolicited frame has a count and x,y,width,height tuples. The next
//! poll sends + to release the held frame. Only one may be outstanding.
//! Any I/O or validation error terminates the session.
use crate::{Bridge, FRAME_BYTES, HEIGHT, Input, Rect, WIDTH, invalid, wire};
use std::fs::File;
use std::io::{self, Read, Result, Write};
use std::mem::{size_of, zeroed};
use std::os::fd::{AsFd, AsRawFd, FromRawFd};
use std::os::unix::fs::FileExt;
use std::os::unix::net::UnixStream;
use std::sync::{
    Arc,
    atomic::{AtomicBool, Ordering},
};
use std::time::Duration;

fn descriptor(stream: &UnixStream, expected: u8, image: bool) -> Result<File> {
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
            || marker != expected
            || msg.msg_flags & libc::MSG_CTRUNC != 0
            || (image && libc::fcntl(fd, libc::F_GETFL) & libc::O_ACCMODE != libc::O_RDONLY)
        {
            return Err(invalid("invalid desktop frame descriptor"));
        }
        file
    };
    let meta = file.metadata()?;
    if image && (!meta.is_file() || meta.len() != FRAME_BYTES as u64) {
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

fn wait(fds: &mut [libc::pollfd], millis: i32) -> Result<bool> {
    loop {
        // SAFETY: poll writes only the initialized pollfd slice.
        let n = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as _, millis) };
        if n >= 0 {
            return Ok(n != 0);
        }
        let e = io::Error::last_os_error();
        if e.kind() != io::ErrorKind::Interrupted {
            return Err(e);
        }
    }
}
fn watch(fd: i32) -> libc::pollfd {
    libc::pollfd {
        fd,
        events: libc::POLLIN,
        revents: 0,
    }
}

/// Inside the desktop. Only this client owns the Wayland connection. A frame
/// in Base's hands prevents further writes to the image, never seat events.
pub fn serve(mut stream: &UnixStream, mut bridge: Bridge) -> Result<()> {
    wire::send_raw(stream, b"L", Some(bridge.layer.reader.as_fd()))?;
    let input = descriptor(stream, b'I', false)?;
    let mut input = &UnixStream::from(std::os::fd::OwnedFd::from(input));
    let mut wakes = 0u32;
    let mut ready = true;
    loop {
        if ready {
            // Drain bytes already buffered in Wire before sleeping. No timer.
            if let Some(frame) = bridge.poll(Duration::ZERO)? {
                let mut reply = Vec::with_capacity(4 + 16 * frame.damage.len());
                word(&mut reply, frame.damage.len() as u32);
                for d in frame.damage {
                    for v in [d.x, d.y, d.width, d.height] {
                        word(&mut reply, v)
                    }
                }
                stream.write_all(&reply)?;
                ready = false;
            }
        }
        let mut fds = [
            watch(input.as_raw_fd()),
            watch(stream.as_raw_fd()),
            watch(if ready { bridge.wire.fd() } else { -1 }),
        ];
        wait(&mut fds, -1)?;
        wakes = wakes.wrapping_add(1);
        if fds[0].revents != 0 {
            let (op, a, b) = (
                number(&mut input)?,
                number(&mut input)?,
                number(&mut input)?,
            );
            match op {
                0 => {
                    stream.write_all(&0u32.to_ne_bytes())?;
                    return Ok(());
                }
                1 if a < 768 && b <= 2 => bridge.input(Input::Key {
                    code: a as u16,
                    value: b as i32,
                })?,
                2 => bridge.input(Input::Motion {
                    dx: a as i32,
                    dy: b as i32,
                })?,
                3 => bridge.input(Input::Wheel {
                    x: a as i32,
                    y: b as i32,
                })?,
                4 => bridge.input(Input::Cancel)?,
                6 => {
                    bridge.input(Input::Cancel)?;
                    bridge.wire.sync()?;
                    input.write_all(&1u32.to_ne_bytes())?;
                }
                7 => input.write_all(&wakes.to_ne_bytes())?,
                8 => {
                    let closed = crate::windows::close_all(Duration::from_secs(2)).unwrap_or(false);
                    input.write_all(&u32::from(closed).to_ne_bytes())?;
                }
                _ => return Err(invalid("bad desktop input")),
            }
        }
        if fds[1].revents != 0 {
            let mut ack = [0];
            stream.read_exact(&mut ack)?;
            if ready || ack != *b"+" {
                return Err(invalid("unexpected frame acknowledgement"));
            }
            ready = true;
        }
    }
}

/// Split after attach. No mutex, response or picture wait in the input path.
pub struct Control<'s> {
    keys: Sender,
    frames: Receiver<'s>,
}
pub struct Sender {
    failed: bool,
    hidden: Arc<AtomicBool>,
    stream: UnixStream,
}
pub struct Receiver<'s> {
    hidden: Arc<AtomicBool>,
    stream: &'s UnixStream,
    pixels: File,
    held: bool,
}

impl<'s> Control<'s> {
    pub fn attach(stream: &'s UnixStream) -> Result<Self> {
        Self::attach_inner(stream, Arc::default())
    }
    pub fn for_session(session: &'s crate::session::Session) -> Result<Self> {
        Self::attach_inner(session.channel(), session.hidden.clone())
    }
    fn attach_inner(stream: &'s UnixStream, hidden: Arc<AtomicBool>) -> Result<Self> {
        stream.set_read_timeout(Some(Duration::from_secs(15)))?;
        let pixels = descriptor(stream, b'L', true)?;
        let (keys, other) = UnixStream::pair()?;
        wire::send_raw(stream, b"I", Some(other.as_fd()))?;
        let timeout = Some(Duration::from_secs(2));
        stream.set_read_timeout(timeout)?;
        stream.set_write_timeout(timeout)?;
        keys.set_write_timeout(Some(Duration::from_millis(250)))?;
        keys.set_read_timeout(Some(Duration::from_millis(2250)))?;
        Ok(Self {
            keys: Sender {
                failed: false,
                stream: keys,
                hidden: hidden.clone(),
            },
            frames: Receiver {
                hidden,
                stream,
                pixels,
                held: false,
            },
        })
    }
    pub fn split(self) -> (Sender, Receiver<'s>) {
        (self.keys, self.frames)
    }
    pub fn input(&mut self, event: Input) -> Result<()> {
        self.keys.input(event)
    }
    pub fn poll(&mut self, timeout: Duration) -> Result<Option<Update<'_>>> {
        self.frames.poll(timeout)
    }
    pub fn stop(self) -> Result<()> {
        let (keys, mut frames) = self.split();
        keys.stop()?;
        // Drain one outstanding frame and the stop marker, so a fixture
        // can safely reuse its original stream for a second connection.
        for _ in 0..2 {
            match frames.read_frame() {
                Ok(None) => return Ok(()),
                Ok(Some(_)) => (),
                Err(e) => return Err(e),
            }
        }
        Err(invalid("missing desktop stop marker"))
    }
}
impl Sender {
    fn request(&mut self, op: u32, a: i32, b: i32) -> Result<()> {
        if self.failed {
            return Err(io::ErrorKind::BrokenPipe.into());
        }
        let mut bytes = [0; 12];
        bytes[..4].copy_from_slice(&op.to_ne_bytes());
        bytes[4..8].copy_from_slice(&a.to_ne_bytes());
        bytes[8..].copy_from_slice(&b.to_ne_bytes());
        let result = self.stream.write_all(&bytes);
        self.failed = result.is_err();
        result
    }
    pub fn input(&mut self, event: Input) -> Result<()> {
        if self.hidden.load(Ordering::Acquire) {
            return Err(io::ErrorKind::WouldBlock.into());
        }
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
    fn query(&mut self, op: u32) -> Result<u32> {
        self.request(op, 0, 0)?;
        // A late release reply must never authorize a close on a later query.
        let result = number(&mut &self.stream);
        self.failed = result.is_err();
        result
    }
    pub fn wakeups(&mut self) -> Result<u32> {
        self.query(7)
    }
    pub fn release(&mut self) -> Result<()> {
        if self.query(6)? != 1 {
            return Err(invalid("no seat release"));
        }
        Ok(())
    }
    pub fn close_windows(&mut self) -> Result<bool> {
        Ok(self.query(8)? == 1)
    }
}
impl Receiver<'_> {
    /// Acknowledge only after all reads of the previous Update have ended.
    pub fn poll(&mut self, timeout: Duration) -> Result<Option<Update<'_>>> {
        if self.hidden.load(Ordering::Acquire) {
            return Err(io::ErrorKind::WouldBlock.into());
        }
        if self.held {
            self.stream.write_all(b"+")?;
            self.held = false;
        }
        if !wait(
            &mut [watch(self.stream.as_raw_fd())],
            timeout.as_millis().min(i32::MAX as u128) as i32,
        )? {
            return Ok(None);
        }
        if self.hidden.load(Ordering::Acquire) {
            return Err(io::ErrorKind::WouldBlock.into());
        }
        self.read_frame()?
            .map(Some)
            .ok_or(io::ErrorKind::UnexpectedEof.into())
    }
    /// On return to the desktop repaint the retained image immediately,
    /// before waiting for fresh damage. Only valid while Base holds the frame.
    pub fn retained(&self) -> Result<Update<'_>> {
        if self.hidden.load(Ordering::Acquire) || !self.held {
            return Err(io::ErrorKind::WouldBlock.into());
        }
        Ok(Update {
            pixels: &self.pixels,
            damage: vec![Rect {
                x: 0,
                y: 0,
                width: WIDTH,
                height: HEIGHT,
            }],
        })
    }
    fn read_frame(&mut self) -> Result<Option<Update<'_>>> {
        let n = number(&mut self.stream)?;
        if n == 0 {
            return Ok(None);
        }
        self.held = true;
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
        let peer = UnixStream::from(std::os::fd::OwnedFd::from(descriptor(&a, b'I', false)?));
        let mut s = &peer;
        assert_eq!(
            (number(&mut s)?, number(&mut s)?, number(&mut s)?),
            (1, 102, 1)
        );
        let mut reply = vec![];
        for field in [1, 1, 0, 1, 1] {
            word(&mut reply, field);
        }
        (&a).write_all(&reply)?;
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
    fn delayed_release_is_never_a_close_vote() -> Result<()> {
        let (stream, mut peer) = UnixStream::pair()?;
        stream.set_nonblocking(true)?;
        let mut keys = Sender {
            stream,
            hidden: Arc::default(),
            failed: false,
        };
        assert_eq!(
            keys.release().unwrap_err().kind(),
            io::ErrorKind::WouldBlock
        );
        peer.write_all(&1u32.to_ne_bytes())?;
        assert_eq!(
            keys.close_windows().unwrap_err().kind(),
            io::ErrorKind::BrokenPipe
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
