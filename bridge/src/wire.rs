// SPDX-License-Identifier: GPL-2.0-or-later
//! Single-output Wayland transport. Only client-to-server messages carry FDs.
//! We never request a keymap, clipboard, DMA-BUF or a new seat device from the
//! server. recv() deliberately discards any unexpected ancillary data.
use crate::invalid;
use std::io::{self, Read, Result};
use std::mem::{size_of, zeroed};
use std::os::fd::{AsRawFd, BorrowedFd};
use std::os::unix::net::UnixStream;
use std::path::Path;
use std::time::{Duration, Instant};

pub const DISPLAY: u32 = 1;
const REGISTRY: u32 = 2;
const SYNC: u32 = 3;
pub const SHM: u32 = 4;
pub const OUTPUT: u32 = 5;
pub const SEAT: u32 = 6;
pub const COPY: u32 = 7;
pub const POINTER_MANAGER: u32 = 8;
pub const KEYBOARD_MANAGER: u32 = 9;
pub const TOPLEVEL: u32 = 10;
const GLOBALS: [(&str, u32); 7] = [
    ("wl_shm", 1),
    ("wl_output", 1),
    ("wl_seat", 1),
    ("zwlr_screencopy_manager_v1", 3),
    ("zwlr_virtual_pointer_manager_v1", 1),
    ("zwp_virtual_keyboard_manager_v1", 1),
    ("zwlr_foreign_toplevel_manager_v1", 1),
];

pub struct Event {
    pub object: u32,
    pub op: u16,
    body: Vec<u8>,
}

impl Event {
    pub fn arg(&self, index: usize) -> Result<u32> {
        let bytes = self
            .body
            .get(4 * index..4 * index + 4)
            .ok_or_else(|| invalid("short Wayland event"))?;
        Ok(u32::from_ne_bytes(bytes.try_into().unwrap()))
    }
}

pub struct Wire {
    stream: UnixStream,
    pending: Vec<u8>,
    globals: [u32; GLOBALS.len()],
    free: Vec<u32>,
    next: u32,
    queued: std::collections::VecDeque<Event>,
}

impl Wire {
    pub fn connect(path: &Path) -> Result<Self> {
        Self::open(path, Instant::now() + Duration::from_secs(3), false)
    }
    pub fn connect_until(path: &Path, deadline: Instant) -> Result<Self> {
        Self::open(path, deadline, true)
    }
    fn open(path: &Path, deadline: Instant, windows: bool) -> Result<Self> {
        let stream = UnixStream::connect(path)?;
        stream.set_nonblocking(true)?;
        let mut wire = Self {
            stream,
            pending: vec![],
            globals: [0; GLOBALS.len()],
            free: vec![],
            next: TOPLEVEL + 1,
            queued: Default::default(),
        };
        wire.send(DISPLAY, 1, &[REGISTRY])?;
        wire.send(DISPLAY, 0, &[SYNC])?;

        loop {
            let event = wire.event(deadline)?.ok_or(io::ErrorKind::TimedOut)?;
            if event.object == SYNC {
                break;
            }
            if event.object != REGISTRY || event.op != 0 {
                continue;
            }
            let n = event.arg(1)? as usize;
            if n == 0 || n > 256 {
                return Err(invalid("bad global name"));
            }
            let Some(name) = event.body.get(8..8 + n - 1) else {
                return Err(invalid("short global name"));
            };
            for (i, (kind, min)) in GLOBALS.iter().enumerate() {
                if kind.as_bytes() == name
                    && event.arg(2 + n.div_ceil(4))? >= *min
                    && wire.globals[i] == 0
                {
                    wire.globals[i] = event.arg(0)?;
                }
            }
        }
        for (i, (name, version)) in GLOBALS.iter().enumerate() {
            if SHM + i as u32 == TOPLEVEL && !windows {
                wire.next = TOPLEVEL;
                continue;
            }
            let global = wire.globals[i];
            if global == 0 {
                return Err(io::Error::new(
                    io::ErrorKind::Unsupported,
                    format!("missing {name} v{version}"),
                ));
            }
            let mut bytes = name.as_bytes().to_vec();
            bytes.resize((bytes.len() + 1).next_multiple_of(4), 0);
            let mut args = vec![global, name.len() as u32 + 1];
            args.extend(
                bytes
                    .as_chunks::<4>()
                    .0
                    .iter()
                    .copied()
                    .map(u32::from_ne_bytes),
            );
            args.extend([*version, SHM + i as u32]);
            wire.send(REGISTRY, 0, &args)?;
        }
        Ok(wire)
    }

    pub fn id(&mut self) -> Result<u32> {
        if let Some(id) = self.free.pop() {
            return Ok(id);
        }
        if self.next >= 256 {
            return Err(invalid("Wayland object acknowledgements missing"));
        }
        self.next += 1;
        Ok(self.next - 1)
    }

    pub fn send(&self, id: u32, op: u16, args: &[u32]) -> Result<()> {
        self.request(id, op, args, None)
    }

    pub fn request(
        &self,
        id: u32,
        op: u16,
        args: &[u32],
        fd: Option<BorrowedFd<'_>>,
    ) -> Result<()> {
        let mut packet = Vec::with_capacity(8 + args.len() * 4);
        packet.extend(id.to_ne_bytes());
        let header = (((8 + args.len() * 4) as u32) << 16) | u32::from(op);
        packet.extend(header.to_ne_bytes());
        for value in args {
            packet.extend(value.to_ne_bytes());
        }
        send_raw(&self.stream, &packet, fd)
    }

    fn decode(&mut self) -> Result<Option<Event>> {
        if self.pending.len() < 8 {
            return Ok(None);
        }
        let object = u32::from_ne_bytes(self.pending[..4].try_into().unwrap());
        let header = u32::from_ne_bytes(self.pending[4..8].try_into().unwrap());
        let len = (header >> 16) as usize;
        if len < 8 || !len.is_multiple_of(4) {
            return Err(invalid("invalid Wayland event length"));
        }
        if self.pending.len() < len {
            return Ok(None);
        }
        let event = Event {
            object,
            op: header as u16,
            body: self.pending[8..len].to_vec(),
        };
        self.pending.drain(..len);
        match (object, event.op) {
            (DISPLAY, 0) => return Err(invalid("Wayland protocol error")),
            (DISPLAY, 1) => {
                let id = event.arg(0)?;
                if id > TOPLEVEL && id < self.next && !self.free.contains(&id) {
                    self.free.push(id);
                }
            }
            (REGISTRY, 1) if self.globals.contains(&event.arg(0)?) => {
                return Err(invalid("Wayland global removed"));
            }
            _ => {}
        }
        Ok(Some(event))
    }

    pub fn fd(&self) -> i32 {
        self.stream.as_raw_fd()
    }
    // Flush the final releases before freezing. Keep in-flight screencopy events.
    pub fn sync(&mut self) -> Result<()> {
        let id = self.id()?;
        self.send(DISPLAY, 0, &[id])?;
        let deadline = Instant::now() + Duration::from_millis(300);
        while self.queued.len() < 4096 {
            let e = self.receive(deadline)?.ok_or(io::ErrorKind::TimedOut)?;
            if e.object == id {
                return Ok(());
            }
            self.queued.push_back(e);
        }
        Err(invalid("too many events before seat release"))
    }
    pub fn event(&mut self, deadline: Instant) -> Result<Option<Event>> {
        if let Some(event) = self.queued.pop_front() {
            return Ok(Some(event));
        }
        self.receive(deadline)
    }
    fn receive(&mut self, deadline: Instant) -> Result<Option<Event>> {
        let mut polled = false;
        loop {
            if let Some(ev) = self.decode()? {
                return Ok(Some(ev));
            }
            let left = deadline.saturating_duration_since(Instant::now());
            if left.is_zero() && polled {
                return Ok(None);
            }
            let mut p = libc::pollfd {
                fd: self.stream.as_raw_fd(),
                events: libc::POLLIN,
                revents: 0,
            };
            let timeout = left.as_micros().div_ceil(1000).min(i32::MAX as u128) as i32;
            // SAFETY: p is the single initialized pollfd and the stream is open.
            let n = unsafe { libc::poll(&mut p, 1, timeout) };
            polled = true;
            if n < 0 {
                let e = io::Error::last_os_error();
                if e.kind() == io::ErrorKind::Interrupted {
                    continue;
                }
                return Err(e);
            }
            if n == 0 {
                return Ok(None);
            }
            let mut bytes = [0u8; 4096];
            let got = self.stream.read(&mut bytes)?;
            if got == 0 {
                return Err(io::ErrorKind::UnexpectedEof.into());
            }
            self.pending.extend_from_slice(&bytes[..got]);
        }
    }
}

pub(crate) fn send_raw(
    socket: &UnixStream,
    packet: &[u8],
    fd: Option<BorrowedFd<'_>>,
) -> Result<()> {
    let bytes = packet.len();
    let mut iov = libc::iovec {
        iov_base: packet.as_ptr().cast_mut().cast(),
        iov_len: bytes,
    };
    let mut control = [0usize; 8];
    // SAFETY: CMSG_SPACE for one int fits the aligned buffer. Both it and
    // the complete message live until the nonblocking sendmsg returns.
    let n = unsafe {
        let mut msg: libc::msghdr = zeroed();
        msg.msg_iov = &mut iov;
        msg.msg_iovlen = 1;
        if let Some(fd) = fd {
            let len = size_of::<libc::c_int>() as u32;
            msg.msg_control = control.as_mut_ptr().cast();
            msg.msg_controllen = libc::CMSG_SPACE(len) as _;
            let hdr = libc::CMSG_FIRSTHDR(&msg);
            (*hdr).cmsg_level = libc::SOL_SOCKET;
            (*hdr).cmsg_type = libc::SCM_RIGHTS;
            (*hdr).cmsg_len = libc::CMSG_LEN(len) as _;
            libc::CMSG_DATA(hdr)
                .cast::<libc::c_int>()
                .write_unaligned(fd.as_raw_fd());
        }
        libc::sendmsg(socket.as_raw_fd(), &msg, libc::MSG_NOSIGNAL)
    };
    if n < 0 {
        return Err(io::Error::last_os_error());
    }
    if n as usize != bytes {
        return Err(io::ErrorKind::WriteZero.into());
    }
    Ok(())
}

#[cfg(test)]
pub(crate) fn test_pair() -> Result<(Wire, UnixStream)> {
    let (stream, peer) = UnixStream::pair()?;
    Ok((
        Wire {
            stream,
            pending: vec![],
            globals: [0; GLOBALS.len()],
            free: vec![],
            next: TOPLEVEL + 1,
            queued: Default::default(),
        },
        peer,
    ))
}
