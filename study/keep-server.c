// SPDX-License-Identifier: GPL-2.0-or-later
// Inside the existing disposable HTTPS chroot. Only the private test alias
// exists. Each response is an immutable prebuilt HTTP/1.1 resource.
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <openssl/ssl.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static SSL_CTX *context;
static atomic_int active;

static int serve(SSL *s) {
    char input[8192];
    int used = 0;
    // WebKit does not pipeline here. Bound the whole request header.
    while (used < (int)sizeof input - 1) {
        int n = SSL_read(s, input + used, sizeof input - 1 - used);
        if (n <= 0) return 0;
        used += n;
        input[used] = 0;
        if (used >= 4 && !memcmp(input + used - 4, "\r\n\r\n", 4)) break;
    }
    const char get[] = "GET /plain/";
    if (strncmp(input, get, sizeof get - 1) || !strstr(input, "\r\n\r\n")) return 0;
    char *name = input + sizeof get - 1;
    size_t len = strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789-.");
    if (!len || len > 48 || *name == '.' || strncmp(name + len, " HTTP/1.1\r\n", 11)) return 0;
    name[len] = 0;
    int f = open(name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    if (f < 0) return 0;
    int ok = 1;
    char bytes[8192];
    for (;;) {
        ssize_t n = read(f, bytes, sizeof bytes);
        if (!n) break;
        if (n < 0 || SSL_write(s, bytes, (int)n) != n) {
            ok = 0;
            break;
        }
    }
    close(f);
    return ok;
}

static void *connection(void *arg) {
    int fd = (int)(intptr_t)arg;
    SSL *s = SSL_new(context);
    if (s && SSL_set_fd(s, fd) && SSL_accept(s) == 1)
        while (serve(s)) {}
    SSL_free(s);
    close(fd);
    atomic_fetch_sub(&active, 1);
    return NULL;
}

int main(void) {
    if (getuid() != 7351 || geteuid() != 7351 || chdir("/www/plain")) return 2;
    signal(SIGPIPE, SIG_IGN);
    context = SSL_CTX_new(TLS_server_method());
    if (!context || !SSL_CTX_use_certificate_file(context, "/leaf.pem", SSL_FILETYPE_PEM) ||
        !SSL_CTX_use_PrivateKey_file(context, "/leaf.key", SSL_FILETYPE_PEM)) return 3;
    int listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_in addr = {.sin_family=AF_INET, .sin_port=htons(8443)};
    if (listener < 0 || !inet_pton(AF_INET, "11.24.36.49", &addr.sin_addr) ||
        bind(listener, (struct sockaddr *)&addr, sizeof addr) || listen(listener, 64)) return 4;
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) || pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED)
        || pthread_attr_setstacksize(&attr, 256 * 1024)) return 5;
    for (;;) {
        int fd = accept(listener, NULL, NULL);
        if (fd < 0) {
            if (errno == EINTR) continue;
            return 6;
        }
        pthread_t thread;
        if (atomic_fetch_add(&active, 1) >= 64 ||
            pthread_create(&thread, &attr, connection, (void *)(intptr_t)fd)) return 7;
    }
}
