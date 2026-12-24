# SPDX-License-Identifier: GPL-2.0-or-later
PYTHON ?= python3
CC ?= cc
CFLAGS ?= -O2
export PYTHONDONTWRITEBYTECODE := 1
unexport PYTHONPATH

.PHONY: bench run demo test check check-models check-hdmi check-uhd check-ui check-boot check-offscreen check-preview check-stress gpu-bench fetch engines rebuild-engines install uninstall preview clean
.DELETE_ON_ERROR:

bench: build/bench.so

build/bench.so: native/bench.c native/color.h $(wildcard hardware/lumo-*.h) Makefile
	mkdir -p build
	$(CC) -std=c17 -shared -fPIC $(CPPFLAGS) $(CFLAGS) -Wall -Wextra -Wno-unused-function $< $(LDFLAGS) -lm -o $@.tmp
	mv -f -- $@.tmp $@

run: bench
	$(PYTHON) -B -m sim

demo:
	$(PYTHON) -B -m sim --demo

test: bench
	$(PYTHON) -B -m unittest discover -s tests -p 'test_*.py' -v

check-models:
	./tools/check-models.sh

check: test check-models

# Times the M60-D1 graphics kernels and checks every result. Not part of check.
gpu-bench:
	@tmp=$$(mktemp -d /var/tmp/lumo-tv.XXXXXXXX); trap 'rm -rf -- "$$tmp"' EXIT; \
		$(CC) -O2 -std=c17 -Wall -Wextra -Werror -Wno-unused-function native/gpu_bench.c -o "$$tmp/bench" -lm \
		&& "$$tmp/bench"

check-hdmi: bench
	$(PYTHON) -B -m tests.hdmi_check

check-uhd:
	LUMO_CHECK_UHD=1 $(PYTHON) -B -m unittest tests.test_uhd

check-ui: bench
	$(PYTHON) -B -m tests.desktop_check

check-boot:
	$(PYTHON) -B -m tests.boot_check

# Four bare ARM cores against the built engine, for a new QEMU or a changed patch. Not part of check.
check-stress:
	$(PYTHON) -B -m tests.stress_check

# Keep automated desktop and guest checks away from the user's display.
# Only these tests inherit the offscreen settings. Run one guest at a time.
check-offscreen: bench
	@set -eu; tmp=$$(mktemp -d /var/tmp/lumo-tv.XXXXXXXX); trap 'rm -rf -- "$$tmp"' EXIT; \
		unset DISPLAY WAYLAND_DISPLAY WAYLAND_SOCKET XAUTHORITY SESSION_MANAGER \
			XDG_ACTIVATION_TOKEN DESKTOP_STARTUP_ID; \
		export TMPDIR="$$tmp" XDG_RUNTIME_DIR="$$tmp" XDG_CACHE_HOME="$$tmp/cache" \
			XDG_CONFIG_HOME="$$tmp/config" XDG_DATA_HOME="$$tmp/data" \
			DBUS_SESSION_BUS_ADDRESS="unix:path=$$tmp/bus" PULSE_SERVER="unix:$$tmp/audio" \
			QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software LIBGL_ALWAYS_SOFTWARE=1 \
			QTWEBENGINE_CHROMIUM_FLAGS='--disable-gpu --mute-audio'; \
		$(PYTHON) -B -m tests.desktop_check; \
		$(PYTHON) -B -m tests.desktop_check --hdmi; \
		$(PYTHON) -B -m tests.boot_check; \
		$(PYTHON) -B -m tests.boot_check --usb --pause; \
		$(PYTHON) -B -m tests.ethernet_check; \
		$(PYTHON) -B -m tests.boot_check --hdmi

fetch:
	./tools/fetch-engines.sh

# BOARD=sx7b builds the comparison board into build/engines-sx7b (docs/BUILD.md).
engines:
	$(PYTHON) -B -m sim.engine_build $(if $(BOARD),--board $(BOARD))

rebuild-engines:
	$(PYTHON) -B -m sim.engine_build --force $(if $(BOARD),--board $(BOARD))

install: bench
	$(PYTHON) -B tools/shortcut.py install

uninstall:
	$(PYTHON) -B tools/shortcut.py uninstall

preview:
	$(PYTHON) -B tools/preview.py

check-preview: preview
	$(PYTHON) -B -m tests.preview_check

clean:
	rm -f -- build/bench.so build/bench.so.tmp
