// SPDX-License-Identifier: GPL-2.0-or-later
// Entry point of the pinned WPE network worker only. The relay, UI
// and page process have separate address spaces. Keep both class refs
// until _exit. No session object, resolver, connection or thread here.
#include <gio/gio.h>
#include <libsoup/soup.h>

static int prepare_classes(void) {
    return g_type_class_ref(G_TYPE_INET_SOCKET_ADDRESS) &&
           g_type_class_ref(SOUP_TYPE_SESSION);
}

#ifndef LUMO_ORDER_TEST
// Same exported entry used by Debian's WPENetworkProcess for WPE 2.54.6.
extern int network_main(int, char **) __asm__("_ZN6WebKit18NetworkProcessMainEiPPc");
int main(int argc, char **argv) {
    if (!prepare_classes()) return 79;
    return network_main(argc, argv);
}
#endif
