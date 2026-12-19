/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Optional runtime table of guest code-entry markers for host-only observations.
 *
 * The public emulator ships no table. A caller that studies a specific
 * stock OS names a text file in LUMO_SX7_MARKERS before QEMU starts; the
 * lumo-sx7 machine loads it once at init through sx7_markers_load(). Without
 * the variable the table stays empty and every observer below is inert.
 *
 * Each "M <offset> <sha256> <kind>" line names a 4 KiB executable page by the
 * SHA-256 of its first 256 bytes and an even entry offset within it. The
 * translator hook in lumo-execution.h records hits for marker i in the video
 * observation page: a sticky per-core flag at SX7B_FIRST + 4 * i, a zero
 * return count at +1024 for SX7_FILE_RESULT and a wrapping per-core count at
 * +2048. Each "T <name> <offset>" line places one of the four Turing timing
 * counters (PREPARE, LOAD, INPUT, RETURN) used by lumo-turing.h; an offset of
 * zero leaves the Turing test disabled.
 *
 * A malformed file stops the machine with an error rather than running with a
 * partial table. The table is fixed after init and only read by the
 * translator, so it needs no locking. No guest memory is stored here.
 */
#ifndef LUMO_SX7_MARKERS_H
#define LUMO_SX7_MARKERS_H

#define SX7B_FIRST 64u
/* Flags, results and counts share the first 3 KiB of the observation page. */
#define SX7B_MARKER_LIMIT ((1024u - SX7B_FIRST) / 4u)

enum {
    SX7_ENTRY, SX7_TLS, SX7_FILE_RESULT, SX7_TLS_BEGIN, SX7_TLS_GATE, SX7_TLS_END,
    SX7_PEM_BEGIN, SX7_PEM_READER, SX7_PEM_END, SX7_MARKER_KINDS
};

typedef struct {
    uint16_t offset;
    char sha256[65];
    uint8_t kind;
} SX7BMarker;

extern SX7BMarker sx7b_markers[SX7B_MARKER_LIMIT];
extern unsigned sx7b_marker_count;
extern unsigned sx7a_turing_offset[4];

#define SX7A_TURING_PREPARE sx7a_turing_offset[0]
#define SX7A_TURING_LOAD sx7a_turing_offset[1]
#define SX7A_TURING_INPUT sx7a_turing_offset[2]
#define SX7A_TURING_RETURN sx7a_turing_offset[3]

#ifdef QEMU_OSDEP_H
#include "qemu/error-report.h"

static inline bool sx7_marker_sha(const char *text)
{
    if (strlen(text) != 64) {
        return false;
    }
    for (unsigned i = 0; i < 64; i++) {
        if (!g_ascii_isxdigit(text[i]) || g_ascii_isupper(text[i])) {
            return false;
        }
    }
    return true;
}

/* Load the table named by LUMO_SX7_MARKERS, if any. Exits on a bad table. */
static inline void sx7_markers_load(void)
{
    static const char *const turing[] = { "PREPARE", "LOAD", "INPUT", "RETURN" };
    const char *path = g_getenv("LUMO_SX7_MARKERS");
    g_autofree char *text = NULL;
    g_autoptr(GError) error = NULL;

    if (!path) {
        return;
    }
    if (!g_file_get_contents(path, &text, NULL, &error)) {
        error_report("lumo-sx7: cannot read marker table: %s", error->message);
        exit(1);
    }
    g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
    for (unsigned n = 0; lines[n]; n++) {
        g_auto(GStrv) f = g_strsplit(lines[n], " ", -1);
        guint fields = g_strv_length(f);
        guint64 offset, kind;
        bool ok = false;

        if (fields == 0 || !f[0][0]) {
            continue;
        }
        if (!strcmp(f[0], "M") && fields == 4 && sx7b_marker_count < SX7B_MARKER_LIMIT &&
            g_ascii_string_to_unsigned(f[1], 10, 0, 4094, &offset, NULL) && !(offset % 2) &&
            sx7_marker_sha(f[2]) &&
            g_ascii_string_to_unsigned(f[3], 10, 0, SX7_MARKER_KINDS - 1, &kind, NULL)) {
            SX7BMarker *m = &sx7b_markers[sx7b_marker_count++];
            m->offset = offset;
            memcpy(m->sha256, f[2], 65);
            m->kind = kind;
            ok = true;
        } else if (!strcmp(f[0], "T") && fields == 3 &&
                   g_ascii_string_to_unsigned(f[2], 10, SX7B_FIRST + 2048,
                                              SX7B_FIRST + 2048 + 4 * (SX7B_MARKER_LIMIT - 1),
                                              &offset, NULL)) {
            for (unsigned i = 0; i < 4; i++) {
                if (!strcmp(f[1], turing[i]) && !sx7a_turing_offset[i]) {
                    sx7a_turing_offset[i] = offset;
                    ok = true;
                }
            }
        }
        if (!ok) {
            error_report("lumo-sx7: invalid marker table line %u", n + 1);
            exit(1);
        }
    }
    if (!sx7b_marker_count) {
        error_report("lumo-sx7: empty marker table");
        exit(1);
    }
}
#endif
#endif
