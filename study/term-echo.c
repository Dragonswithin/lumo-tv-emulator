/* Synthetic end of the guest-only QTerminal check. No shell, no user input
 * log. The status file contains fixed pass markers and terminal dimensions. */
#define _DEFAULT_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static int status_fd;
static struct winsize initial;
static const char sample[] = "LumoCafé";

/* On 3.10 use a pinned directory and single-component names. No shell reads
 * the shared files. Accept exactly a generated Ed25519 public line without
 * comments or options, published once by the other side of this visit. */
static int exchange(int publish) {
    int server = geteuid() == 0;
    if ((!server && geteuid() != 7349) || isatty(publish ? 0 : 1)) return 2;
    int dir = open(server ? "/exchange" : "/home/Home/.lab-public",
                   O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
    struct stat st;
    if (dir < 0 || fstat(dir, &st) || st.st_uid != 7349 ||
        (st.st_mode & 07777) != 0700) return 2;
    const char *name = (server == publish) ? "host.pub" : "client.pub";
    int fd = 0;
    if (!publish) {
        for (int i = 0; i < 300; i++) {
            fd = openat(dir, name, O_RDONLY | O_NONBLOCK | O_NOFOLLOW);
            if (fd >= 0) {
                if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_nlink != 1 ||
                    st.st_uid != (server ? 7349 : 0)) return 2;
                if ((st.st_mode & 07777) == 0444) break;
                close(fd);
                fd = -1;
            } else if (errno != ENOENT && errno != EACCES) return 2;
            usleep(100000);
        }
        if (fd < 0) return 2;
    }
    char line[82];
    FILE *input = fdopen(fd, "r");
    if (!input || fread(line, 1, sizeof line, input) != 81 || !feof(input) ||
        memcmp(line, "ssh-ed25519 ", 12) || line[80] != '\n') return 2;
    for (int i = 12; i < 80; ++i)
        if (!((line[i] >= 'a' && line[i] <= 'z') || (line[i] >= 'A' && line[i] <= 'Z') ||
              (line[i] >= '0' && line[i] <= '9') || line[i] == '+' || line[i] == '/')) return 2;
    if (!publish) return write(1, line, 81) != 81;
    fd = openat(dir, name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    return fd < 0 || write(fd, line, 81) != 81 || fchmod(fd, 0444) || close(fd);
}

static int next(int ms) {
    struct pollfd p = {STDIN_FILENO, POLLIN, 0};
    unsigned char byte;
    int n;
    do n = poll(&p, 1, ms); while (n < 0 && errno == EINTR);
    return n > 0 && read(0, &byte, 1) == 1 ? byte : -1;
}

static void record(const char *tag) {
    dprintf(status_fd, "%s\n", tag);
}

static void measure_size(int first) {
    struct winsize w;
    if (ioctl(0, TIOCGWINSZ, &w) || !w.ws_row || !w.ws_col) return;
    dprintf(status_fd, "grid %u x %u\n", w.ws_col, w.ws_row);
    if (first) initial = w;
    else if (initial.ws_col && (w.ws_col != initial.ws_col || w.ws_row != initial.ws_row))
        record("resize");
}

static void select_sample(void) {
    fputs("\033[?2004h\033[2J\033[H", stdout);
    for (int row = 3; row <= 9; ++row)
        printf("\033[%d;20H%s", row, sample);
    fputs("\033[12;5H\033[48;5;202m    256 colours    \033[0m  "
          "\033[48;2;28;107;91m    True colour    \033[0m", stdout);
}

/* Check just the one generated token. Never echo or log the clipboard. */
static void paste(void) {
    size_t n = 0;
    int matches = 1;
    int ch;
    while ((ch = next(1000)) >= 0 && ch != 27) {
        if (n >= sizeof(sample) - 1 || ch != (unsigned char)sample[n]) matches = 0;
        ++n;
    }
    if (ch != 27) return;
    for (const char *p = "[201~"; *p; ++p)
        if (next(1000) != *p) return;
    record("bracketed");
    if (matches && n == sizeof(sample) - 1) record("utf8");
    else record("paste-mismatch");
}

static void unbracketed(void) {
    for (size_t i = 1; i < sizeof(sample) - 1; ++i)
        if (next(400) != (unsigned char)sample[i]) return;
    record("unbracketed-utf8");
}

static void escape(void) {
    int code = next(1000);
    if (code == 'x') { record("alt"); return; }
    if (code != '[' && code != 'O') return;
    char seq[48];
    size_t n = 0;
    while (n < sizeof(seq) - 1) {
        int ch = next(1000);
        if (ch < 0) return;
        seq[n++] = (char)ch;
        if (ch >= 64 && ch <= 126) break;
    }
    seq[n] = 0;
    if (code == 'O' && !strcmp(seq, "M")) record("shift-return");
    if (!strcmp(seq, "A")) record("up");
    if (!strcmp(seq, "200~")) paste();
    if (!strncmp(seq, "<65;", 4) && seq[n-1] == 'M') {
        static int ticks;
        if (!ticks) record("wheel");
        ++ticks;
        printf("\033[4;4H\033[4%dm     Wheel %d     \033[0m", 4 + ticks % 2, ticks);
    }
}

static double seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static void scroll(void) {
    unsigned lines = 0;
    fputs("\033[2J\033[H", stdout);
    double start = seconds();
    while (seconds() - start < 9) {
        for (int i = 0; i < 4; ++i, ++lines)
            printf("\033[4%um  %05u    North coast    %3u km     %4u m    "
                   "Follow the ridge to the lake.  \033[0m\r\n",
                   1 + lines % 6, lines, lines % 63, lines % 1400);
        fflush(stdout);
        usleep(8000);
    }
    dprintf(status_fd, "lines %u\n", lines);
    record("flood");
}

static void preview(void) {
    fputs("\033[2J\033[H\033[3;5H\033[1;36mWeekend in the hills\033[0m"
          "\033[5;5H\033[90mTime      Location             Route\033[0m"
          "\033[7;5H08:30     Lakeside café        Meet at the entrance"
          "\033[9;5H10:00     North ridge          Follow the blue markers"
          "\033[11;5H12:30     Birch grove          Lunch by the stream"
          "\033[13;5H15:45     Old station          Train home"
          "\033[16;5H\033[48;2;28;107;91m  8.2 km  \033[0m  "
          "\033[48;2;44;75;123m  360 m ascent  \033[0m", stdout);
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--publish")) return exchange(1);
    if (argc == 2 && !strcmp(argv[1], "--receive")) return exchange(0);
    if (argc != 1) return 2;
    struct termios saved, raw;
    if (!geteuid() || !isatty(1) || tcgetattr(0, &saved)) return 2;
    status_fd = open("/run/user/echo.status", O_CREAT|O_EXCL|O_NOFOLLOW|O_WRONLY, 0600);
    if (status_fd < 0) return 2;
    raw = saved;
    cfmakeraw(&raw);
    if (tcsetattr(0, TCSANOW, &raw)) return 2;
    fputs("\033]2;Route notes\007\033[?25l\033[?2004h", stdout);
    preview();
    fflush(stdout);
    measure_size(1);
    record("ready");
    int rc = 1, keyed = 0;
    for (;;) {
        int c = next(30000);
        if (c < 0 || c == 'q') { rc = c != 'q'; break; }
        switch (c) {
        case 3: record("copy-shortcut-forwarded"); break;
        case 22: record("paste-shortcut-forwarded"); break;
        case 'L': unbracketed(); break;
        case 'k': keyed = 1; record("keyboard"); break;
        case 'j': if (keyed == 1) { keyed = 2; record("continued"); } break;
        case 'J': record("shift"); break;
        case 24: record("ctrl"); break;
        case 13: record("return"); break;
        case 27: escape(); break;
        case 'r': measure_size(0); break;
        case 't': select_sample(); break;
        case 'v': preview(); break;
        case 'h': fputs("\033[?1000h\033[?1006h", stdout); break;
        case 'x': fputs("\033[?1006l\033[?1000l", stdout); break;
        case 'a': case 'b':
            printf("\033[4;5H\033[48;2;%sm                        \033[0m",
                   c == 'a' ? "37;196;115" : "219;71;153");
            break;
        case 's': scroll(); break;
        }
        fflush(stdout);
    }
    fputs("\033[?1006l\033[?1000l\033[?2004l\033[?25h\033[0m\r\n", stdout);
    fflush(stdout);
    tcsetattr(0, TCSANOW, &saved);
    close(status_fd);
    return rc;
}
