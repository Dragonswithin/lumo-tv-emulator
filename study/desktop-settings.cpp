// SPDX-License-Identifier: GPL-2.0-or-later
// Study only, inside the unprivileged desktop. Qt6Widgets, no moc.
// The settings window and its file, the Internet question, the Start menu and
// the warning that Home is almost full.
#include <QApplication>
#include <QCheckBox>
#include <QDeadlineTimer>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QGroupBox>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QSocketNotifier>
#include <QSpinBox>
#include <QStorageInfo>
#include <QVBoxLayout>
#include <QTimer>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

struct Preferences {
    int width = 1280;
    int click = 400;
    int lines = 3;

    QByteArray line() const {
        return QByteArray::number(width) + ' ' + QByteArray::number(click) + ' '
             + QByteArray::number(lines) + '\n';
    }
};

static Preferences load(const QString &path) {
    QFileInfo info(path);
    if (!info.isFile() || info.isSymLink() || info.size() > 32)
        return {};
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const auto data = file.read(33);
    const auto fields = data.split(' ');
    if (fields.size() != 3)
        return {};
    Preferences p{fields[0].toInt(), fields[1].toInt(), fields[2].toInt()};
    if ((p.width != 1280 && p.width != 1920) || p.click < 200 || p.click > 800 ||
        p.lines < 1 || p.lines > 12 || p.line() != data)
        return {};
    return p;
}

static bool save(const QString &path, Preferences p) {
    if (!QDir::home().mkpath(".config") || QFileInfo(path).isSymLink())
        return false;
    QSaveFile file(path);
    file.setDirectWriteFallback(false);
    const auto data = p.line();
    return file.open(QIODevice::WriteOnly)
        && file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
        && file.write(data) == data.size() && file.commit();
}

// The parent passes one end of a dedicated, unnamed AF_UNIX SOCK_SEQPACKET
// pair before exec. Two bytes per packet, no rights or strings. The parent
// chooses the permitted operations per endpoint and owns all state.
//   --internet browser FD / --internet ssh FD    Q 0, then A 0 or N 0
//   --settings FD                                Q 0, then S mask on change
// Q reads, A allows Internet only, N declines. The only valid reply is
// S mask with bit 0 Internet, bit 1 Browser home, bit 2 Desktop home.
// Home bits require Internet. All unused bits and arguments are zero.
class Permissions {
    int fd = -1;

    bool anonymous(bool peer) const {
        sockaddr_un address{};
        socklen_t len = sizeof address;
        auto *addr = reinterpret_cast<sockaddr *>(&address);
        int rc = peer ? getpeername(fd, addr, &len) : getsockname(fd, addr, &len);
        return !rc && len == offsetof(sockaddr_un, sun_path) && address.sun_family == AF_UNIX;
    }

public:
    static constexpr quint8 Internet = 1, Browser = 2, Desktop = 4;
    quint8 state = 0;

    explicit Permissions(const char *number) {
        if (!number)
            return;
        bool ok = false;
        int candidate = QByteArray(number).toInt(&ok);
        if (!ok || candidate < 3 || QByteArray::number(candidate) != number)
            return;
        fd = candidate;
        int type = 0;
        socklen_t len = sizeof type;
        if (fcntl(fd, F_SETFD, FD_CLOEXEC) < 0 ||
            getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) < 0 || type != SOCK_SEQPACKET ||
            !anonymous(false) || !anonymous(true)) {
            close(fd);
            fd = -1;
        }
    }
    Permissions(const Permissions &) = delete;
    Permissions &operator=(const Permissions &) = delete;
    ~Permissions() {
        if (fd >= 0)
            close(fd);
    }
    int socket() const { return fd; }

    bool exchange(char op, quint8 value = 0) {
        // Bound the single outstanding exchange. Never resend a change
        // after a missing acknowledgement.
        const quint8 request[]{quint8(op), value};
        if (fd < 0 || send(fd, request, 2, MSG_DONTWAIT | MSG_NOSIGNAL) != 2)
            return false;
        QDeadlineTimer until(1000, Qt::PreciseTimer);
        while (!until.hasExpired()) {
            pollfd p{fd, POLLIN, 0};
            int n = poll(&p, 1, int(until.remainingTime()));
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0 || !(p.revents & POLLIN) || (op == 'Q' && p.revents != POLLIN))
                return false;
            quint8 reply[2]{};
            iovec iov{reply, sizeof reply};
            msghdr msg{};
            msg.msg_iov = &iov;
            msg.msg_iovlen = 1;
            // No control buffer. Linux discards rights and sets MSG_CTRUNC.
            if (recvmsg(fd, &msg, MSG_DONTWAIT) != 2 || msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC))
                return false;
            const quint8 mask = reply[1];
            if (reply[0] != 'S' || mask > 7 || (mask && !(mask & Internet)))
                return false;
            if (op != 'Q' && mask != (op == 'A' ? Internet : value))
                return false;
            state = mask;
            return true;
        }
        return false;
    }
};

// Return 0 only on confirmed permission, 1 for Not Now and 2 if unavailable.
static int firstUse(Permissions &channel, bool ssh) {
    if (!channel.exchange('Q'))
        return 2;
    if (channel.state & Permissions::Internet)
        return 0;
    QMessageBox ask(QMessageBox::Question, ssh ? "SSH" : "Browser",
                    "Let the desktop use the Internet?", QMessageBox::NoButton);
    ask.setInformativeText("Browser and SSH share this setting. Home addresses stay off. "
                           "You can change this in Desktop settings.");
    auto *allow = ask.addButton("Allow", QMessageBox::AcceptRole);
    auto *deny = ask.addButton("Not Now", QMessageBox::RejectRole);
    ask.setDefaultButton(deny);
    ask.setEscapeButton(deny);
    deny->setFocus();
    bool lost = false;
    QSocketNotifier watch(channel.socket(), QSocketNotifier::Read);
    QObject::connect(&watch, &QSocketNotifier::activated, &ask, [&] {
        lost = true;
        watch.setEnabled(false);
        ask.reject();
    });
    ask.exec();
    watch.setEnabled(false);
    bool accepted = ask.clickedButton() == allow;
    if (lost || !channel.exchange(accepted ? 'A' : 'N'))
        return 2;
    return accepted ? 0 : 1;
}

static int settings(const QString &path, Preferences p, Permissions &channel) {
    QDialog dialog;
    dialog.setWindowTitle("Desktop settings");
    auto *box = new QVBoxLayout(&dialog);
    box->setContentsMargins(26, 22, 26, 22);
    box->setSpacing(16);
    auto *sharp = new QCheckBox("Sharper text (1920 × 1080)");
    sharp->setChecked(p.width == 1920);
    box->addWidget(sharp);
    box->addWidget(new QLabel("Windows move more slowly than at 1280 × 720."));
    auto *form = new QFormLayout;
    auto *click = new QSpinBox;
    click->setRange(200, 800);
    click->setSingleStep(50);
    click->setSuffix(" ms");
    click->setValue(p.click);
    form->addRow("&Double-click interval", click);
    auto *wheel = new QSpinBox;
    wheel->setRange(1, 12);
    wheel->setValue(p.lines);
    form->addRow("&Lines per wheel step", wheel);
    box->addLayout(form);
    box->addWidget(new QLabel("Display and mouse changes apply next time you open the desktop."));

    auto *group = new QGroupBox("Internet");
    auto *access = new QFormLayout(group);
    auto *internet = new QCheckBox("Let the desktop use the Internet");
    auto *browser = new QCheckBox("Allow home addresses");
    auto *desktop = new QCheckBox("Allow home addresses");
    browser->setAccessibleName("Browser — Allow home addresses");
    desktop->setAccessibleName("Desktop — Allow home addresses");
    auto *status = new QLabel("Internet changes apply when you save.");
    access->addRow(internet);
    access->addRow("Browser", browser);
    access->addRow("Desktop", desktop);
    access->addRow(status);
    box->addWidget(group);
    auto setHomeEnabled = [=](bool on) {
        for (auto *home : {browser, desktop}) {
            home->setEnabled(on);
            if (!on)
                home->setChecked(false);
        }
    };
    QObject::connect(internet, &QCheckBox::toggled, &dialog, setHomeEnabled);
    setHomeEnabled(false);
    QSocketNotifier *watch = nullptr;
    auto unavailable = [&] {
        if (watch)
            watch->setEnabled(false);
        internet->setChecked(false);
        internet->setEnabled(false);
        status->setText("Internet settings are unavailable.");
    };
    if (channel.exchange('Q')) {
        internet->setChecked(channel.state & Permissions::Internet);
        browser->setChecked(channel.state & Permissions::Browser);
        desktop->setChecked(channel.state & Permissions::Desktop);
        // No unsolicited messages. Readability between replies means the
        // parent closed the socket or the exchange is out of sync.
        watch = new QSocketNotifier(channel.socket(), QSocketNotifier::Read, &dialog);
        QObject::connect(watch, &QSocketNotifier::activated, &dialog, unavailable);
    } else {
        unavailable();
    }
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    box->addWidget(buttons);
    buttons->button(QDialogButtonBox::Save)->setDefault(true);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        Preferences next{sharp->isChecked() ? 1920 : 1280, click->value(), wheel->value()};
        if ((next.line() != p.line() || !internet->isEnabled()) && !save(path, next)) {
            QMessageBox::warning(&dialog, "Desktop settings", "Could not save these settings.");
            return;
        }
        quint8 mask = (internet->isChecked() ? Permissions::Internet : 0)
                    | (browser->isChecked() ? Permissions::Browser : 0)
                    | (desktop->isChecked() ? Permissions::Desktop : 0);
        if (internet->isEnabled() && mask != channel.state && !channel.exchange('S', mask)) {
            unavailable();
            QMessageBox::warning(&dialog, "Desktop settings", "Could not confirm the Internet settings.");
            return;
        }
        dialog.accept();
    });
    sharp->setFocus();
    dialog.exec();
    return 0;
}

// Below 20 MB free, Home gets a sentence: programs can't save much more. It is
// read when the desktop opens and when the Start menu opens; nothing watches.
static QString fullHome() {
    const qint64 bytes = QStorageInfo(QDir::homePath()).bytesAvailable();
    if (bytes < 0 || bytes >= 20 * 1000 * 1000)
        return {};
    return "Home is almost full.\nDelete files to make room.";
}

// An ordinary Wayland window so labwc can position it against the usable
// bottom-left corner, above the panel. A Qt popup is relative to its parent.
class StartMenu final : public QDialog {
public:
    StartMenu() : QDialog(nullptr, Qt::Window | Qt::FramelessWindowHint) {}

protected:
    bool event(QEvent *event) override {
        if (event->type() == QEvent::WindowDeactivate && isVisible()) {
            // Hiding on accept can itself deactivate the menu synchronously.
            QTimer::singleShot(0, this, [this] {
                if (isVisible() && !isActiveWindow()) reject();
            });
        }
        return QDialog::event(event);
    }
};

static int startMenu() {
    const QString full = fullHome();
    // The window manager places the menu by this name; with the warning it is taller.
    QApplication::setDesktopFileName(full.isEmpty() ? "lumo-start" : "lumo-start-full");
    struct Entry {
        QString title, icon, program;
        QStringList arguments;
    };
    const QString sheet = "-stylesheet=/home/Home/.config/lumo.qss";
    const Entry entries[] = {
        {"Files", "system-file-manager", "/usr/bin/pcmanfm-qt", {sheet, "--profile=lxqt", QDir::homePath()}},
        {"Editor", "accessories-text-editor", "/usr/bin/corepad", {sheet}},
        {"Pictures", "image-x-generic", "/usr/bin/lximage-qt", {sheet}},
        {"Terminal", "utilities-terminal", "/usr/bin/qterminal", {sheet}},
        {"Browser", "internet-web-browser", "/usr/local/bin/bridge-guest", {"--browser"}},
        {"Desktop settings", "preferences-system", "/usr/local/bin/desktop-settings", {sheet}},
        {"Return to Hub", "system-shutdown", "/usr/local/bin/lumo-return", {}},
    };
    StartMenu menu;
    menu.setWindowTitle("Start");
    auto *layout = new QVBoxLayout(&menu);
    layout->setContentsMargins(4, 4, 4, 4);
    int top = 0;
    if (!full.isEmpty()) {
        layout->setSpacing(0);
        auto *warning = new QLabel(full);
        warning->setWordWrap(true);
        warning->setContentsMargins(8, 4, 8, 4);
        warning->setFixedHeight(top = 56);
        layout->addWidget(warning);
    }
    auto *list = new QListWidget;
    layout->addWidget(list);
    list->setFrameShape(QFrame::NoFrame);
    list->setIconSize(QSize(26, 26));
    list->setMouseTracking(true);
    list->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    list->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    for (const auto &entry : entries) {
        auto *row = new QListWidgetItem(QIcon::fromTheme(entry.icon), entry.title, list);
        row->setSizeHint(QSize(292, 44));
    }
    menu.setFixedSize(300, list->count() * 44 + 8 + top);
    list->setCurrentRow(0);
    list->setFocus();
    QObject::connect(list, &QListWidget::itemEntered, list,
                     [list](QListWidgetItem *row) { list->setCurrentItem(row); });
    QObject::connect(list, &QListWidget::itemClicked, &menu, &QDialog::accept);
    QObject::connect(list, &QListWidget::itemActivated, &menu, &QDialog::accept);
    int chosen = -1;
    QObject::connect(&menu, &QDialog::accepted, [&] { chosen = list->currentRow(); });
    menu.exec();
    if (chosen < 0 || chosen >= list->count()) return 0;
    const auto &entry = entries[chosen];
    if (entry.program == "/usr/local/bin/lumo-return") {
        // Once the menu closes, replace it with the close coordinator.
        execl("/usr/local/bin/lumo-return", "lumo-return", static_cast<char *>(nullptr));
    } else if (QProcess::startDetached(entry.program, entry.arguments))
        return 0;
    QMessageBox::warning(nullptr, "Start", "Could not open " + entry.title + ".");
    return 1;
}

int main(int argc, char **argv) {
    if (!getuid() || !qEnvironmentVariable("HOME").startsWith('/'))
        return 2;
    const QString path = QDir::home().filePath(".config/lumo-desktop.conf");
    // The launcher needs the saved size before the Wayland display exists.
    if (argc == 2 && !std::strcmp(argv[1], "--read")) {
        std::fputs(load(path).line().constData(), stdout);
        return 0;
    }
    bool internet = argc == 4 && !std::strcmp(argv[1], "--internet");
    bool ssh = internet && !std::strcmp(argv[2], "ssh");
    if (internet && !ssh && std::strcmp(argv[2], "browser"))
        return 2;
    bool manage = argc == 3 && !std::strcmp(argv[1], "--settings");
    Permissions channel(internet ? argv[3] : manage ? argv[2] : nullptr);
    if (internet && channel.socket() < 0)
        return 2;
    QApplication app(argc, argv);
    if (internet)
        return firstUse(channel, ssh);
    if (manage)
        return settings(path, load(path), channel);
    if (argc == 2 && !std::strcmp(argv[1], "--ssh-home-denied")) {
        QMessageBox::information(nullptr, "SSH", "SSH cannot reach a home address.\n"
                                 "Open Desktop settings → Internet → Desktop and turn on "
                                 "Allow home addresses.");
        return 0;
    }
    if (argc == 2 && !std::strcmp(argv[1], "--space")) {
        const QString full = fullHome();
        if (!full.isEmpty())
            QMessageBox::warning(nullptr, "Home", full);
        return 0;
    }
    if (argc == 2 && !std::strcmp(argv[1], "--menu"))
        return startMenu();
    if (argc == 2 && !std::strcmp(argv[1], "--check")) {
        auto *screen = app.primaryScreen();
        std::printf("width=%d doubleClickInterval=%d wheelScrollLines=%d\n",
                    qRound(screen->size().width() * screen->devicePixelRatio()),
                    app.doubleClickInterval(), app.wheelScrollLines());
        return 0;
    }
    if (argc != 1)
        return 2;
    return settings(path, load(path), channel);
}
