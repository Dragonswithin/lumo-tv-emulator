// SPDX-License-Identifier: GPL-2.0-or-later
//! One isolated child, one numeric resolver, at most two open questions.
//! A single poll loop covers both address families, including TCP fallback.
use super::Answer;
use super::packet::{self, Reply};
use std::fs::File;
use std::io::{self, Error, ErrorKind, Read, Write};
use std::mem::size_of_val;
use std::net::{IpAddr, Ipv4Addr, Ipv6Addr, SocketAddr, TcpStream, UdpSocket};
use std::os::fd::{AsRawFd, FromRawFd, OwnedFd, RawFd};
use std::time::{Duration, Instant};

const GRACE: Duration = Duration::from_millis(500);
const UDP_RETRY: [Duration; 2] = [Duration::from_millis(400), Duration::from_millis(1200)];
const MAX_ALIASES: usize = 8;
const MAX_ADDRESSES: usize = 64;

fn draw(random: &mut impl Read) -> io::Result<u16> {
    let mut bytes = [0; 2];
    random.read_exact(&mut bytes)?;
    Ok(u16::from_ne_bytes(bytes))
}

fn bind_or_connect(fd: RawFd, address: SocketAddr, connect: bool) -> io::Result<()> {
    let apply = |p, len| {
        // SAFETY: both callers supply a live, initialized sockaddr of the
        // exact size for the dedicated socket's family. Neither call retains it.
        unsafe {
            if connect {
                libc::connect(fd, p, len)
            } else {
                libc::bind(fd, p, len)
            }
        }
    };
    let rc = match address.ip() {
        IpAddr::V4(ip) => {
            // SAFETY: sockaddr_in has no pointers or invalid zero fields.
            let mut a: libc::sockaddr_in = unsafe { std::mem::zeroed() };
            a.sin_family = libc::AF_INET as _;
            a.sin_port = address.port().to_be();
            a.sin_addr.s_addr = u32::from_ne_bytes(ip.octets());
            apply((&raw const a).cast(), size_of_val(&a) as _)
        }
        IpAddr::V6(ip) => {
            // SAFETY: the pinned unicast resolver needs no scope identifier.
            let mut a: libc::sockaddr_in6 = unsafe { std::mem::zeroed() };
            a.sin6_family = libc::AF_INET6 as _;
            a.sin6_port = address.port().to_be();
            a.sin6_addr.s6_addr = ip.octets();
            apply((&raw const a).cast(), size_of_val(&a) as _)
        }
    };
    if rc < 0 {
        return Err(Error::last_os_error());
    }
    Ok(())
}

enum Socket {
    Udp(UdpSocket),
    Tcp(TcpStream),
}

fn open(server: SocketAddr, tcp: bool, random: &mut File) -> io::Result<Socket> {
    let (family, any) = if server.is_ipv4() {
        (libc::AF_INET, IpAddr::V4(Ipv4Addr::UNSPECIFIED))
    } else {
        (libc::AF_INET6, IpAddr::V6(Ipv6Addr::UNSPECIFIED))
    };
    let kind = if tcp {
        libc::SOCK_STREAM
    } else {
        libc::SOCK_DGRAM
    };
    // SAFETY: obtain a new socket. All subsequent I/O must be nonblocking.
    let raw = unsafe { libc::socket(family, kind | libc::SOCK_CLOEXEC | libc::SOCK_NONBLOCK, 0) };
    if raw < 0 {
        return Err(Error::last_os_error());
    }
    // SAFETY: unique owner of the fresh socket, including on early errors.
    let fd = unsafe { OwnedFd::from_raw_fd(raw) };
    for _ in 0..16 {
        // Uniform over the dynamic port range. Never substitute a predictable
        // port or reuse another question's socket if binding fails.
        let local = SocketAddr::new(any, 49152 | (draw(random)? & 0x3fff));
        if let Err(e) = bind_or_connect(raw, local, false) {
            if e.kind() == ErrorKind::AddrInUse {
                continue;
            }
            return Err(e);
        }
        if let Err(e) = bind_or_connect(raw, server, true)
            && !(tcp && e.raw_os_error() == Some(libc::EINPROGRESS))
        {
            return Err(e);
        }
        return Ok(if tcp {
            Socket::Tcp(fd.into())
        } else {
            Socket::Udp(fd.into())
        });
    }
    Err(ErrorKind::AddrInUse.into())
}

struct Exchange {
    socket: Socket,
    id: u16,
    out: Vec<u8>,
    sent: usize,
    first_send: Option<Instant>,
    retries: usize,
    input: Vec<u8>,
    used: usize,
}

impl Exchange {
    fn start(
        server: SocketAddr,
        name: &str,
        v6: bool,
        tcp: bool,
        random: &mut File,
    ) -> io::Result<Self> {
        let id = draw(random)?;
        let mut out = packet::question(name, v6, id)?;
        if tcp {
            let size = u16::try_from(out.len()).map_err(|_| ErrorKind::InvalidInput)?;
            out.splice(0..0, size.to_be_bytes());
        }
        Ok(Self {
            socket: open(server, tcp, random)?,
            id,
            out,
            sent: 0,
            first_send: None,
            retries: 0,
            // Allow any legal datagram. For TCP read just the length first.
            input: vec![0; if tcp { 2 } else { u16::MAX as usize }],
            used: 0,
        })
    }

    // Only a successful UDP send starts a schedule. Each new question
    // (including an alias) gets a fresh Exchange, TCP never gets a timer.
    fn retry_at(&self) -> Option<Instant> {
        Some(self.first_send? + *UDP_RETRY.get(self.retries)?)
    }

    fn watch(&self, now: Instant, wake: &mut Instant) -> libc::pollfd {
        let fd = match &self.socket {
            Socket::Udp(s) => s.as_raw_fd(),
            Socket::Tcp(s) => s.as_raw_fd(),
        };
        let mut events = if self.sent < self.out.len() {
            libc::POLLOUT
        } else {
            libc::POLLIN
        };
        if let Some(at) = self.retry_at() {
            if at > now {
                *wake = (*wake).min(at);
            } else {
                events |= libc::POLLOUT;
            }
        }
        libc::pollfd {
            fd,
            events,
            revents: 0,
        }
    }

    // At most one I/O operation per turn. A busy or unresponsive address
    // family cannot prevent the other one being serviced before its deadline.
    fn step(&mut self, peer: SocketAddr, events: i16) -> io::Result<Option<&[u8]>> {
        // Read a queued reply first even if the retry timer also fired.
        if self.sent < self.out.len() || events == libc::POLLOUT {
            let n = match &mut self.socket {
                Socket::Udp(s) => {
                    let n = s.send(&self.out)?;
                    if n != self.out.len() {
                        return Err(ErrorKind::WriteZero.into());
                    }
                    if self.first_send.is_some() {
                        self.retries += 1;
                    } else {
                        self.first_send = Some(Instant::now());
                    }
                    self.sent = n;
                    return Ok(None);
                }
                Socket::Tcp(s) => {
                    if self.sent == 0
                        && let Some(e) = s.take_error()?
                    {
                        return Err(e);
                    }
                    s.write(&self.out[self.sent..])?
                }
            };
            if n == 0 {
                return Err(ErrorKind::WriteZero.into());
            }
            self.sent += n;
            return Ok(None);
        }
        match &mut self.socket {
            Socket::Udp(s) => {
                // Also check the sender of datagrams queued between bind and connect.
                let (n, from) = s.recv_from(&mut self.input)?;
                Ok((from == peer).then_some(&self.input[..n]))
            }
            Socket::Tcp(s) => {
                let end = if self.used < 2 { 2 } else { self.input.len() };
                let n = s.read(&mut self.input[self.used..end])?;
                if n == 0 {
                    return Err(ErrorKind::UnexpectedEof.into());
                }
                self.used += n;
                if self.used == 2 {
                    let len = u16::from_be_bytes([self.input[0], self.input[1]]) as usize;
                    if len == 0 {
                        return Err(ErrorKind::InvalidData.into());
                    }
                    self.input.resize(len + 2, 0);
                }
                if self.used < self.input.len() {
                    return Ok(None);
                }
                // An unrelated frame can precede the answer on this stream.
                self.used = 0;
                Ok(Some(&self.input[2..]))
            }
        }
    }
}

struct Family {
    v6: bool,
    chain: Vec<String>,
    exchange: Option<Exchange>,
    addresses: Vec<IpAddr>,
    ttl: u32,
    complete: bool,
}

impl Family {
    fn new(name: &str, v6: bool, enabled: bool) -> Self {
        Self {
            v6,
            chain: vec![name.to_ascii_lowercase()],
            exchange: None,
            addresses: Vec::new(),
            ttl: u32::MAX,
            complete: !enabled,
        }
    }

    fn name(&self) -> &str {
        self.chain.last().unwrap()
    }

    fn ask(&mut self, server: SocketAddr, tcp: bool, random: &mut File) -> io::Result<()> {
        // A TCP fallback can be refused immediately or report the same
        // failure through SO_ERROR later. Both affect only this family.
        self.exchange = match Exchange::start(server, self.name(), self.v6, tcp, random) {
            Ok(q) => Some(q),
            Err(e)
                if matches!(
                    e.kind(),
                    ErrorKind::ConnectionRefused
                        | ErrorKind::ConnectionReset
                        | ErrorKind::NetworkUnreachable
                        | ErrorKind::HostUnreachable
                        | ErrorKind::TimedOut
                ) =>
            {
                None
            }
            Err(e) => return Err(e),
        };
        Ok(())
    }

    fn follow(&mut self, aliases: Vec<String>) -> io::Result<()> {
        for alias in aliases {
            let alias = alias.to_ascii_lowercase();
            if self.chain.len() > MAX_ALIASES || self.chain.contains(&alias) {
                return Err(ErrorKind::InvalidData.into());
            }
            self.chain.push(alias);
        }
        Ok(())
    }

    fn advance(&mut self, server: SocketAddr, random: &mut File, events: i16) -> io::Result<()> {
        let query = self.exchange.as_mut().unwrap();
        let id = query.id;
        let tcp = matches!(query.socket, Socket::Tcp(_));
        let reply = match query.step(server, events) {
            Ok(Some(bytes)) => packet::parse(bytes, self.chain.last().unwrap(), self.v6, id)?,
            Ok(None) => return Ok(()),
            Err(e) if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::Interrupted) => {
                return Ok(());
            }
            Err(e) if e.kind() == ErrorKind::InvalidData => return Err(e),
            Err(_) => Reply::Refused,
        };
        if matches!(reply, Reply::Ignore) {
            return Ok(());
        }
        self.exchange = None;
        match reply {
            Reply::Ignore => unreachable!(),
            Reply::Refused => (),
            Reply::Negative => self.complete = true,
            Reply::Truncated if tcp => return Err(ErrorKind::InvalidData.into()),
            Reply::Truncated => self.ask(server, true, random)?,
            Reply::Records {
                addresses,
                aliases,
                ttl,
            } => {
                if addresses.is_empty() && aliases.is_empty() {
                    return Err(ErrorKind::InvalidData.into());
                }
                self.follow(aliases)?;
                self.ttl = self.ttl.min(ttl);
                if addresses.is_empty() {
                    self.ask(server, false, random)?;
                } else {
                    self.addresses = addresses;
                    self.complete = true;
                }
            }
        }
        Ok(())
    }
}

fn merge([mut a, mut aaaa]: [Family; 2]) -> io::Result<Answer> {
    if a.addresses.len() + aaaa.addresses.len() > MAX_ADDRESSES
        || (!a.addresses.is_empty() && !aaaa.addresses.is_empty() && a.chain != aaaa.chain)
    {
        return Err(ErrorKind::InvalidData.into());
    }
    // Preserve every address for the guard's scope check. In particular,
    // never discard a fast private answer in favour of a public sibling.
    a.addresses.append(&mut aaaa.addresses);
    if a.addresses.is_empty() {
        let error = if a.exchange.is_some() || aaaa.exchange.is_some() {
            ErrorKind::TimedOut
        } else {
            ErrorKind::NotFound
        };
        return Err(error.into());
    }
    Ok(Answer {
        addresses: a.addresses,
        ttl: a.ttl.min(aaaa.ttl),
        complete: a.complete && aaaa.complete,
    })
}

fn deadline(until: Instant, first: Instant) -> Instant {
    until.min(first + GRACE)
}

pub(super) fn resolve(
    server: IpAddr,
    families: [bool; 2],
    name: &str,
    random: &mut File,
    mut until: Instant,
) -> io::Result<Answer> {
    if Instant::now() >= until {
        return Err(ErrorKind::TimedOut.into());
    }
    if !families.contains(&true) {
        return Err(ErrorKind::NetworkUnreachable.into());
    }
    let peer = SocketAddr::new(server, 53);
    let mut queries = [
        Family::new(name, false, families[0]),
        Family::new(name, true, families[1]),
    ];
    for query in &mut queries {
        if !query.complete {
            query.ask(peer, false, random)?;
        }
    }
    while queries.iter().any(|q| q.exchange.is_some()) {
        let now = Instant::now();
        if now >= until {
            break;
        }
        let mut wake = until;
        let mut fds = queries.each_ref().map(|q| {
            q.exchange.as_ref().map_or(
                libc::pollfd {
                    fd: -1,
                    events: 0,
                    revents: 0,
                },
                |e| e.watch(now, &mut wake),
            )
        });
        let left = wake.saturating_duration_since(Instant::now());
        let timeout = left.as_nanos().div_ceil(1_000_000).min(i32::MAX as u128) as i32;
        // SAFETY: both entries remain initialized and all active descriptors
        // belong to queries for the entire call. poll ignores negative fds.
        let n = unsafe { libc::poll(fds.as_mut_ptr(), 2, timeout) };
        if n < 0 {
            let e = Error::last_os_error();
            if e.kind() == ErrorKind::Interrupted {
                continue;
            }
            return Err(e);
        }
        for (q, p) in queries.iter_mut().zip(fds) {
            if p.revents == 0 || Instant::now() >= until {
                continue;
            }
            q.advance(peer, random, p.revents)?;
            if q.complete {
                until = deadline(until, Instant::now());
            }
        }
    }
    merge(queries)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn pair() -> [Family; 2] {
        let mut a = Family::new("host.test", false, true);
        a.addresses.push(Ipv4Addr::new(192, 0, 2, 1).into());
        a.ttl = 120;
        a.complete = true;
        [a, Family::new("host.test", true, true)]
    }

    #[test]
    fn one_reply_shortens_but_never_extends_the_deadline() {
        let now = Instant::now();
        let short = now + Duration::from_millis(40);
        assert_eq!(deadline(short, now), short);
        let long = now + Duration::from_secs(3);
        assert_eq!(deadline(long, now), now + Duration::from_millis(500));
    }

    #[test]
    fn one_family_is_usable_but_only_complete_sets_can_be_cached() -> io::Result<()> {
        let fallback = merge(pair())?;
        assert_eq!(fallback.addresses.len(), 1);
        assert!(!fallback.complete);
        let [a, mut aaaa] = pair();
        aaaa.complete = true;
        assert!(merge([a, aaaa])?.complete);
        let [mut a, mut aaaa] = pair();
        a.addresses.clear();
        a.complete = false;
        aaaa.addresses.push(Ipv6Addr::LOCALHOST.into());
        aaaa.complete = true;
        let other = merge([a, aaaa])?;
        assert_eq!(other.addresses.len(), 1);
        assert!(!other.complete);
        Ok(())
    }

    #[test]
    fn all_scopes_reach_the_guard_and_the_shortest_ttl_wins() -> io::Result<()> {
        let [a, mut aaaa] = pair();
        aaaa.complete = true;
        aaaa.ttl = 9;
        aaaa.addresses.push(Ipv6Addr::LOCALHOST.into());
        let answer = merge([a, aaaa])?;
        assert_eq!(answer.addresses.len(), 2);
        assert!(answer.complete);
        assert_eq!(answer.ttl, 9);
        Ok(())
    }

    #[test]
    fn bound_aliases_across_replies_and_compare_the_chains() -> io::Result<()> {
        let [a, mut aaaa] = pair();
        aaaa.follow(vec!["other.test".into()])?;
        assert!(aaaa.follow(vec!["HOST.test".into()]).is_err());
        for i in 1..MAX_ALIASES {
            aaaa.follow(vec![format!("alias{i}.test")])?;
        }
        assert!(aaaa.follow(vec!["one-more.test".into()]).is_err());
        aaaa.addresses.push(Ipv6Addr::LOCALHOST.into());
        aaaa.complete = true;
        assert!(merge([a, aaaa]).is_err());
        Ok(())
    }

    #[test]
    fn random_draw_must_have_two_fresh_bytes() {
        let mut source = &b"abc"[..];
        assert_eq!(draw(&mut source).unwrap(), u16::from_ne_bytes(*b"ab"));
        assert!(draw(&mut source).is_err());
    }
}
