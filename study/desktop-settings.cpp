// SPDX-License-Identifier: GPL-2.0-or-later
// Study only, inside the unprivileged desktop. Qt6Widgets, no moc.
#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QIcon>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QTimer>
#include <cstdio>
#include <cstring>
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

static int settings(const QString &path, Preferences p) {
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
    box->addWidget(new QLabel("Changes apply next time you open the desktop."));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    box->addWidget(buttons);
    buttons->button(QDialogButtonBox::Save)->setDefault(true);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (save(path, {sharp->isChecked() ? 1920 : 1280, click->value(), wheel->value()}))
            dialog.accept();
        else
            QMessageBox::warning(&dialog, "Desktop settings", "Could not save these settings.");
    });
    sharp->setFocus();
    dialog.exec();
    return 0;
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
    QApplication::setDesktopFileName("lumo-start");
    struct Entry {
        QString title, icon, program;
        QStringList arguments;
    };
    const Entry entries[] = {
        {"Files", "system-file-manager", "/usr/bin/pcmanfm-qt", {"--profile=lxqt", QDir::homePath()}},
        {"Editor", "accessories-text-editor", "/usr/bin/corepad", {}},
        {"Pictures", "image-x-generic", "/usr/bin/lximage-qt", {}},
        {"Terminal", "utilities-terminal", "/usr/bin/qterminal", {}},
        {"Desktop settings", "preferences-system", "/usr/local/bin/desktop-settings", {}},
        {"Return to Hub", "system-shutdown", "/usr/local/bin/lumo-return", {}},
    };
    StartMenu menu;
    menu.setWindowTitle("Start");
    auto *layout = new QVBoxLayout(&menu);
    layout->setContentsMargins(4, 4, 4, 4);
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
    menu.setFixedSize(300, list->count() * 44 + 8);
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
    const auto preferences = load(path);
    // The launcher needs the saved size before the Wayland display exists.
    if (argc == 2 && !std::strcmp(argv[1], "--read")) {
        std::fputs(preferences.line().constData(), stdout);
        return 0;
    }
    QApplication app(argc, argv);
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
    return settings(path, preferences);
}
