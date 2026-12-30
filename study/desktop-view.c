// SPDX-License-Identifier: GPL-2.0-or-later
// One tab. This UI role has no Wayland display, browser broker, network socket,
// desktop home or access to the system clipboard. The tab of the start page goes
// on to websites through its relay, see desktop-sites.h. All others are offline.
#define _GNU_SOURCE
#include <wpe/webkit.h>
#include <wpe/wpe-platform.h>
#include <wpe/headless/wpe-headless.h>
#include <glib-unix.h>
#include <xkbcommon/xkbcommon-keysyms.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

enum { MAX_WIDTH = 1920, MAX_HEIGHT = 1080, LIMIT = 64 * 1024 };
typedef struct {
    char tag[4];
    uint16_t x, y, w, h;
    uint32_t seq, length, arg;
} Header;
_Static_assert(sizeof(Header) == 24, "Qt message ABI");

static WebKitWebView *web;
static WPEView *view;
static char location[64], profile[80];
static gboolean committed, painted, pressed, waiting;
static GHashTable *symbols;
static uint32_t *shared, *latest;
static int width, height, pending_width, pending_height;
static uint32_t flight, serial;
static int left, top, right, bottom;

static void post(Header h, const char *bytes, int fd) {
    struct iovec parts[] = {{&h, sizeof h}, {(void *)bytes, h.length}};
    union {
        struct cmsghdr align;
        char bytes[CMSG_SPACE(sizeof(int))];
    } control = {0};
    struct msghdr msg = {.msg_iov = parts, .msg_iovlen = h.length ? 2 : 1};
    if (fd >= 0) {
        msg.msg_control = control.bytes;
        msg.msg_controllen = sizeof control.bytes;
        struct cmsghdr *c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof fd);
        memcpy(CMSG_DATA(c), &fd, sizeof fd);
    }
    ssize_t n;
    do
        n = sendmsg(1, &msg, MSG_NOSIGNAL | MSG_DONTWAIT);
    while (n < 0 && errno == EINTR);
    if (n != (ssize_t)(sizeof h + h.length))
        _exit(11);
}

// A FILE and every RECT that refers to it travel in order. The old file
// remains untouched until Qt has finished its last read and sent SEEN.
static void resize_view(void) {
    if (shared)
        munmap(shared, (size_t)width * height * 4);
    width = pending_width;
    height = pending_height;
    pending_width = pending_height = 0;
    size_t bytes = (size_t)width * height * 4;
    latest = g_realloc(latest, bytes);
    painted = FALSE;
    left = width;
    top = height;
    right = bottom = 0;
    char path[] = "/dev/shm/frame-XXXXXX";
    int writer = mkostemp(path, O_CLOEXEC);
    if (writer < 0 || ftruncate(writer, bytes))
        _exit(12);
    int reader = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (reader < 0 || unlink(path))
        _exit(13);
    shared = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, writer, 0);
    close(writer);
    if (shared == MAP_FAILED)
        _exit(14);
    post((Header){.tag = {'F', 'I', 'L', 'E'}, .w = width, .h = height}, NULL, reader);
    close(reader);
    wpe_toplevel_resize(wpe_view_get_toplevel(view), width, height);
}

// The writer never changes the file while Qt is using pread. Preserve any
// newer damaged regions until acknowledgement. WPE owns its buffer only for
// the duration of the callback. The second image never leaves this process.
static void present(void) {
    if (flight || left >= right || top >= bottom)
        return;
    for (int y = top; y < bottom; ++y)
        memcpy(shared + y * width + left, latest + y * width + left, 4u * (right - left));
    if (!++serial)
        ++serial;
    flight = serial;
    post((Header){.tag = {'R', 'E', 'C', 'T'},
                  .x = left,
                  .y = top,
                  .w = right - left,
                  .h = bottom - top,
                  .seq = serial},
         NULL, -1);
    left = width;
    right = 0;
    top = height;
    bottom = 0;
}

static void paint(WPEView *v, WPEBuffer *buffer, gpointer unused) {
    if (!committed)
        return;
    if (!WPE_IS_BUFFER_SHM(buffer))
        _exit(15);
    // WPE may deliver an already painted old-size buffer after a resize.
    if (wpe_buffer_get_width(buffer) != width || wpe_buffer_get_height(buffer) != height)
        return;
    WPEBufferSHM *shm = WPE_BUFFER_SHM(buffer);
    gsize len;
    const uint32_t *pixels = g_bytes_get_data(wpe_buffer_shm_get_data(shm), &len);
    gsize stride = wpe_buffer_shm_get_stride(shm);
    if (!pixels || stride < (gsize)width * 4 || stride % 4 || stride > len / height ||
        wpe_buffer_shm_get_format(shm) != WPE_PIXEL_FORMAT_ARGB8888)
        _exit(16);
    // This path also handles an engine that reports the entire view dirty.
    for (int y = 0; y < height; ++y) {
        const uint32_t *row = pixels + y * (stride / 4);
        uint32_t *old = latest + y * width;
        int x = 0, end = width;
        if (painted) {
            if (!memcmp(row, old, width * 4))
                continue;
            while (row[x] == old[x])
                ++x;
            while (row[end - 1] == old[end - 1])
                --end;
        }
        left = MIN(left, x);
        right = MAX(right, end);
        top = MIN(top, y);
        bottom = y + 1 > bottom ? y + 1 : bottom;
        memcpy(old + x, row + x, (end - x) * 4u);
    }
    painted = TRUE;
    present();
}

static void asset(WebKitURISchemeRequest *request, gpointer unused) {
    const char *url = webkit_uri_scheme_request_get_uri(request);
    const char *path = webkit_uri_scheme_request_get_path(request);
    // Only the ready-made test site's index and generated hill images.
    gboolean index = !g_strcmp0(url, location);
    gboolean image = path && strlen(path) == 11 && !strncmp(path, "/hill", 5) &&
                     g_ascii_isdigit(path[5]) && g_ascii_isdigit(path[6]) &&
                     !strcmp(path + 7, ".png") && url && strlen(url) == strlen(location) &&
                     !strncmp(url, location, strlen(location) - 10) && g_str_has_suffix(url, path);
    if ((index || image) && !g_strcmp0(webkit_uri_scheme_request_get_http_method(request), "GET")) {
        char name[64];
        g_snprintf(name, sizeof name, "/app%s", index ? "/index.html" : path);
        char *data = NULL;
        gsize length = 0;
        if (g_file_get_contents(name, &data, &length, NULL) && length <= 4 * 1024 * 1024) {
            GInputStream *s = g_memory_input_stream_new_from_data(data, length, g_free);
            webkit_uri_scheme_request_finish(request, s, length,
                                             index ? "text/html; charset=utf-8" : "image/png");
            g_object_unref(s);
            return;
        }
        g_free(data);
    }
    GError *err = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "Local sample unavailable");
    webkit_uri_scheme_request_finish_error(request, err);
    g_error_free(err);
}

// Exactly one main view, no page cache. In this WPE build the public page
// ID changes when a provisional main frame replaces the old process. Never
// send a page identifier, address or page content to the supervisor.
static guint64 current_page;
static gboolean announced;
static void tell_launcher(char change) {
    // One N is enough until the page's load has begun. A page can have many frames.
    if (change == 'N' ? announced : change == 'L' && !announced)
        return;
    announced = change == 'N';
    struct sockaddr_un dest = {.sun_family = AF_UNIX, .sun_path = "/run/commit"};
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0 ||
        sendto(fd, &change, 1, MSG_NOSIGNAL, (struct sockaddr *)&dest, sizeof dest) != 1)
        _exit(26);
    close(fd);
}

#include "desktop-sites.h"

static gboolean policy(WebKitWebView *v, WebKitPolicyDecision *decision,
                       WebKitPolicyDecisionType type, gpointer unused) {
    if (online)
        return site_policy(decision, type);
    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE &&
        webkit_response_policy_decision_is_mime_type_supported(
            WEBKIT_RESPONSE_POLICY_DECISION(decision)))
        return FALSE;
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION && !committed) {
        WebKitNavigationAction *action = webkit_navigation_policy_decision_get_navigation_action(
            WEBKIT_NAVIGATION_POLICY_DECISION(decision));
        if (!g_strcmp0(webkit_uri_request_get_uri(webkit_navigation_action_get_request(action)),
                       location))
            return FALSE;
    }
    webkit_policy_decision_ignore(decision);
    return TRUE;
}

static void uri(WebKitWebView *v, GParamSpec *spec, gpointer unused) {
    if (online)
        return soon();
    if (committed && g_strcmp0(webkit_web_view_get_uri(v), location))
        _exit(17);
}

static void commit_page(WebKitWebView *v) {
    guint64 id = webkit_web_view_get_page_id(v);
    if (!id)
        _exit(26);
    tell_launcher(current_page == id ? 'C' : 'S');
    current_page = id;
}

static void load(WebKitWebView *v, WebKitLoadEvent event, gpointer unused) {
    soon();
    // From here on it has its process. A redirect can bring it to another one.
    if (event == WEBKIT_LOAD_STARTED || event == WEBKIT_LOAD_REDIRECTED)
        tell_launcher('L');
    if (event != WEBKIT_LOAD_COMMITTED)
        return;
    const char *actual = webkit_web_view_get_uri(v);
    if (online) {
        committed = TRUE;
        commit_page(v);
        return arrived(actual ? actual : "");
    }
    if (committed || g_strcmp0(actual, location))
        _exit(18);
    committed = TRUE;
    commit_page(v);
    post((Header){.tag = {'A', 'D', 'D', 'R'}, .length = strlen(actual)}, actual, -1);
}

static gboolean denied(WebKitWebView *v, WebKitPermissionRequest *request, gpointer unused) {
    webkit_permission_request_deny(request);
    return TRUE;
}

static gboolean dialog(WebKitWebView *v, WebKitScriptDialog *request, gpointer unused) {
    return TRUE;
}

static void died(WebKitWebView *v, WebKitWebProcessTerminationReason why, gpointer unused) {
    _exit(19);
}

static gboolean bad_certificate(WebKitWebView *v, const char *uri, GTlsCertificate *cert,
                                GTlsCertificateFlags flags, gpointer unused) {
    if (online)
        return site_certificate(uri, flags);
    _exit(30);
}

static gboolean failed(WebKitWebView *v, WebKitLoadEvent event, const char *uri, GError *error,
                       gpointer unused) {
    if (online)
        return site_failed(uri, error);
    _exit(20);
}

static void copy_ready(GObject *object, GAsyncResult *result, gpointer data) {
    JSCValue *v = webkit_web_view_evaluate_javascript_finish(web, result, NULL);
    char *text = v && jsc_value_is_string(v) ? jsc_value_to_string(v) : NULL;
    size_t n = text ? strlen(text) : 0;
    uint32_t seq = GPOINTER_TO_UINT(data);
    // An oversized selection returns a boolean sentinel, never a text prefix.
    if (n > LIMIT || (v && jsc_value_is_boolean(v)))
        post((Header){.tag = {'L', 'O', 'N', 'G'}, .seq = seq}, NULL, -1);
    else
        post((Header){.tag = {'C', 'O', 'P', 'Y'}, .seq = seq, .length = committed ? n : 0}, text,
             -1);
    g_free(text);
    g_clear_object(&v);
}

// The only clipboard source is a text selection in an isolated world.
// No JS message handler or system pasteboard is exposed to page scripts.
// The acknowledgement is single-use. Never delete a different selection if
// the user moves the caret or a script changes the form while Qt copies.
static const char world[] = "Desktop selection";
static const char selection[] =
    "globalThis.readSelection=ticket=>{globalThis.finishCut=null;const e=document.activeElement;"
    "if(e instanceof HTMLInputElement && e.type==='password')return '';"
    "let text,unchanged;"
    "if(e && typeof e.selectionStart==='number'){"
    "const a=e.selectionStart,b=e.selectionEnd;"
    "if(b-a>65536)return false;text=e.value.slice(a,b);"
    "unchanged=()=>e.selectionStart===a&&e.selectionEnd===b&&e.value.slice(a,b)===text;"
    "}else{const s=getSelection();if(!s.rangeCount)return '';"
    "const {anchorNode:a,focusNode:b,anchorOffset:i,focusOffset:j}=s;"
    "text=String(s);if(text.length>65536)return false;"
    "unchanged=()=>e.isContentEditable&&s.anchorNode===a&&s.focusNode===b&&"
    "s.anchorOffset===i&&s.focusOffset===j&&String(s)===text;}"
    "if(ticket&&text)globalThis.finishCut=id=>{globalThis.finishCut=null;"
    "if(id===ticket&&e===document.activeElement&&unchanged())document.execCommand('delete')};"
    "return text.includes('\\0')?'':text};";

// Media is off, and WebKit then turns every video and audio element into an unknown one. A page
// that asks it something without looking first would stop with an error. WebKit leaves the real
// Audio() in place, though, and the page process aborts as soon as a page gives that one a source.
// This runs in the page's own world, before its scripts and in every frame, takes the place of
// these names and only says no. canPlayType() gives "", play() rejects, pause() and load() do nothing. There
// is no MediaSource, so a page with its own player sees that too. The setters are for pages that
// put their own function on an element. It is a help for ordinary pages and no wall: the first
// empty document of a frame does not get it.
static const char no_media[] =
    "(()=>{'use strict';"
    "const make=tag=>document.createElementNS('http://www.w3.org/1999/xhtml',tag);"
    "if(!(make('video') instanceof HTMLUnknownElement))return;"
    "for(const name of ['MediaSource','ManagedMediaSource','WebKitMediaSource','SourceBuffer'])"
    "delete globalThis[name];"
    "const define=(on,name,value)=>"
    "Object.defineProperty(on,name,{value,writable:true,configurable:true});"
    "class HTMLMediaElement extends HTMLElement{"
    "constructor(){throw new TypeError('Illegal constructor')}"
    "canPlayType(){return ''}"
    "play(){return Promise.reject("
    "new DOMException('Desktop plays no video or sound.','NotSupportedError'))}"
    "pause(){}load(){}}"
    "class HTMLVideoElement extends HTMLMediaElement{}"
    "class HTMLAudioElement extends HTMLMediaElement{}"
    "function Audio(source){if(!new.target)throw new TypeError('Use new Audio()');"
    "const element=make('audio');"
    "if(source!==undefined)element.setAttribute('src',source);return element}"
    "Audio.prototype=HTMLAudioElement.prototype;"
    "const is=(element,...tags)=>"
    "element instanceof HTMLUnknownElement&&tags.includes(element.localName);"
    "for(const [type,...tags] of [[HTMLMediaElement,'video','audio'],"
    "[HTMLVideoElement,'video'],[HTMLAudioElement,'audio'],[Audio,'audio']]){"
    "define(type,Symbol.hasInstance,element=>is(element,...tags));"
    "define(globalThis,type.name,type)}"
    "for(const name of ['canPlayType','play','pause','load'])"
    "Object.defineProperty(HTMLUnknownElement.prototype,name,{configurable:true,"
    "get(){return is(this,'video')?HTMLVideoElement.prototype[name]:"
    "is(this,'audio')?HTMLAudioElement.prototype[name]:undefined},"
    "set(value){Object.defineProperty(this,name,"
    "{value,writable:true,enumerable:true,configurable:true})}});"
    "})();";

static void selection_command(const Header *h, gboolean remove) {
    char *script = g_strdup_printf(remove ? "globalThis.finishCut?.(%u)" : "readSelection(%u)",
                                   remove || h->arg ? h->seq : 0);
    webkit_web_view_evaluate_javascript(web, script, -1, world, NULL, NULL,
                                        remove ? NULL : copy_ready, GUINT_TO_POINTER(h->seq));
    g_free(script);
}

static void save_resource(GObject *object, GAsyncResult *result, gpointer unused) {
    char dest[] = "/Downloads/Page-XXXXXX.html";
    gsize n = 0;
    guint8 *page =
        webkit_web_resource_get_data_finish(WEBKIT_WEB_RESOURCE(object), result, &n, NULL);
    int fd = page && n > 0 && n <= 4 * 1024 * 1024 ? mkostemps(dest, 5, O_CLOEXEC) : -1;
    gboolean ok = fd >= 0 && write(fd, page, n) == (ssize_t)n && !fsync(fd) && !fchmod(fd, 0660);
    if (fd >= 0 && close(fd))
        ok = FALSE;
    if (!ok && fd >= 0)
        unlink(dest);
    g_free(page);
    post(ok ? (Header){.tag = {'D', 'O', 'N', 'E'}} : (Header){.tag = {'F', 'A', 'I', 'L'}}, NULL,
         -1);
}

static uint32_t keyval(const Header *h, const char *text) {
    switch (h->arg) {
    case 0x1000000:
        return XKB_KEY_Escape;
    case 0x1000001:
    case 0x1000002: // Qt::Key_Backtab is Tab with Shift held.
        return XKB_KEY_Tab;
    case 0x1000003:
        return XKB_KEY_BackSpace;
    case 0x1000004:
    case 0x1000005:
        return XKB_KEY_Return;
    case 0x1000007:
        return XKB_KEY_Delete;
    case 0x1000010:
        return XKB_KEY_Home;
    case 0x1000011:
        return XKB_KEY_End;
    case 0x1000012:
        return XKB_KEY_Left;
    case 0x1000013:
        return XKB_KEY_Up;
    case 0x1000014:
        return XKB_KEY_Right;
    case 0x1000015:
        return XKB_KEY_Down;
    case 0x1000016:
        return XKB_KEY_Page_Up;
    case 0x1000017:
        return XKB_KEY_Page_Down;
    case 0x1000020:
        return XKB_KEY_Shift_L;
    case 0x1000021:
        return XKB_KEY_Control_L;
    case 0x1000023:
        return XKB_KEY_Alt_L;
    }
    if ((h->x & 2) && h->arg >= 'A' && h->arg <= 'Z')
        return h->arg + 32;
    if (!h->length)
        return 0;
    uint32_t ch = g_utf8_get_char(text);
    return ch < 32 ? 0 : ch < 256 ? ch : ch | 0x1000000;
}

static void input(const Header *h, const char *text) {
    guint32 now = g_get_monotonic_time() / 1000;
    WPEEvent *e = NULL;
    gboolean down = !memcmp(h->tag, "DOWN", 4);
    if (!memcmp(h->tag, "KEY", 3)) {
        // Pair by physical key. Focus loss can synthesize a release without
        // text, and the live modifiers may already differ from key-down.
        gpointer key = GUINT_TO_POINTER(h->seq);
        uint32_t sym = GPOINTER_TO_UINT(g_hash_table_lookup(symbols, key));
        gboolean key_down = h->tag[3] == 'D';
        if (key_down && !sym) {
            sym = keyval(h, text);
            if (sym)
                g_hash_table_insert(symbols, key, GUINT_TO_POINTER(sym));
        } else if (!key_down)
            g_hash_table_remove(symbols, key);
        if (!sym)
            return;
        unsigned mods = ((h->x & 1) ? WPE_MODIFIER_KEYBOARD_SHIFT : 0) |
                        ((h->x & 2) ? WPE_MODIFIER_KEYBOARD_CONTROL : 0) |
                        ((h->x & 4) ? WPE_MODIFIER_KEYBOARD_ALT : 0);
        e = wpe_event_keyboard_new(key_down ? WPE_EVENT_KEYBOARD_KEY_DOWN
                                            : WPE_EVENT_KEYBOARD_KEY_UP,
                                   view, WPE_INPUT_SOURCE_KEYBOARD, now, mods, 0, sym);
    } else if (h->x < width && h->y < height) {
        WPEModifiers m = pressed ? WPE_MODIFIER_POINTER_BUTTON1 : 0;
        if (down || !memcmp(h->tag, "UP  ", 4)) {
            guint press_count = 0; // WPE requires zero for every release.
            if (down)
                press_count =
                    wpe_view_compute_press_count(view, h->x, h->y, WPE_BUTTON_PRIMARY, now);
            pressed = down;
            e = wpe_event_pointer_button_new(down ? WPE_EVENT_POINTER_DOWN : WPE_EVENT_POINTER_UP,
                                             view, WPE_INPUT_SOURCE_MOUSE, now, m,
                                             WPE_BUTTON_PRIMARY, h->x, h->y, press_count);
        } else if (!memcmp(h->tag, "MOVE", 4)) {
            e = wpe_event_pointer_move_new(WPE_EVENT_POINTER_MOVE, view, WPE_INPUT_SOURCE_MOUSE,
                                           now, m, h->x, h->y, 0, 0);
        } else if (!memcmp(h->tag, "WHEL", 4)) {
            e = wpe_event_scroll_new(view, WPE_INPUT_SOURCE_MOUSE, now, m, 0,
                                     CLAMP((int32_t)h->arg, -1200, 1200) / 120., FALSE, FALSE, h->x,
                                     h->y);
        }
    }
    if (e) {
        wpe_view_event(view, e);
        wpe_event_unref(e);
    }
}

static gboolean commands(gint fd, GIOCondition condition, gpointer unused) {
    // The single main-loop source consumes messages synchronously.
    static struct {
        Header h;
        char text[LIMIT + 1];
    } msg;
    ssize_t count = recv(fd, &msg, sizeof msg, MSG_TRUNC | MSG_DONTWAIT);
    if (count < 0 && (errno == EINTR || errno == EAGAIN))
        return TRUE;
    if (count == 0)
        _exit(76); // distinguish lost toolbar from a worker's successful exit
    Header *h = &msg.h;
    if (count < (ssize_t)sizeof *h || h->length > LIMIT ||
        (h->length > 32 && memcmp(h->tag, "PSTE", 4) &&
         (!online || memcmp(h->tag, "OPEN", 4) || h->length > ADDRESS_MAX)) ||
        count != (ssize_t)(sizeof *h + h->length) || !g_utf8_validate(msg.text, h->length, NULL))
        _exit(21);
    msg.text[h->length] = 0;
    if (!memcmp(h->tag, "TRIM", 4) && !h->length) {
        WebKitNetworkSession *net = webkit_web_view_get_network_session(web);
        webkit_website_data_manager_clear(webkit_network_session_get_website_data_manager(net),
                                         WEBKIT_WEBSITE_DATA_MEMORY_CACHE, 0, NULL, NULL, NULL);
    } else if (!memcmp(h->tag, "SIZE", 4)) {
        if (!h->w || h->w > MAX_WIDTH || !h->h || h->h > MAX_HEIGHT || h->length)
            _exit(23);
        gboolean first = !width;
        pending_width = h->w;
        pending_height = h->h;
        if (!flight)
            resize_view();
        if (first && !waiting)
            webkit_web_view_load_uri(web, location);
    } else if (!width)
        _exit(23);
    else if (!memcmp(h->tag, "SEEN", 4)) {
        if (!flight || flight != h->seq)
            _exit(22);
        flight = 0;
        if (pending_width)
            resize_view();
        else
            present();
    } else if (waiting && !memcmp(h->tag, "LOAD", 4)) {
        waiting = FALSE;
        webkit_web_view_load_uri(web, location);
    } else if (site_command(h, msg.text) || !committed)
        return TRUE;
    else if (!memcmp(h->tag, "COPY", 4)) {
        selection_command(h, FALSE);
    } else if (!memcmp(h->tag, "DELE", 4)) {
        selection_command(h, TRUE);
    } else if (!memcmp(h->tag, "PSTE", 4) && h->length) {
        webkit_web_view_execute_editing_command_with_argument(web, "InsertText", msg.text);
    } else if (!memcmp(h->tag, "ZOOM", 4) && h->arg >= 50 && h->arg <= 200) {
        webkit_web_view_set_zoom_level(web, h->arg / 100.);
        char level[8];
        int n = g_snprintf(level, sizeof level, "%u", h->arg);
        g_file_set_contents(profile, level, n, NULL);
    } else if (!memcmp(h->tag, "SAVE", 4)) {
        WebKitWebResource *resource = webkit_web_view_get_main_resource(web);
        if (resource)
            webkit_web_resource_get_data(resource, NULL, save_resource, NULL);
        else
            post((Header){.tag = {'F', 'A', 'I', 'L'}}, NULL, -1);
    } else
        input(h, msg.text);
    return TRUE;
}

static void filter_ready(GObject *store, GAsyncResult *result, gpointer data) {
    WebKitUserContentFilter **filter = data;
    *filter = webkit_user_content_filter_store_save_finish(
        WEBKIT_USER_CONTENT_FILTER_STORE(store), result, NULL);
    if (!*filter)
        _exit(29);
}

// The relay is the only thing in this tab's network (desktop/src/browser/child.rs
// in lumo-tv). Its numeric SOCKS5 address avoids a proxy lookup and SOCKS4. Without
// exceptions also 127.0.0.1 goes there, and the relay refuses it.
static void relay_guard(WebKitNetworkSession *net, WebKitSettings *settings,
                        WebKitUserContentManager *manager) {
    g_autoptr(WebKitNetworkProxySettings) proxy =
        webkit_network_proxy_settings_new("socks5://127.0.0.1:1080", NULL);
    if (!net || !proxy || !settings || !manager)
        _exit(28);
    webkit_network_session_set_proxy_settings(net, WEBKIT_NETWORK_PROXY_MODE_CUSTOM, proxy);
    webkit_settings_set_enable_webrtc(settings, FALSE);
    webkit_settings_set_enable_media_stream(settings, FALSE);
    if (webkit_settings_get_enable_webrtc(settings) ||
        webkit_settings_get_enable_media_stream(settings))
        _exit(28);

    static const char *const hints[] = {
        "LinkPreconnect", "LinkPreconnectEarlyHints", "LinkPrefetch", "LinkPreload",
        "SpeculationRulesPrefetch",
    };
    WebKitFeatureList *features = webkit_settings_get_all_features();
    for (gsize i = 0; i < G_N_ELEMENTS(hints); ++i) {
        gboolean disabled = FALSE;
        for (gsize j = 0; j < webkit_feature_list_get_length(features); ++j) {
            WebKitFeature *f = webkit_feature_list_get(features, j);
            if (!g_strcmp0(webkit_feature_get_identifier(f), hints[i])) {
                webkit_settings_set_feature_enabled(settings, f, FALSE);
                disabled = !webkit_settings_get_feature_enabled(settings, f);
                break;
            }
        }
        if (!disabled)
            _exit(28);
    }
    webkit_feature_list_unref(features);

    // WPE 2.54.6 checks DNS hints as ping loads. Its deprecated DNS setting
    // does nothing. Finish compiling the rule in the view's private tmpfs
    // before creating the view or registering the toolbar's LOAD handler.
    static const char rule[] = "[{\"trigger\":{\"url-filter\":\".*\",\"resource-type\":[\"ping\"]},"
                               "\"action\":{\"type\":\"block\"}}]";
    g_autoptr(WebKitUserContentFilterStore) store =
        webkit_user_content_filter_store_new("/dev/shm/relay-filter");
    if (!store)
        _exit(29);
    g_autoptr(GBytes) source = g_bytes_new_static(rule, sizeof rule - 1);
    g_autoptr(WebKitUserContentFilter) filter = NULL;
    webkit_user_content_filter_store_save(store, "no-ping", source, NULL, filter_ready, &filter);
    while (!filter)
        g_main_context_iteration(NULL, TRUE);
    webkit_user_content_manager_add_filter(manager, filter);
}

// WPE 2.54 takes a copy at context creation and a separate one for NET.
// This is a launch hint. The Rust owner enforces the current aggregate
// cap and may ask for earlier relief if the free memory changes.
// With the 256 MiB hint WebKit starts to free memory at 96 MiB and gets
// strict at 160 MiB. At 42 and 56 MiB it did so while pages were still
// loading: on two saved pages that cost about a fifth more CPU time up to
// the first paint and delayed the end of loading (study/README.md). The
// owner's limits do not depend on these two numbers.
static WebKitWebContext *tab_context(unsigned tab_mib) {
    g_autoptr(WebKitMemoryPressureSettings) settings = webkit_memory_pressure_settings_new();
    webkit_memory_pressure_settings_set_memory_limit(settings, tab_mib - 16);
    webkit_memory_pressure_settings_set_conservative_threshold(settings, tab_mib == 256 ? 0.4 : 0.375);
    webkit_memory_pressure_settings_set_strict_threshold(settings, tab_mib == 256 ? 2. / 3. : 0.5);
    webkit_memory_pressure_settings_set_kill_threshold(settings, 0);
    webkit_memory_pressure_settings_set_poll_interval(settings, 1.0);
    webkit_network_session_set_memory_pressure_settings(settings);
    return g_object_new(WEBKIT_TYPE_WEB_CONTEXT, "memory-pressure-settings", settings, NULL);
}

int main(int argc, char **argv) {
    if (argc != 3 || getuid() != 26189 || getenv("WAYLAND_DISPLAY") || getenv("WAYLAND_SOCKET"))
        return 1;
    const char *host = argv[1];
    waiting = !strcmp(host, "secure");
    online = !strcmp(host, "start");
    if (!waiting && strcmp(host, "plain") && strcmp(host, "medium") && strcmp(host, "heavy") &&
        strcmp(host, "desk") && strcmp(host, "pressure") && strcmp(host, "start"))
        return 2;
    if (waiting)
        g_strlcpy(location, "https://127.0.0.1:8443/plain/index.html", sizeof location);
    else
        g_snprintf(location, sizeof location, "desk://%s/index.html", host);
    g_snprintf(profile, sizeof profile, "/profile/%s.zoom", host);
    // This packet is already queued by the owner before Qt receives the FD.
    uint32_t hint;
    ssize_t n;
    do
        n = recv(0, &hint, sizeof hint, MSG_TRUNC | MSG_DONTWAIT);
    while (n < 0 && errno == EINTR);
    if (n != sizeof hint || (hint != 128 && hint != 256))
        return 29;
    WPEDisplay *display = wpe_display_headless_new();
    g_autoptr(WebKitWebContext) context = tab_context(hint);
    webkit_web_context_set_cache_model(context, WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);
    if (!waiting)
        webkit_web_context_register_uri_scheme(context, "desk", asset, NULL, NULL);
    char *data = g_strdup_printf("/cookies/%s", host);
    char *cache = g_strdup_printf("/cookies/%s/cache", host);
    char *cookies = g_strdup_printf("/cookies/%s.sqlite", host);
    WebKitNetworkSession *net = webkit_network_session_new(data, cache);
    gboolean guarded = online;
#ifdef LUMO_RELAY_FIXTURE
    guarded = TRUE;
#endif
    g_autoptr(WebKitSettings) guarded_settings = webkit_settings_new();
    g_autoptr(WebKitUserContentManager) guarded_content = webkit_user_content_manager_new();
    if (guarded)
        relay_guard(net, guarded_settings, guarded_content);
    if (online)
        g_signal_connect(net, "download-started", G_CALLBACK(download_started), NULL);
    webkit_network_session_set_tls_errors_policy(net, WEBKIT_TLS_ERRORS_POLICY_FAIL);
    webkit_cookie_manager_set_persistent_storage(webkit_network_session_get_cookie_manager(net),
                                                 cookies, WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
    webkit_network_session_set_itp_enabled(net, TRUE);
    WebKitWebsitePolicies *policy_set =
        webkit_website_policies_new_with_policies("autoplay", WEBKIT_AUTOPLAY_DENY, NULL);
    web = g_object_new(WEBKIT_TYPE_WEB_VIEW, "display", display, "network-session", net,
                       "web-context", context,
                       "settings", guarded_settings, "user-content-manager", guarded_content,
                       "website-policies", policy_set, NULL);
    if (!web || webkit_web_view_get_context(web) != context)
        return 29;
    if (webkit_web_view_get_network_session(web) != net ||
        webkit_web_view_get_settings(web) != guarded_settings ||
        webkit_web_view_get_user_content_manager(web) != guarded_content)
        return 28;
    // A redirect may change process before even the first commit.
    current_page = webkit_web_view_get_page_id(web);
    if (!current_page)
        return 26;
    // Keep the named world alive across the read and its acknowledgement.
    WebKitUserScript *edit = webkit_user_script_new_for_world(
        selection, WEBKIT_USER_CONTENT_INJECT_TOP_FRAME,
        WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, world, NULL, NULL);
    webkit_user_content_manager_add_script(webkit_web_view_get_user_content_manager(web), edit);
    webkit_user_script_unref(edit);
    WebKitUserScript *silent =
        webkit_user_script_new(no_media, WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
                               WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START, NULL, NULL);
    webkit_user_content_manager_add_script(webkit_web_view_get_user_content_manager(web), silent);
    webkit_user_script_unref(silent);
    WebKitSettings *s = webkit_web_view_get_settings(web);
    // DOCUMENT_VIEWER excludes process caching. Disable the back-forward
    // page cache too, leaving cross-site process swapping enabled.
    webkit_settings_set_enable_page_cache(s, FALSE);
    if (webkit_settings_get_enable_page_cache(s))
        return 27;
    webkit_settings_set_javascript_can_access_clipboard(s, FALSE);
    webkit_settings_set_enable_webrtc(s, FALSE);
    webkit_settings_set_enable_media(s, FALSE);
    webkit_settings_set_enable_webaudio(s, FALSE);
    webkit_settings_set_enable_fullscreen(s, FALSE);
    webkit_settings_set_enable_webgl(s, FALSE);
    webkit_settings_set_enable_developer_extras(s, FALSE);
    webkit_settings_set_allow_file_access_from_file_urls(s, FALSE);
    webkit_settings_set_allow_universal_access_from_file_urls(s, FALSE);
    WebKitFeatureList *features = webkit_settings_get_all_features();
    for (gsize i = 0; i < webkit_feature_list_get_length(features); ++i) {
        WebKitFeature *f = webkit_feature_list_get(features, i);
        const char *id = webkit_feature_get_identifier(f);
        if (!g_strcmp0(id, "AcceleratedCompositing") || !g_strcmp0(id, "HardwareAcceleration") ||
            !g_strcmp0(id, "ForceCompositingMode") || !g_strcmp0(id, "ThreadedScrolling"))
            webkit_settings_set_feature_enabled(s, f, FALSE);
    }
    webkit_feature_list_unref(features);
    view = webkit_web_view_get_wpe_view(web);
    g_signal_connect(web, "permission-request", G_CALLBACK(denied), NULL);
    g_signal_connect(web, "decide-policy", G_CALLBACK(policy), NULL);
    g_signal_connect(web, "script-dialog", G_CALLBACK(dialog), NULL);
    g_signal_connect(web, "load-changed", G_CALLBACK(load), NULL);
    g_signal_connect(web, "notify::uri", G_CALLBACK(uri), NULL);
    g_signal_connect(web, "notify::title", G_CALLBACK(changed), NULL);
    g_signal_connect(web, "notify::is-loading", G_CALLBACK(changed), NULL);
    g_signal_connect(web, "load-failed", G_CALLBACK(failed), NULL);
    g_signal_connect(web, "load-failed-with-tls-errors", G_CALLBACK(bad_certificate), NULL);
    g_signal_connect(web, "web-process-terminated", G_CALLBACK(died), NULL);
    g_signal_connect(view, "buffer-rendered", G_CALLBACK(paint), NULL);
    symbols = g_hash_table_new(g_direct_hash, g_direct_equal);
    g_unix_fd_add(0, G_IO_IN | G_IO_HUP | G_IO_ERR, commands, NULL);
    g_main_loop_run(g_main_loop_new(NULL, FALSE));
    return 0;
}
