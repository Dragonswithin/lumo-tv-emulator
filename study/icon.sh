#!/bin/bash
# Run as the desktop account. Use exactly the image named in GTK's diagnostic.
set -eu
export GDK_PIXBUF_MODULE_FILE=$HOME/pixbuf
gdk-pixbuf-query-loaders >"$GDK_PIXBUF_MODULE_FILE"
icon=/usr/share/icons/Adwaita/scalable/status/image-missing.svg
test -s "$icon"
ls -l "$icon" /usr/libexec/glycin-loaders/2+/glycin-svg
grep -A3 svg /usr/share/glycin-loaders/2+/conf.d/glycin-svg.conf | head -5
status=0
strace -f -s 100 -o /tmp/icon.trace gdk-pixbuf-pixdata "$icon" /tmp/output || status=$?
echo "pixdata exit $status"
grep -E 'image-missing|glycin|memfd_create' /tmp/icon.trace | tail -20
grep -F 'memfd_create("glycin-frame"' /tmp/icon.trace
