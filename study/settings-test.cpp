// SPDX-License-Identifier: GPL-2.0-or-later
// Synthetic preferences and an anonymous peer. Only the offscreen plugin.
#define main desktop_settings_entry
#include "desktop-settings.cpp"
#undef main

#include <cassert>
#include <thread>

static void exercise(char action, unsigned char response, int result) {
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair) == 0);
    Permissions channel(QByteArray::number(pair[1]).constData());
    auto guard = std::thread([=] {
        unsigned char packet[3];
        assert(recv(pair[0], packet, sizeof packet, 0) == 2);
        assert(packet[0] == 'Q' && packet[1] == 0);
        assert(send(pair[0], "S\0", 2, MSG_NOSIGNAL) == 2);
        assert(recv(pair[0], packet, sizeof packet, 0) == 2);
        assert(packet[0] == action && packet[1] == (action == 'S' ? 5 : 0));
        const unsigned char reply[2] = {'S', response};
        assert(send(pair[0], reply, sizeof reply, MSG_NOSIGNAL) == 2);
    });
    QTimer::singleShot(10, [=] {
        QWidget *window = QApplication::activeModalWidget();
        assert(window);
        if (action == 'S') {
            auto options = window->findChildren<QCheckBox *>();
            assert(options.size() == 4 && !options[1]->isChecked());
            assert(!options[2]->isEnabled() && !options[3]->isEnabled());
            options[1]->click();
            options[2]->click();
            options[1]->click();
            assert(!options[2]->isChecked());
            options[1]->click();
            options[3]->click();
            window->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        } else {
            auto *ask = qobject_cast<QMessageBox *>(window);
            assert(ask && ask->defaultButton()->text() == "Not Now");
            assert(ask->escapeButton() == ask->defaultButton());
            assert(ask->text() == "Let the desktop use the Internet?");
            for (auto *b : ask->buttons())
                if (b->text() == (action == 'A' ? "Allow" : "Not Now")) {
                    b->click();
                    return;
                }
            assert(false);
        }
    });
    int code = action == 'S' ? settings(QString(), {}, channel) : firstUse(channel, action == 'N');
    assert(code == result);
    guard.join();
    close(pair[0]);
}

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    exercise('N', 0, 1);
    exercise('A', 1, 0);
    exercise('A', 3, 2); // An unexpected home grant must fail.
    exercise('S', 5, 0);
    puts("Consent default, Allow, mismatched grant and separate home switches passed");
}
