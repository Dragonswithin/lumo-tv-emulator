// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <QEvent>
#include <QGuiApplication>
#include <QTimer>
#include <QWindow>
#include <cstdio>
#include <qpa/qplatformnativeinterface.h>
#include <wayland-client.h>

// The first nonempty Expose is Qt Wayland's application-side notification
// of the initial configure. Ask for a frame callback on the SAME wl_surface
// before Qt commits its buffer. Do not commit, attach or dispatch for Qt.
class FirstFrame final : public QObject {
    wl_callback *callback = nullptr;
    bool delivered = false;
    QTimer deadline;

    static void done(void *data, wl_callback *, uint32_t) {
        auto &self = *static_cast<FirstFrame *>(data);
        self.cancel();
        self.delivered = true;
        if (qEnvironmentVariableIsSet("LUMO_BROWSER_TEST"))
            std::fprintf(stderr, "window-frame=received\n");
    }

    bool eventFilter(QObject *object, QEvent *event) override {
        if (event->type() != QEvent::Expose || delivered || deadline.isActive())
            return false;
        auto *window = static_cast<QWindow *>(object);
        if (!window->isExposed() || window->size().isEmpty())
            return false;
        auto *platform = QGuiApplication::platformNativeInterface();
        auto *surface = platform ? static_cast<wl_surface *>(
            platform->nativeResourceForWindow("surface", window)) : nullptr;
        deadline.start();
        static const wl_callback_listener listener{done};
        if (surface) {
            callback = wl_surface_frame(surface);
            if (callback)
                wl_callback_add_listener(callback, &listener, this);
        }
        return false;
    }

  public:
    template<class F> void watch(QWindow *window, F timeout) {
        deadline.setSingleShot(true);
        deadline.setTimerType(Qt::PreciseTimer);
        deadline.setInterval(2000);
        connect(&deadline, &QTimer::timeout, this, timeout);
        window->installEventFilter(this);
    }

    void cancel() {
        deadline.stop();
        if (callback)
            wl_callback_destroy(callback);
        callback = nullptr;
        delivered = false;
    }
    ~FirstFrame() override { cancel(); }
};
