#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Generate WPE checks only in the disposable guest build.

From the private project_step run this script with no arguments for the
full check or --one for the single-WEB negative control. --many and
--many-old exercise unanswered names. --keep and --keep-old exercise
persistent HTTPS across a click. --dns loads one image per name from
40 names on the private resolver. Stage via build-links.sh and run the
scratch browse with --https.
"""
import os
from pathlib import Path
import struct
import sys
from tempfile import TemporaryDirectory
import zlib


study = Path(__file__).resolve().parent
scratch = Path(os.environ["TMPDIR"])
if not (scratch == Path.cwd() and scratch.parent == Path("/var/tmp")
        and scratch.name.startswith("project-step.") and scratch.stat().st_uid == os.getuid()
        and scratch.stat().st_mode & 0o777 == 0o700):
    raise SystemExit("Run inside private project_step scratch")

trail = "https://trail.test:8443/plain/"
lake = "https://lake.test:8443/plain/"
first = trail + "index.html"
other = lake + "other.html"
back = trail + "back.html"
redirect = trail + "redirect.html"
early = lake + "early.html"
original = "https://127.0.0.1:8443/plain/index.html"
many_modes = (["--many"], ["--many-old"])
keep_modes = (["--keep"], ["--keep-old"])
count_modes = many_modes + keep_modes + (["--dns"],)


def tiny_png(host, part, blue):
    def chunk(kind, data):
        return (struct.pack(">I", len(data)) + kind + data
                + struct.pack(">I", zlib.crc32(kind + data)))

    header = struct.pack(">IIBBBBB", 1, 1, 8, 2, 0, 0, 0)
    row = bytes((0, host * 25, part * 80, blue))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
            + chunk(b"IDAT", zlib.compress(row)) + chunk(b"IEND", b""))


def pages(root, mode):
    if root.resolve() != root or not root.is_relative_to(scratch) or any(root.iterdir()):
        raise SystemExit("Expected empty private document directory")
    base = scratch / "web-data/lumo-extras/web-apps/heavy/assets"
    dns = mode == ["--dns"]
    keep = mode in keep_modes or dns
    protocol, connection = ("HTTP/1.1", "keep-alive") if keep else ("HTTP/1.0", "close")

    def response(name, body, mime="text/html; charset=utf-8", target=None):
        status = "302 Found" if target else "200 OK"
        headers = (f"{protocol} {status}\r\nContent-Type: {mime}\r\n"
                   f"Content-Length: {len(body)}\r\nConnection: {connection}\r\n")
        if target:
            headers += f"Location: {target}\r\n"
        path = root / name
        path.write_bytes((headers + "\r\n").encode("ascii") + body)
        path.chmod(0o644)

    def asset(name):
        path = base / name
        if path.resolve() != path or not path.is_file():
            raise SystemExit("Missing synthetic heavy fixture")
        return path.read_bytes()

    def link(target, half="left"):
        return (f'<a href="{target}" style="position:fixed;top:0;{half}:0;'
                'width:50vw;height:100vh;z-index:4" aria-label="Continue"></a>')

    def page(colour):
        return f'<!doctype html><meta charset="utf-8"><body style="background:#{colour}">'

    def batch(prefix, parts, marker):
        # Issue a round across all names before repeating any name.
        # For --many, interleave unanswered names and serve even those
        # paths so a wrong resolution can actually load.
        order = range(40 if dns else 10) if keep else (8, 0, 1, 2, 3, 9, 4, 5, 6, 7)
        images = []
        for part in range(parts):
            for host in order:
                site = f"{prefix}{host}"
                name = f"{site}-{part}.png"
                # Each of the 40 DNS images has its own two-channel colour.
                x, y = (host % 10, host // 10) if dns else (host, part)
                response(name, tiny_png(x, y, marker if keep else 128), "image/png")
                count = "loaded" if keep or host < 8 else "unexpected"
                images.append(f'<img loading="eager" width="1" height="1" '
                              f'onload="{count}++" onerror="failed++" '
                              f'src="https://{site}.test:8443/plain/{name}">')
        # Red identifies the finished page. Green and blue encode the
        # two counters sampled by Qt, independent of the browser log.
        script = """<script>
let loaded = 0, unexpected = 0, failed = 0;
window.onload = () => {
    if (loaded + unexpected + failed === %d)
        document.body.style.background = `rgb(%d, ${loaded}, ${%s})`;
};
</script>""" % (len(images), marker, "failed" if keep else "unexpected")
        return page("233343") + script + "".join(images)

    if dns:
        response("index.html", batch("many", 1, 176).encode())
        return
    if keep:
        response("index.html", (batch("k", 4, 174) + link(other)).encode())
        response("other.html", batch("n", 1, 175).encode())
        return
    if mode in many_modes:
        response("index.html", batch("r", 4, 173).encode())
        return

    heavy = asset("index.html")
    images = []
    for i in range(72):
        name = f"hill{i:02}.png"
        response(name, asset(name), "image/png")
        images.append(f'<img width="1" height="1" src="{name}">')
    response("index.html", heavy + link(other).encode())
    response("other.html", (page("8080dc") + link(back)).encode())
    response("back.html", (page("619dc1") + link(other) + link(redirect, "right")).encode())
    response("redirect.html", b"", target=early)
    # A fresh host for these images. The marker turns red on load and the
    # view also requires a click before the first FINISHED for this document.
    pending = (page("ecb751") + link(first) + '<div style="opacity:0">' + "".join(images)
               + "</div><script>onload=()=>document.body.style.background='#e40000'</script>")
    response("early.html", pending.encode())


def change(source, old, new):
    if source.count(old) != 1:
        raise SystemExit(f"Unexpected browser source near {old[:60]!r}")
    return source.replace(old, new)


def view():
    src = change((study / "desktop-view.c").read_text(), original, first)
    urls = [first] + [other, back] * 5 + [early, first]
    sequence = ",\n    ".join(f'"{url}"' for url in urls)
    src = change(src, "static gboolean policy(", f"""
static const char *const visits[] = {{
    {sequence}
}};
static const char redirect[] = "{redirect}";
""" + r'''
static unsigned visit;
static gboolean following, redirected, finished;

static void trace_link(const char *what, WebKitWebView *v) {
    g_printerr("LINK %s visit=%u loading=%d ms=%" G_GINT64_FORMAT "\n",
               what, visit, webkit_web_view_is_loading(v), g_get_monotonic_time() / 1000);
}

static gboolean fixture(void) {
    return !g_strcmp0(location, visits[visit]);
}

static gboolean policy(''')
    guard = "    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION && !committed) {"
    src = change(src, guard, r'''    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION && committed &&
        fixture() && visit + 1 < G_N_ELEMENTS(visits)) {
        WebKitNavigationAction *action = webkit_navigation_policy_decision_get_navigation_action(
            WEBKIT_NAVIGATION_POLICY_DECISION(decision));
        WebKitURIRequest *request = webkit_navigation_action_get_request(action);
        const char *target = webkit_uri_request_get_uri(request);
        const char *link = visit == 10 ? redirect : visits[visit + 1];
        if (!g_strcmp0(webkit_uri_request_get_http_method(request), "GET")) {
            if (!following && !g_strcmp0(target, link) &&
                webkit_navigation_action_get_navigation_type(action) == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED) {
                trace_link("click", v);
                if (visit == 11 && (finished || !webkit_web_view_is_loading(v)))
                    _exit(84);
                following = TRUE;
                return FALSE;
            }
            if (following && visit == 10 && !g_strcmp0(target, visits[11]) &&
                webkit_navigation_action_is_redirect(action)) {
                trace_link("redirect-policy", v);
                redirected = TRUE;
                return FALSE;
            }
        }
    }
''' + guard)
    guard = "    if (committed && g_strcmp0(webkit_web_view_get_uri(v), location))"
    src = change(src, guard, r'''    const char *url = webkit_web_view_get_uri(v);
    if (committed && fixture() && visit + 1 < G_N_ELEMENTS(visits) &&
        (!g_strcmp0(url, visits[visit + 1]) || (visit == 10 && !g_strcmp0(url, redirect))))
        return;
''' + guard)
    guard = "    if (event != WEBKIT_LOAD_COMMITTED)"
    src = change(src, guard, r'''    if (fixture()) {
        if (event == WEBKIT_LOAD_STARTED)
            trace_link("start", v);
        if (event == WEBKIT_LOAD_REDIRECTED && following && visit == 10 &&
            !g_strcmp0(webkit_web_view_get_uri(v), visits[11])) {
            redirected = TRUE;
            trace_link("redirect", v);
        }
        if (event == WEBKIT_LOAD_FINISHED) {
            finished = TRUE;
            trace_link("finish", v);
        }
    }
''' + guard)
    src = change(src, "    if (committed || g_strcmp0(actual, location))", r'''    if (committed && following && fixture() && visit + 1 < G_N_ELEMENTS(visits) &&
        !g_strcmp0(actual, visits[visit + 1]) && (visit != 10 || redirected)) {
        g_strlcpy(location, visits[++visit], sizeof location);
        following = FALSE;
        painted = FALSE;
    } else if (committed || g_strcmp0(actual, location))''')
    src = change(src, "    committed = TRUE;", r'''    committed = TRUE;
    finished = FALSE;
    if (fixture())
        trace_link("commit", v);''')
    return change(src, "    _exit(20);", r'''    if (visit == 11 && following && !g_strcmp0(uri, visits[11]) &&
        g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED))
        return TRUE;
    _exit(20);''')


def linked_sites(src):
    src = change(src, "        if (i == 5)", f'''        if (i == 6) return "{other}";
        if (i == 7) return "{back}";
        if (i == 8) return "{early}";
        if (i == 5)''')
    src = change(src, 'names << "secure";', 'names << "secure" << "lake" << "back" << "early";')
    guard = "            if (host < 0 || value != url(host) || host != tab.history[tab.pos])"
    return change(src, guard, r'''            if (testing && ((tab.host == 5 && host == 6) ||
                (tab.host == 6 && host == 7) || (tab.host == 7 && (host == 6 || host == 8)) ||
                (tab.host == 8 && host == 5)) && value == url(host)) {
                tab.history[tab.pos] = host;
                address->setEditText(value);
            }
''' + guard)


def toolbar(mode):
    src = change((study / "browser-ui.cpp").read_text(), original, first)
    if mode not in many_modes and mode != ["--dns"]:
        src = linked_sites(src)
    if mode in count_modes:
        src = change(src, "const char *s = states[tab.state];", "QByteArray s = states[tab.state];")
    start = src.index("            if (tab.host == 5) {")
    end = src.index("            if (tab.host == 3) {", start)

    def counter(host, marker, label, second):
        return f'''            if (tab.host == {host}) {{
                auto result = pixel(40, 40);
                if ((result >> 16) != {marker})
                    s = "painting";
                else
                    s = QByteArray("{label} loaded=") + QByteArray::number((result >> 8) & 255u)
                        + " {second}=" + QByteArray::number(result & 255u);
            }}
'''

    if mode == ["--dns"]:
        return src[:start] + counter(5, 176, "dns", "failed") + src[end:]
    if mode in keep_modes:
        return (src[:start] + counter(5, 174, "keep page=1", "failed")
                + counter(6, 175, "keep page=2", "failed") + src[end:])
    if mode in many_modes:
        return src[:start] + counter(5, 173, "many", "unexpected") + src[end:]
    return src[:start] + r'''            if (tab.host == 5)
                s = pixel(40, 40) == 0x43d584 && pixel(8, 32) == 0x9e460c ? "trail" : "painting";
            if (tab.host == 6)
                s = pixel(40, 40) == 0x8080dc ? "lake" : "painting";
            if (tab.host == 7)
                s = pixel(40, 40) == 0x619dc1 ? "back" : "painting";
            if (tab.host == 8)
                s = pixel(40, 40) == 0xecb751 ? "early" : "painting";
''' + src[end:]


def broker(mode):
    src = (study.parent / "bridge/examples/browse.rs").read_text()
    if mode in keep_modes:
        # The failing control can spend several full queue deadlines on
        # different batches. Cover those plus one pre-paint NET restart.
        src = change(src, "for ((i=0;i<450;i++)); do", "for ((i=0;i<1450;i++)); do")
    if mode in count_modes:
        # Report the actual final counts, including failures of the old
        # relay, without waiting for a marker that can no longer change.
        guard = '        [[ -f /run/user/browser.phase && $(</run/user/browser.phase) == "$1" ]] && return 0'
        src = change(src, guard, '''        if [[ $# == 2 && -s /run/user/browser.phase ]]; then
            local phase
            phase=$(</run/user/browser.phase)
            if [[ $phase == "$1 "* ]]; then
                if [[ $phase == '0 2 dns '* ]]; then
                    echo "DNS ${phase#0 2 dns }"
                elif [[ $phase == '0 2 many '* ]]; then
                    echo "MANY ${phase#0 2 many }"
                else
                    echo "KEEP ${phase#0 2 keep }"
                fi
                if [[ $phase != "$1 $2" ]]; then
                    # Record a failed comparison only after normal teardown.
                    # Dropping the driver here would kill Qt with a live page.
                    key ctrl+w
                    wait "$ui"
                    exit 1
                fi
                return 0
            fi
            [[ $phase != '0 2 failed' ]] || break
        fi
''' + guard.replace("[[ -f", "[[ $# == 1 && -f"))
    start = src.index("    check '0 2 ready'", src.index("    for k in s e c u r e;"))
    end = src.index("    key ctrl+w", start)
    replay = """    check '0 2 trail'
    wayprobe click 430 380
"""
    if mode == ["--dns"]:
        replay = """    check '0 2 dns' 'loaded=40 failed=0'
    [[ $(grep -c '^live slot=0 generation=2$' "$HOME/browser-log") == 1 ]]
"""
    elif mode in keep_modes:
        replay = """    check '0 2 keep page=1' 'loaded=40 failed=0'
    wayprobe click 430 380
    check '0 2 keep page=2' 'loaded=10 failed=0'
    [[ $(grep -c '^live slot=0 generation=2$' "$HOME/browser-log") == 1 ]]
"""
    elif mode in many_modes:
        replay = """    check '0 2 many' 'loaded=32 unexpected=0'
"""
    elif mode == ["--deny"]:
        src = change(src, "!clock_set(std::time::SystemTime::now())",
                     "!clock_set(if self.generation == 2 {std::time::UNIX_EPOCH} else "
                     "{std::time::SystemTime::now()})")
        replay = """    check '0 2 clock'
    key ctrl+r
    check '0 3 certificate'
    ! grep -q '^origin-verified slot=0' <(sed -n '/^request=O slot=0 generation=2/,$p' "$HOME/browser-log") || exit 1
    echo 'Clock and certificate stopped HTTPS before any site paint'
"""
    elif mode == ["--isolate"]:
        replay += """    check '0 2 lake'
    sleep 3
    echo 'Holding one active and one prewarmed WEB'
    for ((i=0;i<400;i++)); do
        [[ -e $HOME/Downloads/isolation-done ]] && break
        sleep .05
    done
    [[ -e $HOME/Downloads/isolation-done ]]
    wayprobe click 430 380
    check '0 2 back'
    echo 'Inspected spare took over on the next navigation'
"""
    elif mode == ["--one"]:
        replay += """    check '0 2 failed'
    if grep -q '^paint=0 2 lake ' "$HOME/browser-log"; then exit 1; fi
    echo 'Single-WEB control stopped on first click'
"""
    else:
        replay += """    for ((turn=0;turn<5;turn++)); do
        if ((turn)); then wayprobe click 430 380; fi
        check '0 2 lake'
        wayprobe click 430 380
        check '0 2 back'
    done
    wayprobe click 880 380
    check '0 2 early'
    wayprobe click 430 380
    check '0 2 trail'
    key ctrl+r
    check '0 3 trail'
    [[ $(grep -c '^live slot=0 generation=2$' "$HOME/browser-log") == 1 ]]
    echo 'Ten links, a redirect, a click before finish and Reload passed'
"""
    src = src[:start] + replay + src[end:]
    # Only the process-swap replay measures memory. In particular, the
    # certificate control deliberately exits before its first frame.
    if mode in count_modes or mode == ["--deny"]:
        return src
    marker = "        queued = 0;"
    return change(src, marker, marker + r'''
        if let Some(tab) = &tabs[0].live {
            let u = tab.usage()?;
            // SAFETY: clock_gettime writes one initialized guest timespec.
            let mut t: libc::timespec = unsafe { std::mem::zeroed() };
            if unsafe { libc::clock_gettime(libc::CLOCK_MONOTONIC, &mut t) } != 0 {
                return Err(Error::last_os_error());
            }
            let ms = t.tv_sec as i64 * 1000 + t.tv_nsec as i64 / 1_000_000;
            eprintln!("CHARGE ms={ms} gen={} current={} peak={} rss={}",
                      tabs[0].generation, u.tab_bytes, u.peak_bytes, u.anon_bytes);
        }''')


def hosts(work):
    if (work.parent != scratch / "wpe-build" or work.resolve() != work
            or not work.name.startswith("source.")):
        raise SystemExit("Use the private WPE build")
    path = work / "launch.c"
    if not path.is_file() or path.is_symlink():
        raise SystemExit("Expected the temporary launcher")
    # Reproduce the original single-slot admission rule, with today's
    # IPC and diagnostics. This header copy is destroyed by wpe-build.sh.
    if sys.argv[3:] == ["--one"]:
        watch = work / "launcher-watch.h"
        queue = "    if (p->waiting >= 0) {"
        watch.write_text(change(watch.read_text(), queue, '''    if (p->used[WEB]) {
        event(WEB, "refused", WEB_LOST);
        return WEB_LOST;
    }
''' + queue))
    src = change(path.read_text(), '    CHECK(dup2(sink, STDERR_FILENO));',
                 '    if (role) CHECK(dup2(sink, STDERR_FILENO));')
    if sys.argv[3:] == ["--relay"]:
        # The isolated tab cannot reach the server directly or resolve the
        # test names. Only the supervised relay has a fixture resolver.
        path.write_text(src)
        return
    dns = "            // Copy a bounded resolver snapshot"
    src = change(src, dns, r'''            int hosts = open("testhosts", O_WRONLY|O_CREAT|O_EXCL, 0644);
            CHECK(hosts);
            CHECK(dprintf(hosts, "127.0.0.1 trail.test lake.test\n"));
            CHECK(fchmod(hosts, 0644));
            close(hosts);
''' + dns)
    anchor = '        args[k++] = "/etc/resolv.conf";'
    path.write_text(change(src, anchor, anchor + '''
        args[k++] = "--ro-bind";
        args[k++] = "/testhosts";
        args[k++] = "/etc/hosts";'''))


if sys.argv[1:2] == ["--hosts"] and len(sys.argv) >= 3 and sys.argv[3:] in ([], ["--one"], ["--relay"]):
    hosts(Path(sys.argv[2]))
elif sys.argv[1:2] == ["--pages"] and len(sys.argv) >= 3 and sys.argv[3:] in ([], *count_modes):
    pages(Path(sys.argv[2]), sys.argv[3:])
elif sys.argv[1:] in ([], ["--one"], ["--isolate"], ["--relay"], ["--deny"], *count_modes):
    files = {
        "study/desktop-view.c": view(),
        "study/browser-ui.cpp": toolbar(sys.argv[1:]),
        "study/browser-wire.h": (study / "browser-wire.h").read_text(),
        "study/browser-frame.h": (study / "browser-frame.h").read_text(),
        "bridge/examples/browse.rs": broker(sys.argv[1:]),
    }
    with TemporaryDirectory(dir=scratch) as temp:
        for relative, source in files.items():
            dest = scratch / "links" / relative
            if dest.resolve() != dest:
                raise SystemExit("Unexpected link in scratch build path")
            dest.parent.mkdir(parents=True, exist_ok=True)
            staged = Path(temp) / dest.name
            staged.write_text(source)
            staged.replace(dest)
else:
    raise SystemExit("Usage: browser-links.py [--one|--isolate|--relay|--deny|--many|--many-old|--keep|--keep-old|--dns]")
