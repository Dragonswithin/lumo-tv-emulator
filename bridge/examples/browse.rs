// SPDX-License-Identifier: GPL-2.0-or-later
//! Disposable ARM guest. See README for the six offline checks.
//! Qt selects fixed fixtures using four-byte requests. The broker owns the
//! tab lifetimes. Engine input and pictures travel directly on per-tab sockets.
use lumo_desktop::{
    browser::{self, Browser},
    session::{self, Session},
};
use std::io::{Error, ErrorKind, Read, Result, Write};
use std::os::fd::{AsRawFd, OwnedFd};
use std::os::unix::fs::MetadataExt;
use std::os::unix::net::UnixStream;
use std::path::Path;
use std::time::{Duration, Instant};
#[path = "browse/tls.rs"]
mod tls;
#[cfg(feature = "dns-fixture")]
use tls::adapter::netlab;
#[cfg(feature = "dns-fixture")]
#[path = "browse/dns_fixture.rs"]
mod dns_fixture;
#[cfg(feature = "dns-fixture")]
#[path = "browse/dns_relay.rs"]
mod dns_relay;

const START: &str = r#"
set -eu
export WAYLAND_DISPLAY=wayland-0 XDG_SESSION_TYPE=wayland XKB_DEFAULT_LAYOUT=us
export QT_QPA_PLATFORM=wayland QT_QPA_PLATFORMTHEME=lxqt QT_STYLE_OVERRIDE=Fusion
export QT_QUICK_BACKEND=software NO_AT_BRIDGE=1 QT_FONT_DPI=96
/bin/bash /usr/local/bin/lumo-session 1280 us '' 24 </dev/null >/dev/null 2>&1 &
owner=$!
for ((i=0;i<600;i++)); do
    [[ -f /run/user/lumo-ready && -S /run/user/wayland-0 ]] && break
    kill -0 "$owner"
    sleep .05
done
[[ -f /run/user/lumo-ready && -S /run/user/wayland-0 ]]
# The desktop alone for 20 s, then one browser tab for 30 s. Sampled outside.
if [[ $1 == measure ]]; then
    sleep 20
    # A background job loses stdin, which is the owner's broker channel.
    exec 3<&0
    /usr/local/bin/browser-ui <&3 3<&- 2>"$HOME/browser-log" &
    exec 3<&-
    sleep 30
    wayprobe shot "$HOME/browser.ppm"
    exit 0
fi
if [[ $1 == interactive ]]; then
    exec /usr/local/bin/browser-ui 2>"$HOME/browser-log"
fi

# Keep the driver as PID 1. Success requires every paint marker and a
# clean Qt exit, including the scroll which never goes through the broker.
export LUMO_BROWSER_TEST=1
if [[ $1 == https ]]; then export LUMO_BROWSER_TLS=1; fi
coproc KEYBOARD { exec wayprobe keys; }
read -r -t 5 -u "${KEYBOARD[0]}" ready
[[ $ready == ready ]]
exec 3<&0
/usr/local/bin/browser-ui <&3 3<&- 2>"$HOME/browser-log" &
ui=$!
exec 3<&- </dev/null >"$HOME/browser-check" 2>&1
check() {
    echo "waiting for $1"
    for ((i=0;i<450;i++)); do
        [[ -f /run/user/browser.phase && $(</run/user/browser.phase) == "$1" ]] && return 0
        if [[ $1 == *" loading" ]] && grep -q "^paint=$1 " "$HOME/browser-log"; then return 0; fi
        if [[ $1 != *" failed" && -s /run/user/browser.phase &&
              $(</run/user/browser.phase) == "${1% *} failed" ]]; then break; fi
        kill -0 "$ui"
        sleep .05
    done
    echo "timeout last paint=$(</run/user/browser.phase)"
    grep -v '^rect ' "$HOME/browser-log" | tail -25
    wayprobe shot "$HOME/browser-timeout.ppm"
    exit 1
}
key() {
    local result
    printf '%s\n' "$1" >&"${KEYBOARD[1]}"
    read -r -t 5 -u "${KEYBOARD[0]}" result
    [[ $result == ok ]]
}
if [[ $1 == net-twice ]]; then
    check '0 1 failed'
    [[ $(grep -c '^request=R ' "$HOME/browser-log") == 1 ]]
    echo 'The second network loss stopped the tab'
    key ctrl+w
    wait "$ui"
    exit 0
fi
check '0 1 ready'
# Give the browser, not a newly mapped panel or desktop icon, keyboard focus.
wayprobe click 430 380
sleep .25
if [[ $1 == cache || $1 == shortage ]]; then
    if [[ $1 == cache ]]; then
        key ctrl+l
        for letter in p r e s s u r e; do key "$letter"; done
        key Return
        check '0 2 ready'
        key Left
        check '0 2 held'
        sleep 2
        wayprobe scroll 620 365 3 6
        check '0 2 scrolled'
        key ctrl+t
        check '1 1 ready'
        key Down
        check '1 1 scrolled'
    else
        # This test runs an external bounded allocator. A new tab must
        # be refused after the first page has stopped under real pressure.
        check '0 1 full'
        key ctrl+t
        check '1 1 full'
    fi
    key ctrl+w
    key ctrl+w
    wait "$ui"
    exit 0
fi
if [[ $1 == net-before || $1 == net-after ]]; then
    if [[ $1 == net-before ]]; then
        [[ $(grep -c '^request=R ' "$HOME/browser-log") == 1 ]]
        ! grep -q '^paint=0 1 failed' "$HOME/browser-log" || exit 1
        echo 'One silent restart before paint'
    else
        # Only the disposable fault fixture consumes this empty marker.
        (set -C; : >"$HOME/Downloads/after-paint")
        check '0 1 failed'
        [[ ! -e $HOME/Downloads/after-paint ]]
        ! grep -q '^request=R ' "$HOME/browser-log" || exit 1
        key ctrl+r
        check '0 2 ready'
        echo 'Stopped after paint and recovered on manual Reload'
    fi
    key ctrl+w
    wait "$ui"
    exit 0
fi
if [[ $1 == loss ]]; then
    # This test closes the broker stream once the first tab has painted.
    key ctrl+t
    for ((i=0;i<80;i++)); do
        if grep -q '^broker-lost reason=broker-eof' "$HOME/browser-log"; then break; fi
        sleep .025
    done
    grep -q '^broker-lost reason=broker-eof' "$HOME/browser-log"
    sleep .18
    wayprobe shot "$HOME/browser-lost.ppm"
    rc=0
    wait "$ui" || rc=$?
    [[ $rc == 2 ]]
    echo "broker loss shown, Qt closed"
    exit 0
fi
if [[ $1 == https ]]; then
    key ctrl+l
    for k in s e c u r e; do key "$k"; done
    key Return
    check '0 2 ready'
    sleep 1
    wayprobe shot "$HOME/browser-tls.ppm"
    key ctrl+r
    check '0 3 return'
    echo 'TLS page restored a synthetic cookie from the previous process'
    key ctrl+w
    wait "$ui"
    exit 0
fi
if [[ $1 == gestures || $1 == edit-* ]]; then
    set -o pipefail
    # Check synthetic markers in the composited output. Keep the PPM on
    # the pipe and report only pixel counts, never text or clipboard data.
    pixels() {
        wayprobe shot - | perl -e '
            local $/;
            my $p = <STDIN>;
            $p =~ s/\AP6\n1280 720\n255\n// or exit 2;
            length($p) == 1280 * 720 * 3 or exit 2;
            sub count {
                my $rgb = pack("H*", shift);
                my $n = 0;
                for (my $i = index($p, $rgb); $i >= 0; $i = index($p, $rgb, $i+1)) {
                    ++$n unless $i % 3;
                }
                return $n;
            }
            exit 3 if $ARGV[0] ne "d03457" && count("d03457") > 100;
            print count($ARGV[0]), "\n";
        ' "$1"
    }
    marker() {
        local i n
        for ((i=0;i<24;i++)); do
            sleep .1
            n=$(pixels "$1") || return 1
            if ((n >= $2 && n <= ${3:-921600})); then echo "$n"; return 0; fi
        done
        echo "missing marker $1, last count $n" >&2
        return 1
    }
    desk() {
        key ctrl+l
        for k in d e s k; do key "$k"; done
        key Return
    }
    # Offline fixture only. Existing files are never opened or replaced.
    shopt -s nullglob
    [[ -d $HOME/Downloads && ! -L $HOME/Downloads ]]
    before=("$HOME"/Downloads/Page-??????.html)
    desk
    check '0 2 ready'
    marker 12a961 100
    if [[ $1 == edit-* ]]; then
        source /usr/local/bin/browser-edit "${1#edit-}"
        key ctrl+w
        wait "$ui"
        exit 0
    fi
    # Enter the same name again, without replacing the page or its selection.
    # The page turns permanently red if an address letter reaches it.
    desk
    sleep .3
    check '0 2 ready'
    marker 12a961 100
    key ctrl+c
    sleep 1
    marker 12a961 100
    key Delete
    marker e1aa37 100
    key ctrl+v
    size=$(marker 1864b3 100)
    echo 'address isolated, spontaneous clipboard denied, explicit copy and paste matched'

    start=$(wc -l <"$HOME/browser-log")
    key Down
    marker 8a37df 8
    awk -v start="$start" 'NR>start && /^rect slot=0 / && $4=="bytes=160" {ok=1}
        END {exit !ok}' "$HOME/browser-log"
    echo 'cursor 2x20 pixels, 160 bytes'
    key ctrl+equal
    zoomed=$(marker 1864b3 $((size * 110 / 100)))
    key ctrl+0
    restored=$(marker 1864b3 $((size - 5)) $((size + 5)))
    echo "zoom marker pixels $size $zoomed $restored"

    files=("$HOME"/Downloads/Page-??????.html)
    ((${#files[@]} == ${#before[@]}))
    key ctrl+s
    saved=0
    for ((i=0;i<100;i++)); do
        sleep .05
        files=("$HOME"/Downloads/Page-??????.html)
        if ((${#files[@]} != ${#before[@]} + 1)); then continue; fi
        for file in "${files[@]}"; do
            for old in "${before[@]}"; do [[ $file == "$old" ]] && continue 2; done
            [[ -f $file && ! -L $file && -r $file ]] || continue
            if grep -Fq 'Lumo sample' "$file"; then saved=1; break 2; fi
        done
    done
    ((saved))
    echo 'one explicit sample download verified'
    key d
    marker d03457 100
    echo 'control page detected directly typed letter'
    key ctrl+w
    wait "$ui"
    exit 0
fi
key ctrl+t
check '1 1 loading'
if [[ $1 == start ]]; then
    check '1 1 ready'
    sleep .25
    wayprobe shot "$HOME/browser.ppm"
    key ctrl+w
    check '0 1 ready'
    key ctrl+w
    wait "$ui"
    echo 'both tabs ready and closed'
    exit 0
fi
if [[ $1 == test ]]; then
    key Escape
    check '1 1 stopped'
    key ctrl+r
    check '1 2 ready'
    sleep .25
    wayprobe shot "$HOME/browser.ppm"
    key ctrl+1
    check '0 1 ready'
    sleep .4
    key ctrl+2
    check '1 2 failed'
    sleep .25
    wayprobe shot "$HOME/browser-dead.ppm"
else
    check '1 1 ready'
    key ctrl+l
    for letter in p r e s s u r e; do key "$letter"; done
    key Return
    check '1 2 ready'
    sleep .4
    if [[ $1 == burst ]]; then key Right; else key Down; fi
    check '1 2 full'
    sleep .25
    wayprobe shot "$HOME/browser-full.ppm"
fi
key ctrl+1
first=1
if [[ $1 == grow ]]; then first=2; fi
check "0 $first ready"
sleep .4
key Down
check "0 $first scrolled"
echo 'surviving tab painted a later scroll position'
key ctrl+w
if [[ $1 == test ]]; then
    check '1 2 failed'
else
    check '1 2 full'
    key ctrl+r
    check '1 3 ready'
fi
key ctrl+w
wait "$ui"
"#;

const PAGES: [&str; 6] = ["plain", "medium", "heavy", "pressure", "desk", "secure"];
const NET_LOST: i32 = 82;
const WEB_LOST: i32 = 83;
const BAD_CERTIFICATE: i32 = 30;

// Reject an unset clock before any HTTPS worker or name lookup. The
// integration must also consult the TV's last time synchronization state.
fn clock_set(time: std::time::SystemTime) -> bool {
    time.duration_since(std::time::UNIX_EPOCH)
        .is_ok_and(|t| t.as_secs() >= 1_767_225_600) // 2026-01-01 UTC
}

enum Notice {
    FrameTimeout,
    Dead,
    Clock,
    Certificate,
    NetLost,
    Full,
    Sleep,
    Trim,
    Live(OwnedFd),
}

fn notify(mut ui: &UnixStream, id: usize, generation: u8, event: Notice) -> Result<()> {
    let (tag, socket) = match event {
        Notice::FrameTimeout => (b"FRAM", None),
        Notice::Dead => (b"DEAD", None),
        Notice::Clock => (b"TIME", None),
        Notice::Certificate => (b"CERT", None),
        Notice::NetLost => (b"NLOS", None),
        Notice::Full => (b"FULL", None),
        Notice::Sleep => (b"SLEP", None),
        Notice::Trim => (b"TRIM", None),
        Notice::Live(fd) => (b"LIVE", Some(fd)),
    };
    let mut bytes = [id as u8, generation, 0, 0, 0, 0];
    bytes[2..].copy_from_slice(tag);
    let mut tail = &bytes[..];
    if let Some(fd) = socket {
        let mut data = libc::iovec {
            iov_base: bytes.as_ptr().cast_mut().cast(),
            iov_len: bytes.len(),
        };
        let mut control = [0usize; 8];
        // SAFETY: aligned space for one SCM_RIGHTS int, all buffers and the
        // descriptor remain live through sendmsg. A partial stream write
        // has already transferred the FD. Only its byte suffix is retried.
        unsafe {
            let mut msg: libc::msghdr = std::mem::zeroed();
            msg.msg_iov = &mut data;
            msg.msg_iovlen = 1;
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
            loop {
                let n = libc::sendmsg(ui.as_raw_fd(), &msg, libc::MSG_NOSIGNAL);
                if n > 0 {
                    tail = &bytes[n as usize..];
                    break;
                }
                if n == 0 {
                    return Err(ErrorKind::WriteZero.into());
                }
                let error = Error::last_os_error();
                if error.kind() != ErrorKind::Interrupted {
                    return Err(error);
                }
            }
        }
    }
    ui.write_all(tail)?;
    println!(
        "tab={id} generation={generation} {}",
        String::from_utf8_lossy(tag)
    );
    Ok(())
}

// Only a new, validated fixture GET earns a retry. Qt can accept or
// decline the offer but cannot change its destination or supply a body.
#[derive(Default)]
enum Retry {
    #[default]
    None,
    Fresh(&'static str),
    Offered(&'static str),
}

#[derive(Default)]
struct Tab<'a> {
    live: Option<Browser<'a>>,
    server: Option<tls::Server>,
    open: bool,
    generation: u8,
    retry: Retry,
}

impl<'a> Tab<'a> {
    fn stop(&mut self) -> Result<bool> {
        #[cfg(feature = "dns-fixture")]
        if self.generation == 2
            && let Some(child) = &self.live
        {
            eprintln!("dns tab at close {:?}", child.usage()?);
        }
        self.retry = Retry::None;
        self.server.take();
        if let Some(mut child) = self.live.take() {
            child.stop_now()?;
            return Ok(child.pressure_stopped());
        }
        Ok(false)
    }

    fn ended(&mut self, code: Option<i32>, pressure: bool) -> Result<Notice> {
        let retry = std::mem::take(&mut self.retry);
        // Join the monitor and release the slot before even offering a
        // restart. A late memory event takes precedence over the exit code.
        let final_pressure = self.stop()?;
        if pressure || final_pressure {
            return Ok(Notice::Full);
        }
        if code == Some(BAD_CERTIFICATE) {
            return Ok(Notice::Certificate);
        }
        if let (Some(NET_LOST), Retry::Fresh(name)) = (code, retry) {
            self.retry = Retry::Offered(name);
            return Ok(Notice::NetLost);
        }
        Ok(Notice::Dead)
    }

    fn take_offer(&mut self, generation: u8) -> Option<&'static str> {
        if self.open
            && self.generation == generation
            && self.live.is_none()
            && let Retry::Offered(name) = self.retry
        {
            self.retry = Retry::None;
            return Some(name);
        }
        None
    }

    fn launch(&mut self, owner: &'a Session, root: &Path, run: Run, name: &str) -> Result<Notice> {
        if name == "secure" && !clock_set(std::time::SystemTime::now()) {
            self.retry = Retry::None;
            return Ok(Notice::Clock);
        }
        // Lower only this guest control's hard limit below the 96 MiB
        // sampled threshold. The sampler cannot produce a false pass.
        let child = if run == Run::Burst && name == "pressure" && self.generation == 2 {
            Browser::connect_capped(owner, root, name, 80)
        } else if matches!(run, Run::Pressure | Run::Burst) {
            Browser::connect_capped(owner, root, name, 128)
        } else {
            Browser::connect(owner, root, name)
        };
        let (child, socket) = match child {
            Ok(pair) => pair,
            Err(e) => {
                self.retry = Retry::None;
                if e.kind() == ErrorKind::OutOfMemory {
                    return Ok(Notice::Full);
                }
                eprintln!("tab open failed {e}");
                return Ok(Notice::Dead);
            }
        };
        let pid = child.pid();
        self.live = Some(child);
        if name == "secure" {
            match tls::launch(pid) {
                Ok(server) => {
                    self.server = Some(server);
                    println!("TLS server ready in tab namespace");
                }
                Err(e) => {
                    eprintln!("TLS server failed {e}");
                    return self.ended(None, false);
                }
            }
        }
        Ok(Notice::Live(socket))
    }
}

#[derive(Clone, Copy, PartialEq)]
enum Run {
    Interactive,
    Crash,
    Pressure,
    Grow,
    Cache,
    Shortage,
    Burst,
    Gestures,
    Edit(&'static str),
    NetLoss(&'static str),
    Https,
    Start,
    /// `Start`, with the desktop paused twice while the first frame is due.
    Pauses,
    /// The desktop alone, then one tab, held still for memory samples.
    Measure,
    Loss,
}

// Test only. Keep recent charges until the first observed kernel notification.
// Measure a lower bound on the rise within one 50 ms sampler interval.
#[derive(Default)]
struct Burst {
    recent: std::collections::VecDeque<(Instant, u64)>,
    observed: bool,
}

impl Burst {
    fn sample(&mut self, child: &Browser<'_>) -> Result<()> {
        if self.observed {
            return Ok(());
        }
        let start = Instant::now();
        let usage = child.usage()?;
        if !child.kernel_pressure()? {
            self.recent.push_back((start, usage.anon_bytes));
            while self
                .recent
                .front()
                .is_some_and(|(t, _)| t.elapsed() >= Duration::from_millis(50))
            {
                self.recent.pop_front();
            }
            return Ok(());
        }
        self.observed = true;
        let now = Instant::now();
        let mut samples = self
            .recent
            .iter()
            .copied()
            .filter(|(t, _)| now.duration_since(*t) < Duration::from_millis(50));
        let (at, rss) = samples
            .next()
            .ok_or_else(|| Error::other("no sub-50 ms burst sample"))?;
        let high = samples
            .map(|(_, bytes)| bytes)
            .max()
            .unwrap_or(rss)
            .max(usage.anon_bytes);
        println!(
            "kernel OOM, RSS {rss} to {high}, peak charge={} interval_us={}",
            usage.peak_bytes,
            now.duration_since(at).as_micros()
        );
        if high <= rss {
            return Err(Error::other("no RSS rise within 50 ms of the kernel event"));
        }
        Ok(())
    }
}

// Inspect only our live monitors in the private guest. Check the namespaces
// while both pages are ready, before deliberately ending the second one.
fn isolated(owner: &Session, tabs: &[Tab<'_>]) -> Result<()> {
    let mut ids = vec![std::fs::metadata("/proc/self/ns/net")?.ino()];
    let pids = std::iter::once(owner.monitor_id()).chain(
        tabs.iter()
            .filter_map(|tab| tab.live.as_ref().map(Browser::pid)),
    );
    for (index, pid) in pids.enumerate() {
        let dir = format!("/proc/{pid}");
        let id = std::fs::metadata(format!("{dir}/ns/net"))?.ino();
        let routes = std::fs::read_to_string(format!("{dir}/net/route"))?;
        if let Some(other) = ids.iter().position(|old| *old == id) {
            return Err(Error::other(format!(
                "namespace {} reused by {}",
                other,
                index + 1
            )));
        }
        // The guest's inactive namespace can expose a zero-byte route
        // table. Require a positive device inventory as a separate witness.
        let devices = std::fs::read_to_string(format!("{dir}/net/dev"))?;
        let mut loopback = false;
        for line in devices.lines().skip(2) {
            match line.split_once(':').map(|(name, _)| name.trim()) {
                Some("lo") if !loopback => loopback = true,
                Some("sit0") => (),
                _ => return Err(Error::other("unexpected interface in private namespace")),
            }
        }
        if !loopback
            || !(routes.is_empty() || (routes.lines().count() == 1 && routes.starts_with("Iface")))
        {
            return Err(Error::other(format!(
                "network {index} loopback={loopback} route lines={}",
                routes.lines().count()
            )));
        }
        ids.push(id);
    }
    if ids.len() != 4 {
        return Err(Error::other("missing live tab for isolation check"));
    }
    println!(
        "guest, desktop and two tabs have distinct network namespaces, no desktop or tab IPv4 route"
    );
    Ok(())
}

fn sleep_tab(ui: &UnixStream, tabs: &mut [Tab<'_>], id: usize) -> Result<()> {
    let full = tabs[id].stop()?;
    notify(
        ui,
        id,
        tabs[id].generation,
        if full { Notice::Full } else { Notice::Sleep },
    )
}

fn balance(ui: &UnixStream, tabs: &mut [Tab<'_>], active: usize) -> Result<()> {
    let pressing = tabs[active]
        .live
        .as_ref()
        .is_some_and(Browser::needs_memory);
    for id in 0..tabs.len() {
        if id != active
            && tabs[id]
                .live
                .as_ref()
                .is_some_and(|tab| pressing || tab.needs_memory())
        {
            sleep_tab(ui, tabs, id)?;
        }
    }
    if let Some(tab) = &mut tabs[active].live {
        let notice = match tab.balance_visible() {
            Ok(false) => return Ok(()),
            Ok(true) => Notice::Trim,
            Err(_) => {
                tabs[active].stop()?;
                Notice::Full
            }
        };
        notify(ui, active, tabs[active].generation, notice)?;
    }
    Ok(())
}

fn frame_expired(armed: Instant, visible_since: Option<Instant>, now: Instant) -> bool {
    visible_since.is_some_and(|t| now.duration_since(t.max(armed)) >= Duration::from_secs(2))
}

fn drive(owner: &Session, root: &Path, run: Run) -> Result<()> {
    let mut ui = owner.channel();
    // A fixed-size command or acknowledgement must complete promptly,
    // even if a frontend stops reading or sends just part of a request.
    ui.set_read_timeout(Some(Duration::from_secs(2)))?;
    ui.set_write_timeout(Some(Duration::from_secs(2)))?;
    let mut tabs: [Tab; 3] = Default::default();
    let mut active = 0;
    let (mut stopped, mut crashed, mut full) = (false, false, false);
    let mut desk = false;
    let start = Instant::now();
    let mut queued = 0;
    let mut burst = Burst::default();
    let mut reached_max = false;
    let mut shortage_started = false;
    let mut frame_watch: Option<(u8, Instant)> = None;
    // Freeze, resume, freeze, resume: each delay follows the previous step
    // and the first one follows the first frame request. Both pauses last
    // longer than the two seconds a frame may take on screen.
    const PAUSE_MS: [u64; 4] = [15, 2200, 220, 2200];
    let mut pause: Option<(usize, Instant)> = None;
    loop {
        if run != Run::Interactive && start.elapsed() > Duration::from_secs(160) {
            return Err(ErrorKind::TimedOut.into());
        }
        let mut control = libc::pollfd {
            fd: ui.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        };
        let timing = run == Run::Burst && tabs[1].generation == 2 && tabs[1].live.is_some();
        // SAFETY: one initialized poll descriptor for the borrowed stream.
        let n = unsafe { libc::poll(&mut control, 1, if timing { 5 } else { 50 }) };
        if n < 0 {
            let error = Error::last_os_error();
            if error.kind() == ErrorKind::Interrupted {
                continue;
            }
            return Err(error);
        }
        if n != 0 {
            let mut request = [0; 4];
            ui.read_exact(&mut request)?;
            let [op, raw, generation, arg] = request;
            // Slot 255 has no page. The Qt window can arm one deadline,
            // or disarm only the generation it started. No descriptor.
            if op == b'W' && raw == u8::MAX && arg <= 1 {
                if arg == 1 {
                    frame_watch = Some((generation, Instant::now()));
                    if run == Run::Pauses && pause.is_none() {
                        pause = Some((0, Instant::now()));
                    }
                } else if frame_watch.is_some_and(|(g, _)| g == generation) {
                    frame_watch = None;
                }
                continue;
            }
            let id = usize::from(raw);
            if id >= tabs.len() || !b"OACSRD".contains(&op) {
                return Err(ErrorKind::InvalidData.into());
            }
            if op == b'O' {
                if generation != tabs[id].generation.wrapping_add(1) {
                    continue;
                }
            } else if !tabs[id].open || generation != tabs[id].generation {
                continue;
            }
            println!(
                "request {} tab={id} generation={generation}",
                char::from(op)
            );
            match op {
                b'O' => {
                    if run == Run::Loss && id == 1 {
                        println!("check broker loss after first tab");
                        ui.shutdown(std::net::Shutdown::Both)?;
                        return Ok(());
                    }
                    let name = PAGES.get(usize::from(arg)).ok_or(ErrorKind::InvalidInput)?;
                    if *name == "secure" && run != Run::Https {
                        return Err(ErrorKind::PermissionDenied.into());
                    }
                    if matches!(run, Run::Gestures | Run::Edit(_)) {
                        match (id, generation, *name) {
                            (0, 1, "medium") if !desk => (),
                            (0, 2, "desk") if !desk => desk = true,
                            _ => return Err(Error::other("unexpected gesture navigation")),
                        }
                    }
                    tabs[id].stop()?;
                    // Never promise more than 256 MiB in the parent. A grown
                    // page must retire before the next 128 MiB reservation.
                    if let Some(old) = tabs
                        .iter()
                        .position(|t| t.live.as_ref().is_some_and(Browser::expanded))
                    {
                        sleep_tab(ui, &mut tabs, old)?;
                    }
                    if tabs.iter().filter(|t| t.live.is_some()).count() == 2 {
                        let old = (0..tabs.len())
                            .find(|&i| i != active && tabs[i].live.is_some())
                            .ok_or(ErrorKind::InvalidData)?;
                        sleep_tab(ui, &mut tabs, old)?;
                    }
                    active = id;
                    let tab = &mut tabs[id];
                    tab.open = true;
                    tab.generation = generation;
                    tab.retry = Retry::Fresh(name);
                    let mut notice = tab.launch(owner, root, run, name)?;
                    // A foreground open can release an older reservation.
                    // A retry in the background cannot displace a live tab.
                    if matches!(notice, Notice::Full)
                        && let Some(old) = tabs.iter().position(|t| t.live.is_some())
                    {
                        sleep_tab(ui, &mut tabs, old)?;
                        tabs[id].retry = Retry::Fresh(name);
                        notice = tabs[id].launch(owner, root, run, name)?;
                    }
                    // A worker admitted by mistake could also paint Full
                    // later. Check the admission decision before notifying Qt.
                    if run == Run::Shortage
                        && id == 1
                        && (!shortage_started
                            || !matches!(notice, Notice::Full)
                            || tabs[id].live.is_some())
                    {
                        return Err(Error::other("new tab admitted during shortage"));
                    }
                    notify(ui, id, generation, notice)?;
                }
                b'R' | b'D' => {
                    let Some(name) = tabs[id].take_offer(generation) else {
                        continue;
                    };
                    // A new tab can claim the slot while Qt decides. Never
                    // evict it or change the current selection for a retry.
                    if op == b'D'
                        || arg != 0
                        || tabs
                            .iter()
                            .any(|t| t.live.as_ref().is_some_and(Browser::expanded))
                        || tabs.iter().filter(|t| t.live.is_some()).count() >= 2
                    {
                        notify(ui, id, generation, Notice::Dead)?;
                    } else {
                        println!("retry tab={id} generation={generation} reason=net-before-frame");
                        let notice = tabs[id].launch(owner, root, run, name)?;
                        notify(ui, id, generation, notice)?;
                    }
                }
                b'A' => {
                    active = id;
                    if run == Run::Crash && id == 0 && stopped && !crashed && tabs[1].live.is_some()
                    {
                        isolated(owner, &tabs)?;
                        tabs[1].stop()?;
                        notify(ui, 1, tabs[1].generation, Notice::Dead)?;
                        crashed = true;
                    }
                }
                b'C' | b'S' => {
                    tabs[id].stop()?;
                    if op == b'S' {
                        stopped |= id == 1;
                    } else {
                        tabs[id].open = false;
                        if !tabs.iter().any(|t| t.open) {
                            break;
                        }
                    }
                }
                _ => unreachable!(),
            }
        }
        // Qt writes Close before dropping its page socket. Stopping the
        // previous tab can take long enough for a second Close to arrive.
        // Drain those requests before diagnosing worker EOF or reading
        // retired cgroup counters. Bound the batch for a busy frontend.
        if n != 0 && queued < 32 {
            // SAFETY: the same borrowed stream remains open.
            if unsafe { libc::poll(&mut control, 1, 0) } > 0 && control.revents & libc::POLLIN != 0
            {
                queued += 1;
                continue;
            }
        }
        queued = 0;
        if let Some((step, since)) = pause
            && step < PAUSE_MS.len()
            && since.elapsed() >= Duration::from_millis(PAUSE_MS[step])
        {
            if step % 2 == 0 {
                owner.freeze()?;
            } else {
                owner.resume()?;
            }
            eprintln!("pause step={} visible={}", step + 1, owner.visible());
            pause = Some((step + 1, Instant::now()));
        }
        if let Some((serial, armed)) = frame_watch
            && frame_expired(armed, owner.visible_since(), Instant::now())
        {
            frame_watch = None;
            notify(ui, u8::MAX.into(), serial, Notice::FrameTimeout)?;
        }
        if matches!(run, Run::Cache | Run::Shortage) {
            let snapshot = session::memory_sample().ok_or(ErrorKind::InvalidData)?;
            eprintln!(
                "headroom ms={} free={} available={}",
                start.elapsed().as_millis(),
                snapshot.free,
                snapshot.available
            );
            if run == Run::Shortage
                && !shortage_started
                && tabs[0].live.is_some()
                && start.elapsed() >= Duration::from_secs(12)
            {
                std::fs::File::create_new("/data/cache-lab-now")?;
                shortage_started = true;
            }
        }
        if owner.visible() {
            balance(ui, &mut tabs, active)?;
        }
        if run == Run::Grow && tabs[1].generation == 2 {
            reached_max |= tabs[1].live.as_ref().is_some_and(|b| b.limit_mib() == 256);
        }
        if run == Run::Cache && tabs[0].generation == 2 {
            reached_max |= tabs[0].live.as_ref().is_some_and(|b| b.limit_mib() == 256);
        }
        if timing && let Some(child) = &tabs[1].live {
            burst.sample(child)?;
        }
        for (id, tab) in tabs.iter_mut().enumerate() {
            if let Some(child) = &mut tab.live
                && let Some(status) = child.poll()?
            {
                let pressure = child.pressure_stopped();
                let check_burst = run == Run::Burst && id == 1 && tab.generation == 2;
                if check_burst {
                    burst.sample(child)?;
                }
                println!("tab={id} ended {status}");
                if pressure {
                    println!("tab={id} pressure usage={:?}", child.usage());
                }
                let notice = tab.ended(status.code(), pressure)?;
                if matches!(notice, Notice::Full) {
                    full |= id == 1;
                } else {
                    match status.code() {
                        Some(NET_LOST) => println!("tab={id} reason=net-lost"),
                        Some(WEB_LOST) => println!("tab={id} reason=web-lost"),
                        _ => (),
                    }
                }
                if check_burst
                    && !matches!(notice, Notice::NetLost)
                    && (!burst.observed || !matches!(notice, Notice::Full))
                {
                    return Err(Error::other("missing kernel memory stop"));
                }
                notify(ui, id, tab.generation, notice)?;
            }
        }
    }
    if (run == Run::Crash && !crashed)
        || (matches!(run, Run::Grow | Run::Cache) && !reached_max)
        || (run == Run::Shortage && !shortage_started)
        || (matches!(run, Run::Pressure | Run::Burst | Run::Grow) && !full)
    {
        return Err(Error::other("missing tab lifecycle control"));
    }
    if matches!(run, Run::Gestures | Run::Edit(_)) && !desk {
        return Err(Error::other("missing gesture fixture"));
    }
    Ok(())
}

fn main() -> Result<()> {
    #[cfg(feature = "dns-fixture")]
    match std::env::args().nth(1).as_deref() {
        Some("--desktop-lookup") => return lumo_desktop::network::dns::worker(),
        Some("--local-dns-relay") => return dns_relay::relay(),
        _ => {}
    }
    #[cfg(feature = "relay-fixture")]
    if std::env::args_os()
        .skip(1)
        .eq([std::ffi::OsStr::new("--local-relay-fixture")])
    {
        return tls::adapter::run();
    }
    browser::supervise()?;
    session::supervise()?;
    let args: Vec<_> = std::env::args().collect();
    let run = match args.get(3).map(String::as_str) {
        None => Run::Interactive,
        Some("--test") => Run::Crash,
        Some("--pressure") => Run::Pressure,
        Some("--grow") => Run::Grow,
        Some("--cache") => Run::Cache,
        Some("--shortage") => Run::Shortage,
        Some("--burst") => Run::Burst,
        Some("--gestures") => Run::Gestures,
        Some("--edit-escape") => Run::Edit("edit-escape"),
        Some("--edit-cut") => Run::Edit("edit-cut"),
        Some("--edit-limit") => Run::Edit("edit-limit"),
        Some("--edit-click") => Run::Edit("edit-click"),
        Some("--edit-keys") => Run::Edit("edit-keys"),
        Some("--net-before") => Run::NetLoss("net-before"),
        Some("--net-after") => Run::NetLoss("net-after"),
        Some("--net-twice") => Run::NetLoss("net-twice"),
        Some("--https") => Run::Https,
        Some("--start") => Run::Start,
        Some("--pauses") => Run::Pauses,
        Some("--measure") => Run::Measure,
        Some("--loss") => Run::Loss,
        _ => return Err(ErrorKind::InvalidInput.into()),
    };
    if !(3..=4).contains(&args.len())
        || args[1] != "/data/browser-root"
        || args[2] != "/data/desktop"
    {
        return Err(ErrorKind::InvalidInput.into());
    }
    let mode = match run {
        Run::Interactive => "interactive",
        Run::Crash => "test",
        Run::Pressure => "pressure",
        Run::Grow => "grow",
        Run::Cache => "cache",
        Run::Shortage => "shortage",
        Run::Burst => "burst",
        Run::Gestures => "gestures",
        Run::Edit(case) => case,
        Run::NetLoss(case) => case,
        Run::Https => "https",
        Run::Start | Run::Pauses => "start",
        Run::Measure => "measure",
        Run::Loss => "loss",
    };
    let mut owner = Session::spawn(
        Path::new(&args[2]),
        session::BROWSER_SESSION_MIB,
        &["/bin/bash", "-c", START, "browse", mode],
    )?;
    if let Err(error) = drive(&owner, Path::new(&args[1]), run) {
        eprintln!("first broker error {error:?}");
        let _ = owner.channel().shutdown(std::net::Shutdown::Both);
        // Let Qt show its message before the session guard is retired.
        let end = Instant::now() + Duration::from_secs(2);
        while Instant::now() < end && matches!(owner.try_wait(), Ok(None)) {
            std::thread::sleep(Duration::from_millis(25));
        }
        return Err(error);
    }
    // On scripted runs the unprivileged driver must finish all assertions.
    // Closing the last tab alone is not evidence of a successful scroll.
    let end = Instant::now() + Duration::from_secs(8);
    while let Some(remaining) = end.checked_duration_since(Instant::now()) {
        if let Some(status) = owner.try_wait()? {
            return if status.success() {
                Ok(())
            } else {
                Err(Error::other(format!("desktop {status}")))
            };
        }
        std::thread::sleep(remaining.min(Duration::from_millis(25)));
    }
    Err(ErrorKind::TimedOut.into())
}

#[cfg(test)]
mod tests {
    #[test]
    fn unset_clock_blocks_https() {
        use std::time::{Duration, UNIX_EPOCH};
        assert!(!super::clock_set(UNIX_EPOCH));
        assert!(!super::clock_set(
            UNIX_EPOCH + Duration::from_secs(1_767_225_599)
        ));
        assert!(super::clock_set(
            UNIX_EPOCH + Duration::from_secs(1_767_225_600)
        ));
    }
    use super::*;

    #[test]
    fn first_frame_needs_two_continuous_seconds_on_screen() {
        let start = Instant::now();
        let at = |ms| start + Duration::from_millis(ms);
        assert!(!frame_expired(at(500), Some(start), at(2499)));
        assert!(frame_expired(at(500), Some(start), at(2500)));
        assert!(!frame_expired(start, None, at(3100)));
        assert!(!frame_expired(start, Some(at(3200)), at(3650)));
        assert!(!frame_expired(start, None, at(6100)));
        assert!(!frame_expired(start, Some(at(6200)), at(8199)));
        assert!(frame_expired(start, Some(at(6200)), at(8200)));
    }

    fn fresh() -> Tab<'static> {
        Tab {
            open: true,
            generation: 7,
            retry: Retry::Fresh("medium"),
            ..Tab::default()
        }
    }

    #[test]
    fn retry_requires_an_offer_and_keeps_the_original_get() -> Result<()> {
        let mut tab = fresh();
        assert_eq!(tab.take_offer(7), None);
        assert!(matches!(tab.ended(Some(NET_LOST), false)?, Notice::NetLost));
        assert_eq!(tab.take_offer(6), None);
        assert_eq!(tab.take_offer(7), Some("medium"));
        assert_eq!(tab.take_offer(7), None);
        assert!(matches!(tab.ended(Some(NET_LOST), false)?, Notice::Dead));
        Ok(())
    }

    #[test]
    fn pressure_stop_and_other_exits_never_retry() -> Result<()> {
        let mut tab = fresh();
        assert!(matches!(tab.ended(Some(NET_LOST), true)?, Notice::Full));
        assert_eq!(tab.take_offer(7), None);
        for code in [Some(WEB_LOST), Some(0), Some(19), None] {
            let mut tab = fresh();
            assert!(matches!(tab.ended(code, false)?, Notice::Dead));
            assert_eq!(tab.take_offer(7), None);
        }
        let mut tab = fresh();
        assert!(matches!(tab.ended(Some(NET_LOST), false)?, Notice::NetLost));
        tab.stop()?;
        assert_eq!(tab.take_offer(7), None);
        Ok(())
    }
}
