// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QEvent>
#include <QGuiApplication>
#include <QWindow>
#include <cstdio>
#include <functional>
#include <qpa/qplatformnativeinterface.h>
#include <wayland-client.h>

// The first nonempty Expose is Qt Wayland's application-side notification
// of the initial configure. Ask for a frame callback on the SAME wl_surface
// before Qt commits its buffer. Do not commit, attach or dispatch for Qt.
class FirstFrame final : public QObject {
    wl_callback *callback = nullptr;
    bool delivered = false, armed = false;
    quint8 serial = 0;
    std::function<void(quint8, bool)> report;

    static void done(void *data, wl_callback *, uint32_t) {
        auto &self = *static_cast<FirstFrame *>(data);
        self.cancel();
        self.delivered = true;
        if (qEnvironmentVariableIsSet("LUMO_BROWSER_TEST"))
            std::fprintf(stderr, "window-frame=received\n");
    }

    bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() != QEvent::Expose || delivered || armed)
            return false;
        auto *window = static_cast<QWindow *>(object);
        if (!window->isExposed() || window->size().isEmpty())
            return false;
        auto *platform = QGuiApplication::platformNativeInterface();
        auto *surface = platform ? static_cast<wl_surface *>(
            platform->nativeResourceForWindow("surface", window)) : nullptr;
        armed = true;
        report(++serial, true);
        static const wl_callback_listener listener{done};
        if (surface) {
            callback = wl_surface_frame(surface);
            if (callback)
                wl_callback_add_listener(callback, &listener, this);
        }
        return false;
    }

  public:
    // The session owner is outside the freezer and knows when Home hides
    // us. Ignore a timeout that crosses a callback or a later remap.
    template<class F> void watch(QWindow *window, F notify) {
        report = notify;
        window->installEventFilter(this);
    }

    bool waiting(quint8 id) const { return armed && id == serial; }

    void cancel() {
        if (armed)
            report(serial, false);
        armed = false;
        if (callback)
            wl_callback_destroy(callback);
        callback = nullptr;
        delivered = false;
    }
    ~FirstFrame() override {
        if (callback)
            wl_callback_destroy(callback);
    }
};
