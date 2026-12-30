// SPDX-License-Identifier: GPL-2.0-or-later
// Private labwc guest. The broker stream carries four-byte requests and
// six-byte notices. Only LIVE passes a connected socket. Pixel and input
// packets stay between Qt and that tab's WPE process.
#include "browser-wire.h"
#include "browser-frame.h"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDeadlineTimer>
#include <QFile>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPainter>
#include <QPushButton>
#include <QSet>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSocketNotifier>
#include <QTabBar>
#include <QTimer>
#include <QVBoxLayout>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <sys/socket.h>
#include <unistd.h>
#include <utility>

namespace {
enum State { Loading, Ready, Failed, Full, Sleeping, Stopped, Clock, Certificate };
struct Tab {
    QList<int> history;
    int pos = -1, host = -1, zoom = 100;
    quint8 generation = 0;
    quint64 document = 0, total = 0;
    Descriptor socket, pixels;
    QSocketNotifier *reader = nullptr;
    QImage image;
    QSize requested, surface;
    bool sizing = false;
    State state = Loading;
    bool frameReceived = false;
    bool saving = false;
    QString result;
    Site web;

    bool live() const { return state == Loading || state == Ready; }
    void disconnect(const char *reason) {
        if (reader) {
            reader->setEnabled(false);
            reader->deleteLater();
            reader = nullptr;
        }
        socket.drop(reason);
        pixels.drop(reason);
        image = {};
        requested = surface = {};
        sizing = false;
        host = -1;
        saving = false;
        result.clear();
        web.gone();
        total = 0;
        ++document;
    }
};
} // namespace

class Browser final : public QWidget {
    QStringList names{"plain", "medium", "heavy", "pressure", "desk"};
    const bool testing = qEnvironmentVariableIsSet("LUMO_BROWSER_TEST");
    std::array<Tab, 3> tabs;
    QTabBar *strip = new QTabBar;
    QComboBox *address = new QComboBox;
    QLabel *origin = new QLabel, *status = new QLabel;
    QPushButton *back, *forward, *add, *stop;
    QShortcut *cancelLoad;
    QAction *save;
    QWidget *page = new QWidget;
    QTimer settled;
    int input, output;
    QSocketNotifier *writer;
    QByteArray requests;
    uchar notice[6]{};
    int used = 0;
    Descriptor pending;
    std::unique_ptr<Packet> incoming = std::make_unique<Packet>();
    quint32 sequence = 0;
    struct {
        int tab = -1;
        quint64 document = 0;
        quint32 seq = 0;
        QDeadlineTimer deadline;
        bool cut = false;
    } copy;
    QSet<quint32> pressed;
    int inputTab = -1;
    bool dragging = false;
    QPoint last;
    FirstFrame firstFrame;
    bool retryPending = false, retried = false;

    QString title(int i) const { return names[i] == "start" ? "New tab" : names[i]; }
    int slot() const { return strip->tabData(strip->currentIndex()).toInt(); }
    QString url(int i) const {
        if (names[i] == "secure")
            return "https://127.0.0.1:8443/plain/index.html";
        return "desk://" + names[i] + "/index.html";
    }
    int site(const QString &text) const {
        for (int i = 0; i < names.size(); ++i)
            if (text == names[i] || text == url(i))
                return i;
        return -1;
    }
    // The tab that began with the start page goes on to websites.
    bool onStart(const Tab &tab) const {
        return tab.pos >= 0 && names[tab.history[tab.pos]] == "start";
    }
    int tabAt(int id) const {
        for (int i = 0; i < strip->count(); ++i)
            if (strip->tabData(i).toInt() == id)
                return i;
        return -1;
    }
    // Sends a command of desktop-sites.h to a tab that shows a page.
    bool command(int id, const char (&name)[5], const QString &text = {}) {
        auto &tab = tabs[id];
        return tab.state == Ready && onStart(tab) && post(id, Header(name), text.toUtf8());
    }
    // Return in the address field.
    void go(const QString &text) {
        auto &tab = tabs[slot()];
        const QString typed = text.trimmed();
        if (typed.isEmpty() || typed.toUtf8().size() > AddressMax || !onStart(tab))
            return;
        tab.result.clear();
        if (tab.live() && tab.state == Ready) {
            command(slot(), "OPEN", typed);
            page->setFocus();
        } else if (!tab.live()) {
            tab.web.address = typed;
            showCurrent(true);
        } else
            tab.web.wanted = typed;
    }
    bool focused(int id) const {
        return isActiveWindow() && page->hasFocus() && strip->count() && id == slot() &&
               tabs[id].state == Ready && tabs[id].host >= 0 && tabs[id].socket.fd >= 0;
    }

    QSocketNotifier *reader = nullptr;
    bool disconnected = false;
    void lostBroker(const char *reason) {
        if (disconnected)
            return;
        disconnected = true;
        reader->setEnabled(false);
        writer->setEnabled(false);
        std::fprintf(stderr, "broker-lost reason=%s\n", reason);
        pending.drop(reason);
        for (auto &tab : tabs)
            tab.disconnect(reason);
        auto *message = new QLabel("The browser stopped. Closing this window.", this);
        message->setAlignment(Qt::AlignCenter);
        message->setStyleSheet("background:#132537; color:#ebf5ff; font-size:24px");
        message->setGeometry(rect());
        message->show();
        message->raise();
        QTimer::singleShot(1200, qApp, [] { QCoreApplication::exit(2); });
    }

    void flush() {
        if (disconnected)
            return;
        if (!requests.isEmpty()) {
            ssize_t n = write(output, requests.constData(), size_t(requests.size()));
            if (n > 0)
                requests.remove(0, n);
            else if (!n || (errno != EINTR && errno != EAGAIN))
                return lostBroker("broker-write");
        }
        writer->setEnabled(!requests.isEmpty());
    }

    void request(quint8 op, int id, quint8 arg = 0) {
        queue(op, quint8(id), tabs[id].generation, arg);
    }

    void queue(quint8 op, quint8 id, quint8 generation, quint8 arg) {
        if (disconnected)
            return;
        if (testing)
            std::fprintf(stderr, "request=%c slot=%d generation=%u\n", op, id, generation);
        if (requests.size() >= 128)
            return lostBroker("broker-queue");
        const quint8 message[] = {op, id, generation, arg};
        requests.append(reinterpret_cast<const char *>(message), 4);
        flush();
    }

    void toolbar() {
        auto &tab = tabs[slot()];
        const bool web = onStart(tab);
        const bool loading = tab.state == Loading || (web && (tab.web.flags & PageLoading));
        if (!web)
            origin->setText(tab.host < 0 ? "Offline" : url(tab.host));
        else
            origin->setText(tab.web.address.isEmpty() ? "" : tab.web.secure ? "Secure" : "Not secure");
        status->setText(!tab.result.isEmpty() ? tab.result
                        : web && loading     ? QString("Loading…")
                                             : QString::number(tab.zoom) + "%");
        save->setEnabled(tab.state == Ready && tab.host >= 0 && !tab.saving);
        back->setEnabled(web ? bool(tab.web.flags & HasBack) : tab.pos > 0);
        forward->setEnabled(web ? bool(tab.web.flags & HasForward)
                                : tab.pos + 1 < tab.history.size());
        stop->setEnabled(loading);
        cancelLoad->setEnabled(loading);
        // Never under somebody's fingers.
        if (web && !address->lineEdit()->hasFocus())
            address->setEditText(tab.web.address);
        add->setEnabled(strip->count() < 3);
    }

    void end(int id, State state, const char *reason) {
        auto &tab = tabs[id];
        std::fprintf(stderr, "end slot=%d generation=%u reason=%s\n", id, tab.generation, reason);
        tab.disconnect(reason);
        tab.state = state;
        if (copy.tab == id)
            copy.tab = -1;
        if (inputTab == id) {
            inputTab = -1;
            dragging = false;
            pressed.clear();
        }
        if (strip->count() && id == slot()) {
            if (state == Sleeping)
                return showCurrent(true);
            toolbar();
            page->update();
        }
    }

    void peerClosed(int id, const char *reason) {
        // Worker EOF can beat the monitor's FULL or SLEP notice by a poll
        // interval. Retire transport now and keep the last paint until that
        // authoritative result. A slow monitor cannot turn a memory stop
        // into a generic failure. A lost broker has its own close path.
        auto &tab = tabs[id];
        std::fprintf(stderr, "peer-closed slot=%d generation=%u reason=%s\n", id, tab.generation,
                     reason);
        if (tab.reader) {
            tab.reader->setEnabled(false);
            tab.reader->deleteLater();
            tab.reader = nullptr;
        }
        tab.socket.drop(reason);
        tab.pixels.drop(reason);
        if (copy.tab == id)
            copy.tab = -1;
        ++tab.document;
        if (id == slot())
            save->setEnabled(false);
    }

    void showCurrent(bool opened) {
        releaseInput();
        int id = slot();
        auto &tab = tabs[id];
        int index = tab.history[tab.pos];
        if (opened || tab.state == Sleeping) {
            tab.disconnect(opened ? "navigate" : "reopen");
            tab.web.wanted = tab.web.address;
            ++tab.generation;
            tab.frameReceived = false;
            tab.state = Loading;
            request('O', id, index);
        } else {
            request('A', id);
            if (tab.live())
                requestSize(id);
        }
        if (!onStart(tab)) {
            strip->setTabText(strip->currentIndex(), title(index));
            address->setCurrentIndex(index);
            address->setEditText(url(index));
        } else {
            if (opened)
                strip->setTabText(strip->currentIndex(), title(index));
            address->lineEdit()->clearFocus(); // so that toolbar() fills it
        }
        toolbar();
        page->setFocus();
        page->update();
    }

    void openTab() {
        for (int id = 0; id < 3; ++id) {
            auto &tab = tabs[id];
            if (tab.pos >= 0)
                continue;
            // A new tab shows the start page; the guest's tests start on a long one.
            const int home = testing ? 1 : 5;
            tab.history = {home};
            tab.web = {};
            tab.pos = 0;
            tab.zoom = 100;
            QSignalBlocker block(strip);
            int i = strip->addTab(title(home));
            strip->setTabData(i, id);
            strip->setCurrentIndex(i);
            showCurrent(true);
            return;
        }
    }

    void closeTab(int i) {
        int id = strip->tabData(i).toInt();
        if (id == inputTab)
            releaseInput();
        request('C', id);
        tabs[id].disconnect("close-tab");
        tabs[id].pos = -1;
        QSignalBlocker block(strip);
        strip->removeTab(i);
        if (strip->count())
            showCurrent(false);
        else
            close();
    }

    void navigate(int index) {
        if (index < 0 || index >= names.size()) {
            address->lineEdit()->selectAll();
            status->setText("Choose an offline page");
            return;
        }
        auto &tab = tabs[slot()];
        if (tab.history[tab.pos] == index) {
            toolbar();
            page->setFocus();
            return;
        }
        tab.history.resize(++tab.pos);
        if (tab.pos >= 64) {
            tab.history.removeFirst();
            --tab.pos;
        }
        tab.history.append(index);
        showCurrent(true);
    }

    void networkLost(int id) {
        auto &tab = tabs[id];
        // NLOS follows complete teardown, but can beat a packet on the
        // independent view socket. Allow for a few resizes producing
        // additional FILE notices. Require EOF and never replay after a RECT,
        // including one whose SEEN acknowledgement failed.
        for (int i = 0; i < 8 && tab.socket.fd >= 0 && tab.state == Loading && !tab.frameReceived;
             ++i)
            receivePage(id);
        if (tab.state != Loading || tab.frameReceived || tab.socket.fd >= 0) {
            if (tab.socket.fd >= 0)
                peerClosed(id, "net-retry-declined");
            request('D', id);
            return;
        }
        tab.disconnect("net-retry");
        if (id == slot())
            toolbar();
        request('R', id);
    }

    void receive() {
        ssize_t n = receiveFd(input, notice + used, sizeof notice - used, pending);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            return;
        if (n <= 0)
            return lostBroker(n < 0 ? "broker-read" : used ? "broker-partial" : "broker-eof");
        used += int(n);
        if (used < 6)
            return;
        used = 0;
        Descriptor socket;
        socket.reset(pending.take());
        int id = notice[0];
        if (id == 255 && socket.fd < 0 && !std::memcmp(notice + 2, "FRAM", 4)) {
            if (firstFrame.waiting(notice[1]))
                bufferFailed("timeout");
            return;
        }
        if (id >= 3) {
            socket.drop("bad-slot");
            return lostBroker("bad-slot");
        }
        auto &tab = tabs[id];
        if (tab.pos < 0 || tab.generation != notice[1] || tab.state == Stopped)
            return socket.drop(tab.pos < 0            ? "closed-slot"
                               : tab.state == Stopped ? "stopped"
                                                      : "stale-generation");
        auto is = [this](const char *tag) { return !std::memcmp(notice + 2, tag, 4); };
        if (is("LIVE")) {
            if (tab.socket.fd >= 0 || tab.state != Loading || !tabSocket(socket.fd)) {
                const char *why = tab.socket.fd >= 0     ? "duplicate-live"
                                  : tab.state != Loading ? "unexpected-live"
                                                         : "invalid-socket";
                socket.drop(why);
                return lostBroker(why);
            }
            if (testing)
                std::fprintf(stderr, "live slot=%d generation=%u\n", id, tab.generation);
            tab.socket.reset(socket.take());
            if (!requestSize(id))
                return;
            auto *r = new QSocketNotifier(tab.socket.fd, QSocketNotifier::Read, this);
            tab.reader = r;
            connect(r, &QSocketNotifier::activated, this, [this, id, r] {
                if (tabs[id].reader == r)
                    receivePage(id);
            });
        } else if (socket.fd >= 0) {
            socket.drop("unexpected-rights");
            lostBroker("unexpected-rights");
        } else if (is("NLOS"))
            networkLost(id);
        else if (is("DEAD"))
            end(id, Failed, "supervisor-exit");
        else if (is("TIME"))
            end(id, Clock, "clock");
        else if (is("CERT"))
            end(id, Certificate, "certificate");
        else if (is("FULL"))
            end(id, Full, "memory");
        else if (is("SLEP"))
            end(id, Sleeping, "sleep");
        else if (is("TRIM")) {
            if (tab.live() && !post(id, Header("TRIM")) && tab.live()) {
                QTimer::singleShot(50, this, [this, id, generation = tab.generation] {
                    const auto &target = tabs[id];
                    if (target.generation == generation && target.live() && !post(id, Header("TRIM")))
                        std::fprintf(stderr, "memory relief deferred slot=%d\n", id);
                });
            }
        } else
            lostBroker("bad-notice");
    }

    // SOCK_SEQPACKET writes are atomic. Drop redundant motion on congestion,
    // fail a stalled tab instead of queuing keystrokes or clipboard contents.
    bool post(int id, Header h, const QByteArray &text = {}) {
        auto &tab = tabs[id];
        if (tab.socket.fd < 0 || text.size() > Limit)
            return false;
        h.len = quint32(text.size());
        iovec parts[]{{&h, sizeof h}, {const_cast<char *>(text.constData()), h.len}};
        msghdr msg{};
        msg.msg_iov = parts;
        msg.msg_iovlen = h.len ? 2 : 1;
        ssize_t n;
        do
            n = sendmsg(tab.socket.fd, &msg, MSG_DONTWAIT | MSG_NOSIGNAL);
        while (n < 0 && errno == EINTR);
        if (n == ssize_t(sizeof h + h.len))
            return true;
        if (n < 0 && errno == EAGAIN && (h.is("MOVE") || h.is("TRIM")))
            return false;
        if (n < 0 && (errno == EPIPE || errno == ECONNRESET))
            peerClosed(id, "post-closed");
        else
            end(id, Failed, n >= 0 ? "short-post" : errno == EAGAIN ? "post-busy" : "post-error");
        return false;
    }

    // Negotiate one surface at a time. During a drag keep drawing the old
    // pixels at their true coordinates. A late FILE cannot resize another tab.
    bool requestSize(int id) {
        auto &tab = tabs[id];
        QSize wanted = page->size().boundedTo(QSize(MaxWidth, MaxHeight)).expandedTo(QSize(1, 1));
        if (tab.socket.fd < 0 || tab.sizing || tab.requested == wanted)
            return true;
        Header size("SIZE");
        size.w = wanted.width();
        size.h = wanted.height();
        tab.requested = wanted;
        tab.sizing = true;
        return post(id, size);
    }

    void receivePage(int id) {
        auto &tab = tabs[id];
        Packet &packet = *incoming;
        Descriptor fd;
        ssize_t n = receiveFd(tab.socket.fd, &packet, sizeof packet, fd);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            return;
        if (!n || (n < 0 && errno == ECONNRESET))
            return peerClosed(id, !n ? "view-eof" : "view-reset");
        if (n < 0)
            return end(id, Failed, errno == EPROTO ? "view-rights" : "view-read");
        if (!validPacket(packet, n, fd.fd >= 0)) {
            fd.drop("bad-packet");
            return end(id, Failed, "bad-packet");
        }
        const Header h = packet.header;
        if (h.is("FILE")) {
            if (!tab.sizing || QSize(h.w, h.h) != tab.requested || !pixelFile(fd.fd, h.w, h.h)) {
                const char *why = !tab.sizing ? "unexpected-file" : "invalid-file";
                fd.drop(why);
                return end(id, Failed, why);
            }
            if (testing)
                std::fprintf(stderr, "file slot=%d width=%u height=%u\n", id, h.w, h.h);
            bool first = tab.pixels.fd < 0;
            tab.pixels.reset(fd.take());
            tab.surface = tab.requested;
            tab.sizing = false;
            if (first && tab.history[tab.pos] == 5 && !post(id, Header("LOAD")))
                return;
            if (id == slot() && !settled.isActive())
                requestSize(id);
        } else if (h.is("RECT")) {
            tab.frameReceived = true;
            if (tab.host < 0)
                return end(id, Failed, "missing-host");
            if (tab.image.size() != tab.surface) {
                if (h.x || h.y || QSize(h.w, h.h) != tab.surface)
                    return end(id, Failed, "incomplete-resize");
                tab.image = QImage(tab.surface, QImage::Format_ARGB32_Premultiplied);
                if (tab.image.isNull())
                    return end(id, Failed, "image-allocation");
            }
            if (!copyRows(tab.pixels.fd, tab.image, h))
                return end(id, Failed, "pixel-read");
            Header ack("SEEN");
            ack.seq = h.seq;
            if (!post(id, ack))
                return;
            if (testing) {
                unsigned bytes = 4u * h.w * h.h;
                tab.total += bytes;
                std::fprintf(stderr, "rect slot=%d seq=%u bytes=%u total=%llu\n", id, h.seq, bytes,
                             static_cast<unsigned long long>(tab.total));
            }
            bool first = tab.state != Ready;
            tab.state = Ready;
            if (first && onStart(tab)) {
                const QString wanted = std::exchange(tab.web.wanted, {});
                if (!command(id, wanted.isEmpty() ? "STOP" : "OPEN", wanted))
                    return;
            }
            if (id == slot()) {
                if (first) {
                    if (tab.zoom != 100)
                        zoomTo(id, tab.zoom);
                    toolbar();
                    page->update();
                } else
                    page->update(h.x, h.y, h.w, h.h);
            }
        } else if (h.is("ADDR") && onStart(tab)) {
            const QString value = QString::fromUtf8(packet.data, h.len);
            const bool start = value == url(tab.history[tab.pos]);
            if (!start && !value.startsWith("https://", Qt::CaseInsensitive) &&
                !value.startsWith("http://", Qt::CaseInsensitive))
                return end(id, Failed, "wrong-origin");
            tab.web.address = start ? QString() : value;
            tab.web.secure = h.arg & Secure;
            if (!(h.arg & SamePage)) {
                ++tab.document;
                if (copy.tab == id)
                    copy.tab = -1;
                tab.result.clear();
                tab.saving = false;
            }
            // The view sends only what changed, so the old picture stays.
            if (tab.host < 0) {
                tab.host = tab.history[tab.pos];
                tab.state = Loading;
            }
            if (id == slot())
                toolbar();
        } else if (h.is("STAT") && onStart(tab)) {
            tab.web.flags = h.arg;
            if (id == slot())
                toolbar();
        } else if (h.is("TITL") && onStart(tab)) {
            const QString text = QString::fromUtf8(packet.data, h.len).simplified();
            const int index = tabAt(id);
            if (index >= 0)
                strip->setTabText(index, text.isEmpty() || tab.web.address.isEmpty()
                                             ? title(tab.history[tab.pos])
                                         : text.size() > 24 ? text.left(23) + QChar(0x2026)
                                                            : text);
        } else if (h.is("DNLD") && onStart(tab)) {
            // A website's download: arg 1 finished, 2 failed; the text is the file's name.
            QString name = QString::fromUtf8(packet.data, h.len).simplified();
            if (name.size() > 32)
                name = name.left(31) + QChar(0x2026);
            tab.result = h.arg == 1 ? "Saved " + name + " to Downloads"
                                    : "Couldn't download " + name;
            if (id == slot())
                toolbar();
        } else if (h.is("ERRO") && onStart(tab)) {
            tab.result = siteError(h.arg, QString::fromUtf8(packet.data, h.len));
            if (id == slot())
                toolbar();
        } else if (h.is("ADDR")) {
            QString value = QString::fromLatin1(packet.data, h.len);
            int host = site(value);
            if (host < 0 || value != url(host) || host != tab.history[tab.pos])
                return end(id, Failed, "wrong-origin");
            if (testing)
                std::fprintf(stderr, "origin-verified slot=%d\n", id);
            ++tab.document;
            if (copy.tab == id)
                copy.tab = -1;
            if (tab.host >= 0 && !tab.image.isNull())
                tab.image.fill(QColor("#0e1d2d"));
            tab.host = host;
            tab.state = Loading;
            tab.result.clear();
            tab.saving = false;
            if (id == slot()) {
                toolbar();
                page->update();
            }
        } else if (h.is("COPY") || h.is("LONG")) {
            if (copy.tab != id || h.seq != copy.seq)
                return;
            copy.tab = -1;
            if (copy.document != tab.document || copy.deadline.hasExpired() || !focused(id))
                return;
            if (h.is("LONG"))
                return tooLong(id, "Selection too long to copy");
            QByteArray text(packet.data, h.len);
            if (testing)
                std::fprintf(stderr, "selection=%s\n", text.isEmpty() ? "empty" : "text");
            if (!text.isEmpty() && !text.contains('\0') && text.isValidUtf8()) {
                auto *board = QApplication::clipboard();
                const auto value = QString::fromUtf8(text);
                board->setText(value);
                bool taken = board->ownsClipboard() && board->text() == value;
                if (testing)
                    std::fprintf(stderr, "clipboard=%s\n", taken ? "taken" : "unconfirmed");
                if (copy.cut && taken && sequence == h.seq && copy.document == tab.document &&
                    focused(id) && !copy.deadline.hasExpired()) {
                    Header remove("DELE");
                    remove.seq = h.seq;
                    if (testing)
                        std::fprintf(stderr, "cut=acknowledged\n");
                    post(id, remove);
                }
            }
        } else if (h.is("DONE") || h.is("FAIL")) {
            if (!tab.saving)
                return;
            tab.saving = false;
            tab.result = h.is("DONE") ? "Saved to Downloads" : "Download failed";
            if (id == slot())
                toolbar();
        } else
            end(id, Failed, "unknown-packet");
    }

    void zoomTo(int id, int percent) {
        Header h("ZOOM");
        h.arg = qBound(50, percent, 200);
        if (!post(id, h))
            return;
        tabs[id].zoom = int(h.arg);
        tabs[id].result.clear();
        if (id == slot())
            toolbar();
    }

    void tooLong(int id, const char *message) {
        tabs[id].result = QString::fromLatin1(message);
        toolbar();
        if (testing)
            std::fprintf(stderr, "%s\n", message);
    }

    void clipboard(bool paste, bool cut = false) {
        int id = slot();
        if (!focused(id))
            return;
        auto document = tabs[id].document;
        copy.tab = -1;
        tabs[id].result.clear();
        toolbar();
        if (!++sequence)
            ++sequence;
        if (!paste) {
            Header h("COPY");
            h.arg = cut;
            h.seq = sequence;
            if (post(id, h))
                copy = {id, document, h.seq, QDeadlineTimer(2000, Qt::PreciseTimer), cut};
        } else {
            // Reading another client's clipboard can spin a nested event loop.
            auto seq = sequence;
            const auto source = QApplication::clipboard()->text();
            if (sequence != seq || !focused(id) || tabs[id].document != document)
                return;
            QByteArray text;
            if (!pasteBytes(source, text))
                return tooLong(id, "Text too long to paste");
            if (!text.isEmpty() && !text.contains('\0') && text.isValidUtf8())
                post(id, Header("PSTE"), text);
        }
    }

    // A shortcut can change focus before its modifier is released. Release
    // only keys and buttons that this page saw, without any editor text.
    void releaseInput() {
        copy.tab = -1;
        int id = std::exchange(inputTab, -1);
        QSet<quint32> held;
        held.swap(pressed);
        bool button = std::exchange(dragging, false);
        if (id < 0 || tabs[id].state != Ready)
            return;
        for (quint32 key : held) {
            Header h("KEYU");
            h.seq = key;
            if (!post(id, h))
                return;
        }
        if (button) {
            Header h("UP  ");
            h.x = last.x();
            h.y = last.y();
            h.arg = 1;
            post(id, h);
        }
    }

    void key(QKeyEvent *e, bool down) {
        int id = slot();
        if (!focused(id))
            return;
        int k = e->key();
        auto mods = e->modifiers();
        // Wayland keeps the scan code stable even when Shift or Ctrl goes up
        // first. WPE keeps the symbol, so key-up carries no fresh text.
        quint32 scan = e->nativeScanCode();
        if (!scan)
            scan = 0x80000000u | quint32(k == Qt::Key_Backtab ? Qt::Key_Tab : k);
        if (down && (mods & Qt::ControlModifier) &&
            (k == Qt::Key_C || k == Qt::Key_V || k == Qt::Key_X)) {
            if (!e->isAutoRepeat() && mods == Qt::ControlModifier)
                clipboard(k == Qt::Key_V, k == Qt::Key_X);
            return;
        }
        // A Return that opened a page, or a shortcut handled by the toolbar,
        // must not leak a stray release or its text into that page.
        if (!down && (e->isAutoRepeat() || !pressed.remove(scan)))
            return;
        Header h = down ? Header("KEYD") : Header("KEYU");
        h.seq = scan;
        h.arg = down ? quint32(k) : 0;
        if (k == Qt::Key_Backtab)
            mods |= Qt::ShiftModifier;
        h.x = ((mods & Qt::ShiftModifier) ? 1 : 0) | ((mods & Qt::ControlModifier) ? 2 : 0) |
              ((mods & Qt::AltModifier) ? 4 : 0);
        if (post(id, h, down ? e->text().toUtf8() : QByteArray{}) && down) {
            inputTab = id;
            pressed.insert(scan);
        }
    }

    void pointer(Header h, QPoint point, int arg) {
        auto r = tabs[slot()].image.rect().intersected(page->rect());
        if (!focused(slot()) || r.isEmpty() || (!dragging && !r.contains(point)))
            return;
        h.x = qBound(0, point.x(), r.width() - 1);
        h.y = qBound(0, point.y(), r.height() - 1);
        h.arg = quint32(arg);
        last = QPoint(h.x, h.y);
        if (post(slot(), h)) {
            if (h.is("DOWN")) {
                inputTab = slot();
                dragging = true;
            }
            if (h.is("UP  "))
                dragging = false;
        }
    }

    void paint() {
        auto &tab = tabs[slot()];
        QPainter p(page);
        if (!p.isActive()) {
            bufferFailed("painter");
            return;
        }
        if (retryPending)
            return;
        p.fillRect(page->rect(), QColor("#0e1d2d"));
        if (tab.state == Ready)
            p.drawImage(QPoint(), tab.image);
        else {
            p.setPen(QColor("#ebf5ff"));
            QString text = "Loading…";
            if (tab.state == Failed)
                text = "This tab stopped.";
            if (tab.state == Clock)
                text = "Set the TV clock before browsing.";
            if (tab.state == Certificate)
                text = "The TV could not verify this site's certificate.";
            if (tab.state == Stopped)
                text = "Page stopped.";
            if (tab.state == Full)
                text = "This page needs more memory than the TV has.";
            if (tab.state != Loading)
                text +=
                    tab.pos > 0 ? "\nSelect Reload or go Back." : "\nSelect Reload to try again.";
            p.drawText(page->rect(), Qt::AlignCenter, text);
        }
        if (!testing)
            return;
        const char *states[] = {"loading", "ready", "failed", "full", "sleep", "stopped",
                                "clock", "certificate"};
        const char *s = states[tab.state];
        if (tab.state == Ready) {
            auto pixel = [&](int x, int y) { return tab.image.pixel(x, y) & 0xffffff; };
            auto ruler = pixel(8, 132);
            if (tab.host == 5) {
                if (pixel(40, 40) != 0x43d584)
                    s = "painting";
                else if (pixel(120, 40) == 0x7544ac)
                    s = "return";
            }
            if (tab.host == 3) {
                if (pixel(8, 32) != 0x653580)
                    s = "painting";
                else if (pixel(40, 40) == 0x439d76)
                    s = ruler > 0x315000 && ruler <= 0x3150f0 ? "scrolled" : "held";
            }
            if (tab.host < 3) {
                if (pixel(40, 40) != 0x43d584)
                    s = "painting";
                else if (ruler > 0x315000 && ruler <= 0x3150f0)
                    s = "scrolled";
            }
        }
        QFile f("/run/user/browser.phase");
        static QByteArray previous;
        auto phase =
            QByteArray::number(slot()) + ' ' + QByteArray::number(tab.generation) + ' ' + s;
        if (previous == phase)
            return;
        previous = phase;
        std::fprintf(stderr, "paint=%s active=%d focus=%d\n", phase.constData(), isActiveWindow(),
                     page->hasFocus());
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
            f.write(phase);
    }

    bool eventFilter(QObject *object, QEvent *event) override {
        if (object != page || !strip->count())
            return QWidget::eventFilter(object, event);
        switch (event->type()) {
        case QEvent::Resize:
            settled.start(150);
            break;
        case QEvent::Paint:
            paint();
            return true;
        case QEvent::FocusOut:
            releaseInput();
            break;
        case QEvent::KeyPress:
        case QEvent::KeyRelease:
            key(static_cast<QKeyEvent *>(event), event->type() == QEvent::KeyPress);
            return true;
        case QEvent::MouseMove:
        case QEvent::MouseButtonPress:
        case QEvent::MouseButtonDblClick:
        case QEvent::MouseButtonRelease: {
            auto *e = static_cast<QMouseEvent *>(event);
            if (event->type() == QEvent::MouseMove)
                pointer(Header("MOVE"), e->pos(), 0);
            else if (e->button() == Qt::LeftButton) {
                if (event->type() == QEvent::MouseButtonRelease) {
                    if (dragging)
                        pointer(Header("UP  "), e->pos(), 1);
                } else {
                    page->setFocus();
                    pointer(Header("DOWN"), e->pos(), 1);
                }
            }
            return true;
        }
        case QEvent::Wheel: {
            auto *e = static_cast<QWheelEvent *>(event);
            if (e->angleDelta().y())
                pointer(Header("WHEL"), e->position().toPoint(), e->angleDelta().y());
            return true;
        }
        default:
            break;
        }
        return QWidget::eventFilter(object, event);
    }

    void closeEvent(QCloseEvent *e) override {
        for (int i = 0; i < 3; ++i)
            if (tabs[i].pos >= 0) {
                request('C', i);
                tabs[i].disconnect("close-window");
                tabs[i].state = Stopped;
            }
        QWidget::closeEvent(e);
    }

    // Qt 6.12 can commit an empty Wayland surface after a failed allocation.
    // Wait for the current flush to unwind, then remap and request a full
    // repaint. The page processes and the contents of every tab stay alive.
    void bufferFailed(const char *reason) {
        if (retryPending || disconnected)
            return;
        std::fprintf(stderr, "window-buffer=%s\n", reason);
        firstFrame.cancel();
        retryPending = true;
        QTimer::singleShot(0, this, [this] {
            if (disconnected || !strip->count() || !isVisible() || isMinimized()) {
                retryPending = false;
                return;
            }
            releaseInput();
            hide();
            if (retried) {
                std::fprintf(stderr, "window-buffer=failed\n");
                QMessageBox message(QMessageBox::Warning, "Browser",
                                    "The browser could not draw its window.",
                                    QMessageBox::Retry | QMessageBox::Close);
                message.setAttribute(Qt::WA_QuitOnClose, false);
                message.setDefaultButton(QMessageBox::Retry);
                if (message.exec() != QMessageBox::Retry || disconnected) {
                    close();
                    QCoreApplication::exit(2);
                    return;
                }
            }
            std::fprintf(stderr, "window-buffer=retry\n");
            retried = true;
            retryPending = false;
            show();
            update();
        });
    }

  public:
    Browser(int in, int out) : input(in), output(out) {
        setWindowTitle("Browser");
        resize(1280, 720);
        setStyleSheet(
            "QWidget { background:#20364a; color:#ebf5ff; font:16px 'DejaVu Sans' }"
            "QPushButton,QComboBox,QTabBar::tab {background:#132537; padding:7px 13px;"
            " border:1px solid #38526b; border-radius:6px }"
            "QPushButton:hover,QTabBar::tab:selected,QMenu::item:selected {background:#38526b}"
            "QPushButton:disabled {color:#70869a} QLineEdit {background:#132537}"
            "QComboBox:focus {border-color:#7be6c3} QLabel {color:#7be6c3}"
            "QMenu::item {padding:8px 22px}");
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(10, 8, 10, 8);
        auto *top = new QHBoxLayout;
        auto *nav = new QHBoxLayout;
        layout->addLayout(top);
        layout->addLayout(nav);
        layout->addWidget(page, 1);
        strip->setTabsClosable(true);
        top->addWidget(strip);
        top->addWidget(add = new QPushButton("+"));
        top->addStretch();
        origin->setTextFormat(Qt::PlainText);
        top->addWidget(origin);
        nav->addWidget(back = new QPushButton("Back"));
        nav->addWidget(forward = new QPushButton("Forward"));
        auto *reload = new QPushButton("Reload");
        nav->addWidget(reload);
        nav->addWidget(stop = new QPushButton("Stop"));
        nav->addWidget(address, 1);
        nav->addWidget(status);
        auto *more = new QPushButton("Page");
        auto *menu = new QMenu(more);
        more->setMenu(menu);
        nav->addWidget(more);
        auto zoom = [this](int step) {
            auto &tab = tabs[slot()];
            if (tab.state == Ready)
                zoomTo(slot(), step ? tab.zoom + step : 100);
            page->setFocus();
        };
        menu->addAction("Zoom in", [zoom] { zoom(10); });
        menu->addAction("Zoom out", [zoom] { zoom(-10); });
        menu->addAction("Actual size", [zoom] { zoom(0); });
        menu->addSeparator();
        save = menu->addAction("Download Page", [this] {
            auto &tab = tabs[slot()];
            if (tab.state == Ready && !tab.saving && post(slot(), Header("SAVE"))) {
                tab.saving = true;
                tab.result = "Saving…";
                toolbar();
            }
            page->setFocus();
        });
        if (testing && qEnvironmentVariableIsSet("LUMO_BROWSER_TLS"))
            names << "secure";
        else
            names << "start"; // lumo-tv numbers it 5 (desktop/src/browser.rs)
        // The names are pages of the guest's tests. A TV image has none of them:
        // there the field takes a web address.
        if (testing)
            address->addItems(names);
        address->setEditable(true);
        address->setInsertPolicy(QComboBox::NoInsert);
        address->setCompleter(nullptr);
        address->lineEdit()->setMaxLength(testing ? 100 : AddressMax);
        address->lineEdit()->setPlaceholderText("Address");
        page->setMouseTracking(true);
        page->setFocusPolicy(Qt::StrongFocus);
        settled.setSingleShot(true);
        connect(&settled, &QTimer::timeout, this, [this] {
            if (strip->count())
                requestSize(slot());
        });
        page->installEventFilter(this);
        page->setContextMenuPolicy(Qt::CustomContextMenu);
        connect(page, &QWidget::customContextMenuRequested, this, [this](QPoint point) {
            int id = slot();
            if (!focused(id))
                return;
            auto document = tabs[id].document;
            QMenu popup(this);
            QAction *cutText = popup.addAction("Cut");
            QAction *copyText = popup.addAction("Copy");
            QAction *pasteText = popup.addAction("Paste");
            auto *action = popup.exec(page->mapToGlobal(point));
            if (focused(id) && document == tabs[id].document &&
                (action == copyText || action == pasteText || action == cutText))
                clipboard(action == pasteText, action == cutText);
        });
        connect(strip, &QTabBar::currentChanged, this, [this] { showCurrent(false); });
        connect(strip, &QTabBar::tabCloseRequested, this, &Browser::closeTab);
        connect(add, &QPushButton::clicked, this, &Browser::openTab);
        connect(address, &QComboBox::activated, this, &Browser::navigate);
        connect(address->lineEdit(), &QLineEdit::returnPressed, this, [this] {
            if (testing)
                navigate(site(address->currentText()));
            else
                go(address->currentText());
        });
        // On websites the view has the history, and it reloads and stops.
        connect(back, &QPushButton::clicked, this, [this] {
            if (onStart(tabs[slot()])) {
                command(slot(), "BACK");
                return;
            }
            --tabs[slot()].pos;
            showCurrent(true);
        });
        connect(forward, &QPushButton::clicked, this, [this] {
            if (onStart(tabs[slot()])) {
                command(slot(), "FWRD");
                return;
            }
            ++tabs[slot()].pos;
            showCurrent(true);
        });
        connect(reload, &QPushButton::clicked, this, [this] {
            if (!command(slot(), "RELD"))
                showCurrent(true);
        });
        connect(stop, &QPushButton::clicked, this, [this] {
            if (command(slot(), "STOP") || tabs[slot()].state != Loading)
                return;
            request('S', slot());
            end(slot(), Stopped, "stop");
            page->setFocus();
        });
        writer = new QSocketNotifier(output, QSocketNotifier::Write, this);
        writer->setEnabled(false);
        connect(writer, &QSocketNotifier::activated, this, [this] { flush(); });
        reader = new QSocketNotifier(input, QSocketNotifier::Read, this);
        connect(reader, &QSocketNotifier::activated, this, [this] { receive(); });
        auto bind = [this](const char *key, auto action) {
            new QShortcut(QKeySequence(key), this, action);
        };
        bind("Ctrl+L", [this] {
            if (testing)
                std::fprintf(stderr, "shortcut=address\n");
            address->setFocus();
            address->lineEdit()->selectAll();
        });
        bind("Ctrl+T", [this] {
            if (testing)
                std::fprintf(stderr, "shortcut=new-tab\n");
            openTab();
        });
        bind("Ctrl+W", [this] { closeTab(strip->currentIndex()); });
        bind("Ctrl+Tab",
             [this] { strip->setCurrentIndex((strip->currentIndex() + 1) % strip->count()); });
        for (int i = 0; i < 3; ++i)
            bind(i == 0   ? "Ctrl+1"
                 : i == 1 ? "Ctrl+2"
                          : "Ctrl+3",
                 [this, i] {
                     if (i < strip->count())
                         strip->setCurrentIndex(i);
                 });
        bind("Ctrl+R", [reload] { reload->click(); });
        cancelLoad = new QShortcut(QKeySequence(Qt::Key_Escape), this, [this] { stop->click(); });
        cancelLoad->setAutoRepeat(false);
        bind("Alt+Left", [this] { back->click(); });
        bind("Alt+Right", [this] { forward->click(); });
        bind("Ctrl+S", [this] {
            if (save->isEnabled())
                save->trigger();
        });
        bind("Ctrl+=", [zoom] { zoom(10); });
        bind("Ctrl++", [zoom] { zoom(10); });
        bind("Ctrl+-", [zoom] { zoom(-10); });
        bind("Ctrl+0", [zoom] { zoom(0); });
        winId();
        firstFrame.watch(windowHandle(), [this](quint8 serial, bool armed) {
            queue('W', 255, serial, armed);
        });
        openTab();
    }
};

int main(int argc, char **argv) {
    bool ok = true;
    int fd = argc == 2 ? QByteArray(argv[1]).toInt(&ok) : -1;
    if (argc > 2 || !ok || (argc == 2 && fd < 3) || !getuid())
        return 1;
    int in = fd < 0 ? 0 : fd;
    int out = fd < 0 ? 1 : fd;
    std::signal(SIGPIPE, SIG_IGN);
    for (int stream : {in, out}) {
        if (fcntl(stream, F_SETFL, fcntl(stream, F_GETFL) | O_NONBLOCK) < 0 ||
            fcntl(stream, F_SETFD, FD_CLOEXEC) < 0)
            return 1;
    }
    QApplication app(argc, argv);
    Browser browser(in, out);
    if (qEnvironmentVariableIsSet("LUMO_BROWSER_TEST"))
        browser.showMaximized();
    else
        browser.show();
    return app.exec();
}
