// SPDX-License-Identifier: GPL-2.0-or-later
// Websites in the tab that begins with the start page. desktop-view.c includes
// this file once. It has what the person typed, where a page may go, its downloads
// and what the browser's window hears about it. Everything else of a tab stays there.
//
// The way out is the relay on this tab's own loopback (relay_guard). Whether a
// site may be reached is decided there and by lumo-net, never here.
//
// From the window: OPEN with what was typed, BACK, FWRD, RELD and STOP.
// To the window:
//   ADDR  the address that is loaded, and SECURE | SAME_PAGE
//   TITL  the page's title
//   STAT  LOADING | HAS_BACK | HAS_FORWARD
//   ERRO  a reason and the host or the file that it is about. The tab lives on.
// TITL and STAT begin with the first of these commands. A window without an address
// field knows neither, and would give up the tab.
#pragma once

enum { ADDRESS_MAX = 2048, TITLE_MAX = 256, HOST_MAX = 253 };
enum { SECURE = 1, SAME_PAGE = 2 };
enum { LOADING = 1, HAS_BACK = 2, HAS_FORWARD = 4 };
enum { NO_CONNECTION = 1, BAD_CERTIFICATE, WRONG_CLOCK, NOT_AN_ADDRESS, NOT_A_PAGE };
// The same message, with the name of the file.
enum { DOWNLOADING = 6, DOWNLOADED, NOT_DOWNLOADED };
// A page can change its title and address all the time. The window hears the
// last state ten times a second at most.
enum { REPORT_MS = 100 };

static gboolean online, spoken_to;
// What the window has heard last.
static char shown[ADDRESS_MAX + 1], heading[TITLE_MAX + 1];
static uint32_t state = UINT32_MAX;
static guint reporting;

static gboolean is_site(const char *address) {
    return address && (!g_ascii_strncasecmp(address, "https://", 8) ||
                       !g_ascii_strncasecmp(address, "http://", 7));
}

// NULL if there is no host, or a name and password before it. Those can make
// one site look like another in the address field.
static char *host_of(const char *address) {
    const GUriFlags flags = G_URI_FLAGS_HAS_PASSWORD | G_URI_FLAGS_PARSE_RELAXED;
    g_autoptr(GUri) parts = g_uri_parse(address, flags, NULL);
    const char *host = parts ? g_uri_get_host(parts) : NULL;
    if (!host || !*host || strlen(host) > HOST_MAX || g_uri_get_user(parts))
        return NULL;
    return g_strdup(host);
}

// The address for what the person typed, or NULL. A word alone is none: no
// search service hears what somebody types.
static char *address_for(const char *typed) {
    g_autofree char *text = g_strstrip(g_strdup(typed));
    if (!*text || strlen(text) > ADDRESS_MAX - 8)
        return NULL;
    for (const char *p = text; *p; ++p)
        if (g_ascii_isspace(*p) || g_ascii_iscntrl(*p))
            return NULL;
    gboolean complete = strstr(text, "://") != NULL;
    if (complete && !is_site(text))
        return NULL;
    g_autofree char *full = complete ? g_strdup(text) : g_strconcat("https://", text, NULL);
    g_autofree char *host = host_of(full);
    if (!host)
        return NULL;
    if (complete)
        return g_steal_pointer(&full);
    // Devices at home rarely have a certificate.
    gboolean at_home = g_hostname_is_ip_address(host) || g_str_has_suffix(host, ".local") ||
                       g_str_has_suffix(host, ".lan") || g_str_has_suffix(host, ".home.arpa");
    if (at_home)
        return g_strconcat("http://", text, NULL);
    return strchr(host, '.') ? g_steal_pointer(&full) : NULL;
}

static void tell(uint32_t reason, const char *text) {
    post((Header){.tag = {'E', 'R', 'R', 'O'}, .length = text ? strlen(text) : 0, .arg = reason},
         text, -1);
}

static void complain(uint32_t reason, const char *address) {
    g_autofree char *host = address ? host_of(address) : NULL;
    tell(reason, host);
}

static gboolean same_origin(const char *a, const char *b) {
    const char *x = strstr(a, "://"), *y = strstr(b, "://");
    if (!x || !y)
        return FALSE;
    size_t n = x + 3 - a + strcspn(x + 3, "/?#"), m = y + 3 - b + strcspn(y + 3, "/?#");
    return n == m && !g_ascii_strncasecmp(a, b, n);
}

static void show_address(const char *address, gboolean same_page) {
    GTlsCertificate *certificate;
    GTlsCertificateFlags errors;
    gboolean secure = !g_ascii_strncasecmp(address, "https://", 8) &&
                      webkit_web_view_get_tls_info(web, &certificate, &errors) && !errors;
    g_strlcpy(shown, address, sizeof shown);
    post((Header){.tag = {'A', 'D', 'D', 'R'},
                  .length = strlen(shown),
                  .arg = (secure ? SECURE : 0) | (same_page ? SAME_PAGE : 0)},
         shown, -1);
}

static gboolean report(gpointer unused) {
    reporting = 0;
    if (!committed)
        return G_SOURCE_REMOVE;
    // WebKit names a new address as soon as a load begins. Until its page has
    // arrived, the window must not hear of another site.
    const char *address = webkit_web_view_get_uri(web);
    if (address && strncmp(address, shown, ADDRESS_MAX) && same_origin(address, shown))
        show_address(address, TRUE);
    uint32_t now = (webkit_web_view_is_loading(web) ? LOADING : 0) |
                   (webkit_web_view_can_go_back(web) ? HAS_BACK : 0) |
                   (webkit_web_view_can_go_forward(web) ? HAS_FORWARD : 0);
    if (now != state) {
        state = now;
        post((Header){.tag = {'S', 'T', 'A', 'T'}, .arg = state}, NULL, -1);
    }
    const char *text = webkit_web_view_get_title(web);
    char title[TITLE_MAX + 1] = "";
    for (const char *p = text; p && *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        size_t used = strlen(title);
        if (used + 6 > TITLE_MAX)
            break;
        title[used + g_unichar_to_utf8(g_unichar_isprint(c) ? c : ' ', title + used)] = 0;
    }
    if (strcmp(title, heading)) {
        g_strlcpy(heading, title, sizeof heading);
        post((Header){.tag = {'T', 'I', 'T', 'L'}, .length = strlen(heading)}, heading, -1);
    }
    return G_SOURCE_REMOVE;
}

static void soon(void) {
    if (spoken_to && !reporting)
        reporting = g_timeout_add(REPORT_MS, report, NULL);
}

static void changed(WebKitWebView *v, GParamSpec *spec, gpointer unused) { soon(); }

// The start page has its address only from the window or the history. A site
// cannot send the tab back to it.
static gboolean may_go(WebKitNavigationAction *action, const char *address) {
    if (is_site(address)) {
        g_autofree char *host = host_of(address);
        return host != NULL;
    }
    if (!g_strcmp0(address, location)) {
        WebKitNavigationType type = webkit_navigation_action_get_navigation_type(action);
        return !committed || type == WEBKIT_NAVIGATION_TYPE_BACK_FORWARD ||
               (type == WEBKIT_NAVIGATION_TYPE_RELOAD && !strcmp(shown, location));
    }
    // Frames without an address of their own. The main one is looked at again
    // when it arrives.
    return committed && address &&
           (g_str_has_prefix(address, "about:") || g_str_has_prefix(address, "blob:") ||
            g_str_has_prefix(address, "data:"));
}

static gboolean site_policy(WebKitPolicyDecision *decision, WebKitPolicyDecisionType type) {
    if (type == WEBKIT_POLICY_DECISION_TYPE_RESPONSE) {
        WebKitResponsePolicyDecision *response = WEBKIT_RESPONSE_POLICY_DECISION(decision);
        // A site that gives a name wants the file to be saved.
        const char *name = webkit_uri_response_get_suggested_filename(
            webkit_response_policy_decision_get_response(response));
        gboolean shown = webkit_response_policy_decision_is_mime_type_supported(response);
        if (shown && !name)
            return FALSE;
        if (webkit_response_policy_decision_is_main_frame_main_resource(response))
            webkit_policy_decision_download(decision);
        else if (shown)
            return FALSE;
        else
            webkit_policy_decision_ignore(decision);
        return TRUE;
    }
    WebKitNavigationAction *action = webkit_navigation_policy_decision_get_navigation_action(
        WEBKIT_NAVIGATION_POLICY_DECISION(decision));
    const char *address = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
    if (type == WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION && may_go(action, address)) {
        // Before WebKit chooses its process, see launcher-watch.h. Frames come here
        // too and nothing tells them apart.
        tell_launcher('N');
        return FALSE;
    }
    // A link for a new window opens here, but only if the person has chosen it.
    if (type == WEBKIT_POLICY_DECISION_TYPE_NEW_WINDOW_ACTION && is_site(address) &&
        webkit_navigation_action_is_user_gesture(action))
        webkit_web_view_load_uri(web, address);
    webkit_policy_decision_ignore(decision);
    return TRUE;
}

static void arrived(const char *address) {
    if (!is_site(address) && g_strcmp0(address, location) && g_strcmp0(address, "about:blank")) {
        // A page without a site has nothing true to show in the address field.
        complain(NOT_A_PAGE, NULL);
        webkit_web_view_load_uri(web, location);
        address = "about:blank";
    }
    show_address(address, FALSE);
}

static gboolean site_failed(const char *address, const GError *error) {
    gboolean asked = g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED) ||
                     g_error_matches(error, WEBKIT_POLICY_ERROR,
                                     WEBKIT_POLICY_ERROR_FRAME_LOAD_INTERRUPTED_BY_POLICY_CHANGE);
    if (!asked)
        complain(NO_CONNECTION, address);
    soon();
    return TRUE; // The page before it stays, without WebKit's own error page.
}

// Nobody can go on in spite of it. A certificate that is not valid yet is
// nearly always a TV whose clock is behind.
static gboolean site_certificate(const char *address, GTlsCertificateFlags errors) {
    complain(errors & G_TLS_CERTIFICATE_NOT_ACTIVATED ? WRONG_CLOCK : BAD_CERTIFICATE, address);
    soon();
    return TRUE;
}

// The network process writes the file itself. Its name comes from the site: no
// folder, not hidden, and a number if there is one with this name already.
static gboolean download_to(WebKitDownload *download, char *suggested, gpointer unused) {
    g_autofree char *name = g_utf8_make_valid(suggested ? suggested : "", -1);
    for (char *p = name; *p; ++p)
        if (*p == '/' || *p == '\\' || g_ascii_iscntrl(*p))
            *p = '_';
    const char *begin = name + strspn(name, ". ");
    if (!*begin)
        begin = "Download";
    const char *end = strrchr(begin, '.');
    if (!end || end == begin || strlen(end) > 12)
        end = begin + strlen(begin);
    int stem = MIN(end - begin, 150);
    while (stem < end - begin && (begin[stem] & 0xc0) == 0x80)
        --stem;
    g_autofree char *path = g_strdup_printf("/Downloads/%.*s%s", stem, begin, end);
    struct stat there;
    for (int n = 2; !lstat(path, &there); ++n) {
        g_free(path);
        path = g_strdup_printf("/Downloads/%.*s (%d)%s", stem, begin, n, end);
    }
    webkit_download_set_allow_overwrite(download, FALSE);
    webkit_download_set_destination(download, path);
    tell(DOWNLOADING, strrchr(path, '/') + 1);
    return TRUE;
}

static void download_failed(WebKitDownload *download, GError *error, gpointer unused) {
    g_object_set_data(G_OBJECT(download), "failed", download);
}

// This comes after a failure too.
static void download_ended(WebKitDownload *download, gpointer unused) {
    const char *path = webkit_download_get_destination(download);
    const char *name = path ? strrchr(path, '/') : NULL;
    gboolean failed = g_object_get_data(G_OBJECT(download), "failed") != NULL;
    tell(failed ? NOT_DOWNLOADED : DOWNLOADED, name ? name + 1 : NULL);
}

static void download_started(WebKitNetworkSession *net, WebKitDownload *download, gpointer unused) {
    g_signal_connect(download, "decide-destination", G_CALLBACK(download_to), NULL);
    g_signal_connect(download, "failed", G_CALLBACK(download_failed), NULL);
    g_signal_connect(download, "finished", G_CALLBACK(download_ended), NULL);
}

// Whether this message was one for websites.
static gboolean site_command(const Header *h, const char *text) {
    if (!online)
        return FALSE;
    if (!memcmp(h->tag, "OPEN", 4)) {
        g_autofree char *address = address_for(text);
        if (address)
            webkit_web_view_load_uri(web, address);
        else
            complain(NOT_AN_ADDRESS, NULL);
    } else if (!memcmp(h->tag, "BACK", 4))
        webkit_web_view_go_back(web);
    else if (!memcmp(h->tag, "FWRD", 4))
        webkit_web_view_go_forward(web);
    else if (!memcmp(h->tag, "RELD", 4))
        webkit_web_view_reload(web);
    else if (!memcmp(h->tag, "STOP", 4))
        webkit_web_view_stop_loading(web);
    else
        return FALSE;
    spoken_to = TRUE;
    soon();
    return TRUE;
}
