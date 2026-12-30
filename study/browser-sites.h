// SPDX-License-Identifier: GPL-2.0-or-later
// The browser window's side of websites: what it keeps about the tab that
// begins with the start page, and the words for a site that did not come and
// for a file that did.
// browser-ui.cpp includes this once. desktop-sites.h, in the page view, has the
// messages; the view alone decides where a tab may go.
//
// `address` is what the view last reported, empty on the start page. `wanted`
// is opened after the next first picture, when a tab had to be started again.
// The view sends titles and the state of Back and Forward only after its first
// command, so every start tab gets one (STOP or OPEN) after its first picture.
#pragma once
#include <QString>

namespace {
constexpr int AddressMax = 2048, TitleMax = 256, HostMax = 253;
// ADDR's and STAT's bits.
constexpr quint32 Secure = 1, SamePage = 2;
constexpr quint32 PageLoading = 1, HasBack = 2, HasForward = 4;

struct Site {
    QString address, wanted;
    quint32 flags = 0;
    bool secure = false;
    // The tab's page is gone; its address stays, to open it once more.
    void gone() {
        flags = 0;
        secure = false;
    }
};

// `host` is the name of the file for the last three.
inline QString siteError(quint32 reason, const QString &host) {
    const QString name = host.isEmpty() ? reason < 6 ? QStringLiteral("the site") : QStringLiteral("the file")
                         : host.size() > 40 ? host.left(39) + QChar(0x2026)
                                            : host;
    switch (reason) {
    case 1:
        return "Can't connect to " + name + ".";
    case 2:
        return name + " has no valid certificate.";
    case 3:
        return "The TV's clock is wrong, so " + name + " can't be checked.";
    case 4:
        return "That isn't a web address.";
    case 6:
        return "Downloading " + name + "…";
    case 7:
        return name + " is in Downloads.";
    case 8:
        return "Couldn't download " + name + ".";
    default:
        return "This kind of file can't be opened.";
    }
}
} // namespace
