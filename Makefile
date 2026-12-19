# SPDX-License-Identifier: GPL-2.0-or-later
PYTHON ?= python3
CC ?= cc
CFLAGS ?= -O2
export PYTHONDONTWRITEBYTECODE := 1
unexport PYTHONPATH

.PHONY: bench run demo test check check-models check-hdmi check-ui check-boot check-preview gpu-bench fetch engines rebuild-engines install uninstall preview clean
.DELETE_ON_ERROR:

bench: build/bench.so

build/bench.so: native/bench.c $(wildcard hardware/lumo-*.h) Makefile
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

check-ui: bench
	$(PYTHON) -B -m tests.desktop_check

check-boot:
	$(PYTHON) -B -m tests.boot_check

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
