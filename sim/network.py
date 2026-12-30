# SPDX-License-Identifier: GPL-2.0-or-later
"""Optional internet uplinks for the guest's virtual Ethernet and Wi-Fi.

sim/machine.py owns the two adapter files (sx7lan and sx7wifi, laid out by
hardware/lumo-net.h) and always attaches both adapters to the guest. Without
an uplink the adapters stay offline, which is the default and the only mode
for the hardware bench and the CPU demo. A session started with another
network choice gets one lumo-router engine (native/router.c) per enabled
adapter. Each router has its own NAT, DHCP lease and DNS forwarder from the
pinned libslirp, and filters guest frames with native/router-policy.h.

Each router runs in its own Bubblewrap namespace. Only that namespace shares
the host network and /etc/resolv.conf. Routers stop before main-board power
loss erases the adapter files and restart with the next ARM boot, so each
boot gets a fresh lease. A router that exits is reported as stopped and the
guest keeps running.
"""

import contextlib
import os
import struct

from . import process
from .isolated import sandbox

NETWORKS = {"offline": "Offline", "ethernet": "Ethernet", "wifi": "Wi-Fi", "both": "Ethernet + Wi-Fi"}
KINDS = ("ethernet", "wifi")
# SX7Net in hardware/lumo-net.h: 16 counters, two frame rings, then radio state.
STATS = struct.Struct("<16I")
ROUTER_COUNTERS = slice(32, 64)  # packets..tcp, owned by the router
RADIO = struct.Struct("<3I")
RADIO_OFFSET = STATS.size + 2 * (8 + 128 * 1520)
WARNING = ("The guest can reach the internet from this PC. Stock TV software may contact its "
           "maker's servers. Use only trusted, nonpersonal test images.")


def check_mode(mode):
    if mode not in NETWORKS:
        raise ValueError("Unknown network choice")


def enabled(mode):
    check_mode(mode)
    return tuple(kind for kind in KINDS if mode in (kind, "both"))


def usb_resets(fd):
    """Count resets of the combined Wi-Fi and Bluetooth USB device, even offline."""
    return STATS.unpack(os.pread(fd, STATS.size, 0))[7]  # SX7Net.resets


@contextlib.contextmanager
def unchanged_usb(fd):
    """Start after enumeration. A USB reset during the check would interrupt Wi-Fi."""
    before = usb_resets(fd)
    yield before
    after = usb_resets(fd)
    if after != before:
        raise RuntimeError(f"Wi-Fi and Bluetooth USB reset count changed from {before} to {after}")


def link_status(fd, kind):
    """Summarize router counters as one state. No addresses or packet contents."""
    stats = STATS.unpack(os.pread(fd, STATS.size, 0))
    active, sent, received = stats[:3]
    dhcp, dns, sent_public, received_public, tcp = stats[11:16]
    if tcp and received_public:
        state = "TCP reply"
    elif received_public:
        state = "Internet reply"
    elif sent_public:
        state = "Connecting"
    elif dns:
        state = "DNS reply"
    elif dhcp:
        state = "DHCP reply"
    else:
        state = "Ready" if active else "Starting"
    result = dict(state=state, sent=sent, received=received, dhcp=dhcp, dns=dns,
                  outbound=sent_public, inbound=received_public, tcp=tcp,
                  dropped=stats[3], invalid=stats[4], filtered=stats[9])
    if kind == "wifi":
        scans, joined, _ = RADIO.unpack(os.pread(fd, RADIO.size, RADIO_OFFSET))
        result.update(scans=scans, joined=bool(joined))
        if not joined:
            result["state"] = "Scanning" if scans else "Not joined"
    return result


class Uplinks:
    """Start, stop and report the routers chosen for one session."""

    def __init__(self, stack, programs, adapters, mode="offline"):
        check_mode(mode)
        if set(adapters) != set(KINDS):
            raise ValueError("Expected the Ethernet and Wi-Fi adapter files")
        self.mode = mode
        self.programs = programs
        self.adapters = dict(adapters)
        self.routers = {}
        stack.callback(self.stop)

    def start(self):
        """Give the current boot a fresh router for each enabled adapter."""
        self.stop()
        for kind in enabled(self.mode):
            fd = self.adapters[kind]
            # Keep the guest driver's lifetime counters; reset only the router's.
            os.pwrite(fd, bytes(ROUTER_COUNTERS.stop - ROUTER_COUNTERS.start), ROUTER_COUNTERS.start)
            with contextlib.ExitStack() as scope:
                library = {"libslirp.so.0": self.programs["libslirp.so.0"]}
                with sandbox(self.programs["lumo-router"], library, [str(fd), kind]) as (cmd, fds):
                    at = cmd.index("--")
                    cmd[at:at] = ["--share-net", "--ro-bind", "/etc/resolv.conf", "/etc/resolv.conf"]
                    proc = process.launch_isolated(scope, cmd, (*fds, fd))
                self.routers[kind] = (scope.pop_all(), proc)

    def stop(self):
        while self.routers:
            kind, (scope, _) = self.routers.popitem()
            scope.close()
            os.pwrite(self.adapters[kind], bytes(4), 0)  # SX7Net.active: link down

    def status(self):
        """Per enabled adapter, or an empty dict while offline or in standby."""
        links = {}
        for kind, (_, proc) in self.routers.items():
            if proc.poll() is not None:
                os.pwrite(self.adapters[kind], bytes(4), 0)  # the guest sees the link drop
                links[kind] = dict(state="Stopped")
            else:
                links[kind] = link_status(self.adapters[kind], kind)
        return links
