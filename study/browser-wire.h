// SPDX-License-Identifier: GPL-2.0-or-later
// Bounded, local Qt/WPE transport. No widget or running display required.
#pragma once
#include <QImage>
#include <QString>
#include <QByteArray>
#include "browser-sites.h"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace {
constexpr int MaxWidth = 1920, MaxHeight = 1080, Limit = 64 * 1024;
bool validSize(int width, int height) {
    return width > 0 && width <= MaxWidth && height > 0 && height <= MaxHeight;
}
struct Header {
    char tag[4];
    quint16 x = 0, y = 0, w = 0, h = 0;
    quint32 seq = 0, len = 0, arg = 0;
    explicit Header(const char (&name)[5]) { std::memcpy(tag, name, 4); }
    bool is(const char (&name)[5]) const { return !std::memcmp(tag, name, 4); }
};
struct Packet {
    Header header{"    "};
    char data[Limit];
};
static_assert(Q_BYTE_ORDER == Q_LITTLE_ENDIAN && sizeof(Header) == 24 &&
              sizeof(Packet) == 24 + Limit);

bool pasteBytes(const QString &source, QByteArray &bytes) {
    bytes.clear();
    if (source.size() > Limit)
        return false;
    bytes = source.toUtf8();
    if (bytes.size() <= Limit)
        return true;
    bytes.clear();
    return false;
}

struct Descriptor {
    int fd = -1;
    Descriptor() = default;
    Descriptor(const Descriptor &) = delete;
    Descriptor &operator=(const Descriptor &) = delete;
    ~Descriptor() { drop("scope-exit"); }
    void drop(const char *reason) {
        if (fd >= 0) {
            std::fprintf(stderr, "descriptor-drop reason=%s\n", reason);
            ::close(std::exchange(fd, -1));
        }
    }
    void reset(int next) {
        drop("replaced");
        fd = next;
    }
    int take() { return std::exchange(fd, -1); }
};

// A descriptor may accompany any fragment of a stream notice. Never retain
// extra descriptors, even when the message is truncated or out of date.
ssize_t receiveFd(int socket, void *data, size_t size, Descriptor &pending) {
    iovec buf{data, size};
    alignas(cmsghdr) char control[CMSG_SPACE(4 * sizeof(int))]{};
    msghdr msg{};
    msg.msg_iov = &buf;
    msg.msg_iovlen = 1;
    msg.msg_control = control;
    msg.msg_controllen = sizeof control;
    ssize_t n = recvmsg(socket, &msg, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (n < 0)
        return n;
    bool ok = !(msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC));
    for (auto *c = CMSG_FIRSTHDR(&msg); c; c = CMSG_NXTHDR(&msg, c)) {
        if (c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS ||
            c->cmsg_len < CMSG_LEN(sizeof(int))) {
            ok = false;
            continue;
        }
        size_t bytes = c->cmsg_len - CMSG_LEN(0);
        ok &= bytes == sizeof(int);
        for (size_t i = 0; i + sizeof(int) <= bytes; i += sizeof(int)) {
            int fd;
            std::memcpy(&fd, CMSG_DATA(c) + i, sizeof fd);
            if (pending.fd < 0)
                pending.reset(fd);
            else {
                std::fprintf(stderr, "descriptor-drop reason=extra-rights\n");
                ::close(fd);
                ok = false;
            }
        }
    }
    if (!ok) {
        pending.drop("bad-rights");
        errno = EPROTO;
        return -1;
    }
    return n;
}

bool tabSocket(int fd) {
    int type;
    socklen_t n = sizeof type;
    sockaddr_storage peer{};
    socklen_t length = sizeof peer;
    return !getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &n) && type == SOCK_SEQPACKET &&
           !getpeername(fd, reinterpret_cast<sockaddr *>(&peer), &length) &&
           peer.ss_family == AF_UNIX;
}

bool pixelFile(int fd, int width, int height) {
    struct stat st{};
    int flags = fcntl(fd, F_GETFL);
    return validSize(width, height) && flags >= 0 && !(flags & O_PATH) &&
           (flags & O_ACCMODE) == O_RDONLY && !fstat(fd, &st) &&
           S_ISREG(st.st_mode) && st.st_size == width * height * 4;
}

// The producer may truncate an unsealed file. Read only the requested
// rows into private memory so a short read can fail without a SIGBUS.
bool copyRows(int fd, QImage &image, const Header &h) {
    int width = image.width(), height = image.height();
    if (!validSize(width, height) || image.depth() != 32 || image.bytesPerLine() != width * 4 ||
        !h.w || !h.h || h.x + h.w > width || h.y + h.h > height)
        return false;
    const int rows = h.w == width ? h.h : 1;
    for (int y = h.y; y < h.y + h.h; y += rows) {
        int offset = (y * width + h.x) * 4;
        int remaining = rows * h.w * 4;
        auto *out = image.scanLine(y) + h.x * 4;
        while (remaining) {
            ssize_t n = pread(fd, out, remaining, offset);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                return false;
            remaining -= int(n);
            offset += int(n);
            out += n;
        }
    }
    return true;
}

bool validPacket(const Packet &packet, ssize_t n, bool hasFd) {
    if (n < ssize_t(sizeof(Header)))
        return false;
    const auto &h = packet.header;
    return h.len <= Limit && n == ssize_t(sizeof h + h.len) && hasFd == h.is("FILE") &&
           (!h.len || h.is("COPY") || (h.is("ADDR") && h.len <= AddressMax) ||
            ((h.is("TITL") || h.is("DNLD")) && h.len <= TitleMax) || (h.is("ERRO") && h.len <= HostMax));
}
} // namespace
