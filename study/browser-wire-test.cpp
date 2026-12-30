// SPDX-License-Identifier: GPL-2.0-or-later
// QtCore and QtGui only. No application, display, browser or radio.
#include "browser-wire.h"
#include <QTemporaryFile>
#include <cstdlib>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            std::fprintf(stderr, "wire check failed at line %d: %s\n", __LINE__, #expr);           \
            std::exit(1);                                                                          \
        }                                                                                          \
    } while (0)

static void rights(int socket, int fd, unsigned count = 1) {
    char byte = 'L';
    iovec vec{&byte, 1};
    int files[5] = {fd, fd, fd, fd, fd};
    CHECK(count <= 5);
    alignas(cmsghdr) char data[CMSG_SPACE(sizeof files)]{};
    msghdr msg{};
    msg.msg_iov = &vec;
    msg.msg_iovlen = 1;
    msg.msg_control = data;
    msg.msg_controllen = CMSG_SPACE(count * sizeof(int));
    auto *c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET;
    c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(count * sizeof(int));
    std::memcpy(CMSG_DATA(c), files, count * sizeof(int));
    CHECK(sendmsg(socket, &msg, MSG_NOSIGNAL) == 1);
}

static void pictures(int tx, int rx, int Width, int Height) {
    CHECK(qEnvironmentVariableIsSet("TMPDIR"));
    QTemporaryFile writer;
    CHECK(writer.open() && writer.resize(Width * Height * 4));
    int fd = open(writer.fileName().toLocal8Bit().constData(), O_RDONLY | O_CLOEXEC);
    CHECK(fd >= 0 && unlink(writer.fileName().toLocal8Bit().constData()) == 0);
    writer.setAutoRemove(false);
    CHECK(!pixelFile(writer.handle(), Width, Height) && !tabSocket(fd));
    rights(tx, fd);
    close(fd);
    Descriptor pixels;
    char byte;
    CHECK(receiveFd(rx, &byte, 1, pixels) == 1 && pixelFile(pixels.fd, Width, Height));
    CHECK(!pixelFile(pixels.fd, Width - 1, Height));
    QImage image(Width, Height, QImage::Format_ARGB32_Premultiplied);
    image.fill(0xff112233u);
    Header h("RECT");
    h.x = Width - 1;
    h.y = Height - 2;
    h.w = 1;
    h.h = 2;
    QImage wrong(1, 1, QImage::Format_Grayscale8);
    CHECK(!copyRows(pixels.fd, wrong, h));
    for (int y = h.y; y < Height; ++y) {
        const quint32 color = 0xff000000u + y;
        CHECK(pwrite(writer.handle(), &color, 4, (y * Width + h.x) * 4) == 4);
    }
    CHECK(copyRows(pixels.fd, image, h));
    for (int y = h.y; y < Height; ++y) {
        CHECK(image.pixel(h.x, y) == 0xff000000u + y);
        CHECK(image.pixel(h.x - 1, y) == 0xff112233u);
    }
    CHECK(image.pixel(h.x, h.y - 1) == 0xff112233u);
    h.w = 2;
    CHECK(!copyRows(pixels.fd, image, h));
    h.w = 0;
    CHECK(!copyRows(pixels.fd, image, h));
    h.x = 0;
    h.w = Width;
    h.h = 3;
    CHECK(!copyRows(pixels.fd, image, h));
    h.h = 2;
    CHECK(copyRows(pixels.fd, image, h));
    CHECK(image.pixel(0, h.y) == 0 && image.pixel(0, h.y - 1) == 0xff112233u);
    CHECK(writer.resize(Width * Height * 4 - 1));
    CHECK(!pixelFile(pixels.fd, Width, Height) && !copyRows(pixels.fd, image, h));
}

int main() {
    QByteArray text;
    const QString boundary(32768, QChar(0xe9));
    CHECK(pasteBytes(boundary, text) && text.size() == 65536 &&
          QString::fromUtf8(text) == boundary);
    CHECK(!pasteBytes(boundary + "!", text) && text.isEmpty());
    CHECK(!pasteBytes(QString(65537, 'a'), text) && text.isEmpty());
    int stream[2], page[2];
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, stream) == 0);
    CHECK(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, page) == 0);
    CHECK(!tabSocket(stream[0]) && !pixelFile(page[0], 1, 1));
    Descriptor pending;
    char notice[4];
    rights(stream[0], page[1]);
    CHECK(receiveFd(stream[1], notice, sizeof notice, pending) == 1);
    CHECK(tabSocket(pending.fd) && (fcntl(pending.fd, F_GETFD) & FD_CLOEXEC));
    CHECK(write(stream[0], "IVE", 3) == 3);
    CHECK(receiveFd(stream[1], notice + 1, 3, pending) == 3);
    CHECK(!std::memcmp(notice, "LIVE", 4));
    close(page[1]);
    int rx = pending.take(), tx = page[0];
    for (unsigned count : {2u, 5u}) {
        rights(stream[0], tx, count);
        CHECK(receiveFd(stream[1], notice, sizeof notice, pending) == -1);
        CHECK(errno == EPROTO && pending.fd == -1);
    }
    close(stream[0]);
    close(stream[1]);

    Packet sent{Header("COPY"), {}}, got{Header("    "), {}};
    CHECK(sizeof sent.data == 65536);
    sent.header.len = sizeof sent.data;
    std::memset(sent.data, 'A', sizeof sent.data);
    sent.data[sizeof sent.data - 1] = 'Z';
    CHECK(send(tx, &sent, sizeof sent, MSG_NOSIGNAL) == ssize_t(sizeof sent));
    CHECK(receiveFd(rx, &got, sizeof got, pending) == ssize_t(sizeof got));
    CHECK(pending.fd == -1 && got.header.is("COPY") && got.header.len == 65536);
    CHECK(!std::memcmp(got.data, sent.data, sizeof sent.data));
    CHECK(validPacket(got, sizeof got, false) && !validPacket(got, sizeof got, true));
    CHECK(!validPacket(got, sizeof got - 1, false));
    CHECK(send(tx, &sent, 3, MSG_NOSIGNAL) == 3);
    ssize_t shortRead = receiveFd(rx, &got, sizeof got, pending);
    CHECK(shortRead == 3 && !validPacket(got, shortRead, false));
    CHECK(send(tx, &sent, sizeof sent, MSG_NOSIGNAL) == ssize_t(sizeof sent));
    CHECK(receiveFd(rx, &got, sizeof got - 1, pending) == -1 && errno == EPROTO);
    got.header = Header("FILE");
    CHECK(validPacket(got, sizeof(Header), true) && !validPacket(got, sizeof(Header), false));
    got.header = Header("LONG");
    CHECK(validPacket(got, sizeof(Header), false));
    got.header.len = 1;
    CHECK(!validPacket(got, sizeof(Header) + 1, false));
    got.header = Header("ADDR");
    got.header.len = 2048;
    CHECK(validPacket(got, sizeof(Header) + 2048, false));
    got.header.len = 2049;
    CHECK(!validPacket(got, sizeof(Header) + 2049, false));
    got.header = Header("TITL");
    got.header.len = 257;
    CHECK(!validPacket(got, sizeof(Header) + 257, false));
    got.header = Header("ERRO");
    got.header.len = 254;
    CHECK(!validPacket(got, sizeof(Header) + 254, false));
    got.header = Header("STAT");
    got.header.len = 1;
    CHECK(!validPacket(got, sizeof(Header) + 1, false));
    got.header = Header("COPY");
    got.header.len = Limit + 1;
    CHECK(!validPacket(got, sizeof(Header) + Limit + 1, false));
    CHECK(!validSize(0, 1) && !validSize(1, 0) && !validSize(1921, 600) && !validSize(1280, 1081));
    pictures(tx, rx, 1260, 533);
    pictures(tx, rx, 917, 415);
    pictures(tx, rx, 1920, 1080);
    close(tx);
    CHECK(receiveFd(rx, &got, sizeof got, pending) == 0);
    close(rx);
    std::puts("Browser wire checks passed");
}
