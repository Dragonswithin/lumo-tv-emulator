#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Change disposable desktop launcher sources only, never the installed build."""
import os
from pathlib import Path

work = Path.cwd()
root = Path(os.environ["TMPDIR"])
if (root.parent != Path("/var/tmp") or not root.name.startswith("project-step.")
        or work.parent != root / "wpe-build" or not work.name.startswith("source.")
        or work.stat().st_uid != os.getuid()):
    raise SystemExit("Need the private WPE build directory")


def insert(file, anchor, text):
    path = work / file
    if not path.is_file() or path.is_symlink():
        raise SystemExit("Expected a regular temporary source")
    source = path.read_text()
    if source.count(anchor) != 1:
        raise SystemExit(f"Review the {file} fixture against this revision")
    path.write_text(source.replace(anchor, text + anchor))


# Keep the first process alive after losing its initial IPC connection.
# Its parent must observe the replacement request even without SIGCHLD.
insert("launch.c", '    CHECK(execve("/worker", args, env));', r'''
    if (role == NET && (!unlink("/cookies/before-one") || !unlink("/cookies/before-two"))) {
        usleep(1400000);
        close(childfd);
        sleep(24);
        return 78;
    }
''')

# The Qt driver signals only after verifying the ready paint. The disposable
# helper then closes only this tab's existing connection to the network role.
insert("relay.c", "    close(fd);", r'''
    int test_pair = -1;
    if (role == NET && !unlink("/Downloads/arm-after")) {
        test_pair = dup(fd);
        CHECK(test_pair);
    }
''')
insert("relay.c", "    // Remain as the WebKit child", r'''
    if (test_pair >= 0) {
        struct pollfd watch_worker = {ch, POLLIN, 0};
        while (!poll(&watch_worker, 1, 40)) {
            if (!unlink("/Downloads/after-paint")) {
                CHECK(shutdown(test_pair, SHUT_RDWR));
                break;
            }
        }
        close(test_pair);
    }
''')
