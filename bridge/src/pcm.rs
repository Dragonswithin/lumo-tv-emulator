// SPDX-License-Identifier: GPL-2.0-or-later
//! Optional desktop-to-Base data pipe. Matches Base's Form::Plain and PLAIN_RATE.
//! Exactly signed little-endian 16-bit left/right pairs, 48 kHz. No headers,
//! commands, timestamps, handles or routing. The owner chooses whether to open
//! sound at all, clocks it, applies volume and stops reading on a source switch.
//! Drop this session's reader on revocation, including any buffered tail.
use std::fs::File;
use std::io::{self, ErrorKind, PipeWriter, Read, Result};
use std::os::fd::{AsRawFd, OwnedFd};

pub const RATE: usize = 48_000;
pub const FRAME: usize = 4;
pub const BYTES: usize = RATE / 100 * FRAME; // 10 ms, under PIPE_BUF

pub struct Receiver {
    pipe: File,
    bytes: [u8; BYTES],
    used: usize,
}

pub(crate) fn pipe() -> Result<(Receiver, PipeWriter)> {
    let (r, w) = io::pipe()?;
    let pipe = File::from(OwnedFd::from(r));
    // SAFETY: newly created, unshared read end. A slow or silent producer
    // must never hold up Base's input or display jobs.
    if unsafe { libc::fcntl(pipe.as_raw_fd(), libc::F_SETFL, libc::O_NONBLOCK) } < 0 {
        return Err(io::Error::last_os_error());
    }
    Ok((
        Receiver {
            pipe,
            bytes: [0; BYTES],
            used: 0,
        },
        w,
    ))
}

impl Receiver {
    /// One bounded read per turn. WouldBlock means no full block yet. None
    /// means clean EOF. The final aligned block can be shorter than 10 ms.
    pub fn next_block(&mut self) -> Result<Option<&[u8]>> {
        let n = self.pipe.read(&mut self.bytes[self.used..])?;
        self.used += n;
        if n != 0 && self.used < BYTES {
            return Err(ErrorKind::WouldBlock.into());
        }
        if self.used == 0 {
            return Ok(None);
        }
        if !self.used.is_multiple_of(FRAME) {
            return Err(ErrorKind::UnexpectedEof.into());
        }
        let count = std::mem::take(&mut self.used);
        Ok(Some(&self.bytes[..count]))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Write;

    #[test]
    fn bounded_blocks_and_exact_stereo_tail() -> Result<()> {
        let (mut r, mut w) = pipe()?;
        assert_eq!(r.next_block().unwrap_err().kind(), ErrorKind::WouldBlock);
        let pair = [0, 128, 255, 127];
        w.write_all(&pair[..1])?;
        assert_eq!(r.next_block().unwrap_err().kind(), ErrorKind::WouldBlock);
        w.write_all(&pair[1..])?;
        w.write_all(&[0; BYTES])?;
        drop(w);
        let data = r.next_block()?.unwrap();
        assert_eq!(data.len(), BYTES);
        assert_eq!(&data[..4], &pair);
        assert_eq!(r.next_block().unwrap_err().kind(), ErrorKind::WouldBlock);
        assert_eq!(r.next_block()?, Some([0; FRAME].as_slice()));
        assert!(r.next_block()?.is_none());
        Ok(())
    }

    #[test]
    fn a_truncated_pair_is_never_played() -> Result<()> {
        let (mut r, mut w) = pipe()?;
        w.write_all(&[1; 3])?;
        drop(w);
        assert_eq!(r.next_block().unwrap_err().kind(), ErrorKind::WouldBlock);
        assert_eq!(r.next_block().unwrap_err().kind(), ErrorKind::UnexpectedEof);
        Ok(())
    }
}
