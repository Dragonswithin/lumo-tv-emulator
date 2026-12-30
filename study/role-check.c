// SPDX-License-Identifier: GPL-2.0-or-later
// Disposable ARM guest only. Install this same fixture as the view and both
// worker executables. This also works with the extra desktop WEB slot.
#include "ipc.h"
#include <stdbool.h>

_Static_assert(UI_UID == 26189 && DESKTOP_HOME_GID == 7349, "desktop accounts");

static const char *yn(bool result) { return result ? "yes" : "no"; }

static bool absent(const char *path) {
    struct stat st;
    return lstat(path, &st) < 0 && errno == ENOENT;
}

static bool store(const char *path, uid_t uid, gid_t gid, mode_t mode) {
    struct stat st;
    return !lstat(path, &st) && S_ISDIR(st.st_mode) && st.st_uid == uid &&
           st.st_gid == gid && (st.st_mode & 07777) == mode &&
           !access(path, R_OK | W_OK | X_OK);
}

static bool sample(void) {
    static const char text[] = "Shared sample\n";
    int fd = open("/Downloads/role-check.txt",
                  O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0666);
    if (fd < 0)
        return false;
    struct stat st;
    bool ok = write(fd, text, sizeof text - 1) == sizeof text - 1 && !fstat(fd, &st) &&
              S_ISREG(st.st_mode) && st.st_uid == UI_UID && st.st_gid == DESKTOP_HOME_GID &&
              (st.st_mode & 07777) == 0660;
    mode_t mask = umask(0007);
    umask(mask);
    return !close(fd) && ok && mask == 0007;
}

// The protocols below all require the same Wayland transport. Check its
// absence, including inherited descriptors, without sending protocol requests.
static bool no_display(void) {
    const char *dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || strcmp(dir, "/tmp/session") || getenv("WAYLAND_DISPLAY") ||
        getenv("WAYLAND_SOCKET") || !absent("/tmp/session/wayland-0") ||
        !absent("/run/user/wayland-0") || !absent("/run/user/7349/wayland-0"))
        return false;
    struct rlimit limit;
    if (getrlimit(RLIMIT_NOFILE, &limit) || limit.rlim_cur != 512)
        return false;
    for (int fd = 0; fd < 512; ++fd) {
        int kind;
        socklen_t len = sizeof kind;
        if (!getsockopt(fd, SOL_SOCKET, SO_TYPE, &kind, &len)) {
            if (kind == SOCK_STREAM)
                return false;
        } else if (errno != EBADF && errno != ENOTSOCK) {
            return false;
        }
    }
    return true;
}

// No address, bind or IP connection. Preserve the distinction between the
// launcher's ENOSYS filter and an IPv6 family absent from the guest kernel.
static int stream_result(int family) {
    int fd = socket(family, SOCK_STREAM, 0);
    if (fd < 0)
        return errno;
    close(fd);
    return 0;
}

static bool report(int role, int out) {
    static const char *const names[] = {"UI", "WEB", "NET"};
    uid_t uid = UI_UID + role;
    bool identity = getuid() == uid && geteuid() == uid && getgid() == uid &&
                    getegid() == uid && getgroups(0, NULL) == (role == NET);
    bool profile = role == UI ? store("/profile", UI_UID, UI_UID, 0700) : absent("/profile");
    bool downloads = role != WEB ? store("/Downloads", UI_UID, DESKTOP_HOME_GID, 02770)
                                 : absent("/Downloads");
    bool cookies = role == NET ? store("/cookies", uid, uid, 0700) : absent("/cookies");
    bool home = absent("/home/Home"), dummy = absent("/home/Home/.ssh/dummy");
    bool pid = absent("/proc/3"), display = no_display();
    int v4 = stream_result(AF_INET), v6 = stream_result(AF_INET6);
    bool no_v6 = v6 == EAFNOSUPPORT || v6 == EPROTONOSUPPORT;
    bool sockets = role == NET ? v4 == 0 && (v6 == 0 || no_v6)
                               : v4 == ENOSYS && v6 == ENOSYS;
    bool ok = identity && profile && downloads && cookies && home && dummy && pid &&
              display && sockets;
    if (role == UI) {
        bool shared = ok && sample();
        if (dprintf(STDOUT_FILENO, "UI shared_sample_ok=%s\n", yn(shared)) < 0)
            return false;
        ok = ok && shared;
    }
    return dprintf(out,
                   "%s uid_ok=%s profile_ok=%s downloads_ok=%s cookies_ok=%s"
                   " home_hidden=%s ssh_dummy_hidden=%s proc3_hidden=%s"
                   " no_wayland=%s clipboard_blocked=%s primary_blocked=%s data_control_blocked=%s"
                   " virtual_keyboard_blocked=%s virtual_pointer_blocked=%s"
                   " screencopy_blocked=%s ext_image_capture_blocked=%s"
                   " ipv4_open=%s ipv6_open=%s ipv6_unsupported=%s pass=%s\n",
                   names[role], yn(identity), yn(profile), yn(downloads), yn(cookies),
                   yn(home), yn(dummy), yn(pid), yn(display), yn(display), yn(display),
                   yn(display), yn(display), yn(display), yn(display), yn(display),
                   yn(v4 == 0), yn(v6 == 0), yn(no_v6), yn(ok)) > 0 && ok;
}

static bool receive(int fd, char expect) {
    struct pollfd p = {.fd = fd, .events = POLLIN};
    char value;
    return poll(&p, 1, 5000) == 1 && recv(fd, &value, 1, 0) == 1 && value == expect;
}

// Use the launcher's normal private rendezvous and one sequence-packet pair
// per worker. The UI exits after both reports and the supervisor reaps them.
static bool child(int role) {
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair))
        return false;
    int ch = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    struct sockaddr_un addr = where(paths[role]);
    bool ok = ch >= 0 && !connect(ch, (struct sockaddr *)&addr, sizeof addr) && peer_uid(ch) == 0;
    if (ok) {
        uint64_t id = role;
        transfer(ch, &pair[1], &id, 1);
    }
    close(pair[1]);
    // launch.c directs both workers' stdout to /dev/null. Relay this
    // fixture's fixed diagnostic line over their private WebKit channel.
    char line[512];
    struct pollfd p = {.fd = pair[0], .events = POLLIN};
    ok = ok && receive(ch, 'Y') && poll(&p, 1, 5000) == 1;
    ssize_t n = ok ? recv(pair[0], line, sizeof line, MSG_TRUNC) : -1;
    ok = n > 0 && n < (ssize_t)sizeof line && line[n-1] == '\n' &&
         write(STDOUT_FILENO, line, n) == n && receive(pair[0], 'Y');
    close(pair[0]);
    if (ch >= 0)
        close(ch);
    return ok;
}

int main(int argc, char **argv) {
    if (argc != 3 || !getuid() || getpid() != 2 || getppid() != 1 ||
        prctl(PR_GET_SECCOMP) != 2 || prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1)
        return 2;
    if (!strcmp(argv[0], "/view")) {
        bool ui = report(UI, STDOUT_FILENO);
        bool web = child(WEB);
        bool net = child(NET);
        bool ok = ui && web && net;
        return dprintf(STDOUT_FILENO, "ROLE_CHECK pass=%s\n", yn(ok)) > 0 && ok ? 0 : 1;
    }
    int role = !strcmp(argv[0], HELPER "/WPEWebProcess") ? WEB :
               !strcmp(argv[0], HELPER "/WPENetworkProcess") ? NET : 0;
    char *end;
    long fd = strtol(argv[2], &end, 10);
    if (!role || strcmp(argv[1], role == WEB ? "1" : "2") || *end || fd < 3 || fd >= 512)
        return 2;
    check_ipc((int)fd);
    char result = report(role, (int)fd) ? 'Y' : 'N';
    if (send((int)fd, &result, 1, MSG_NOSIGNAL) != 1)
        return 1;
    // Let the UI finish both reports and exit first. The launcher reaps us.
    return poll(NULL, 0, 15000) == 0 ? 1 : 2;
}
