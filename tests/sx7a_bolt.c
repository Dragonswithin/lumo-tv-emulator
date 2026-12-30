/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Read the HID items as the USB host sees them. Check field order, signed
 * ranges, report lengths and the scope of the wheel multiplier. */
#include <assert.h>
#include <stddef.h>
#include "../hardware/lumo-bolt-reports.h"

enum { INPUT = 0x80, OUTPUT = 0x90, FEATURE = 0xb0 };
typedef struct {
    unsigned kind, flags, width, count, page, first, last;
    int low, high;
} Field;

static void check(const uint8_t *map, size_t bytes, unsigned app, const Field *fields,
                  size_t n, unsigned input, unsigned output, unsigned feature)
{
    unsigned width = 0, count = 0, page = 0, first = 0, last = 0, depth = 0, logical = 0;
    unsigned physical_min = 0, physical_max = 0, bits[3] = {0};
    int low = 0, high = 0;
    for (size_t i = 0; i < bytes;) {
        uint8_t prefix = map[i++];
        unsigned size = prefix & 3, tag = prefix & 0xfc;
        assert(size <= 2 && i + size <= bytes && (size == 0) == (prefix == 0xc0));
        unsigned value = size ? map[i] : 0;
        if (size == 2) {
            value |= map[i + 1] << 8;
        }
        i += size;
        switch (tag) {
        case 0x04: page = value; break;
        case 0x08:
            if (!first) {
                first = value;
            } else {
                assert(value == last + 1);
            }
            last = value;
            break;
        case 0x18: first = value; break;
        case 0x28: last = value; break;
        case 0x14: low = size == 1 ? (int8_t)value : (int16_t)value; break;
        case 0x24: high = value; break;
        case 0x34: physical_min = value; break;
        case 0x44: physical_max = value; break;
        case 0x74: width = value; break;
        case 0x94: count = value; break;
        case 0xa0:
            if (!depth) {
                assert(value == 1 && (page << 16 | first) == app);
            } else if (value == 2) {
                assert(page == 1 && first == 0x38);
                logical = depth + 1;
            } else {
                assert(!value && page == 1 && first == 1);
            }
            ++depth;
            first = last = 0;
            break;
        case 0xc0:
            assert(depth);
            if (depth-- == logical) {
                logical = 0;
            }
            break;
        case INPUT: case OUTPUT: case FEATURE: {
            assert(depth && n);
            const Field *field = fields++;
            --n;
            assert(tag == field->kind && value == field->flags);
            assert(width == field->width && count == field->count);
            assert(page == field->page && first == field->first && last == field->last);
            assert(low == field->low && high == field->high);
            assert(!!logical == (page == 1 && (first == 0x48 || first == 0x38)));
            if (logical && tag == FEATURE) {
                assert(physical_min == 1 && physical_max == 120);
            } else {
                assert(!physical_min && !physical_max);
            }
            bits[tag == INPUT ? 0 : tag == OUTPUT ? 1 : 2] += count * width;
            first = last = 0;
            break;
        }
        default: assert(!"Unexpected HID item or report ID");
        }
    }
    assert(!depth && !n && bits[0] == input * 8 && bits[1] == output * 8 && bits[2] == feature * 8);
}

#define CHECK(map, app, fields, in, out, feat) \
    check(map, sizeof(map), app, fields, sizeof(fields) / sizeof(*fields), in, out, feat)

int main(void)
{
    static const Field keyboard[] = {
        {INPUT, 2, 1, 8, 7, 0xe0, 0xe7, 0, 1}, {INPUT, 1, 8, 1, 7, 0, 0, 0, 1},
        {INPUT, 0, 8, 6, 7, 0, 101, 0, 101},
        {OUTPUT, 2, 1, 5, 8, 1, 5, 0, 1}, {OUTPUT, 1, 3, 1, 8, 0, 0, 0, 1}
    };
    static const Field mouse[] = {
        {INPUT, 2, 1, 5, 9, 1, 5, 0, 1}, {INPUT, 1, 3, 1, 9, 0, 0, 0, 1},
        {INPUT, 6, 16, 2, 1, 0x30, 0x31, -32768, 32767},
        {FEATURE, 2, 8, 1, 1, 0x48, 0x48, 0, 1},
        {INPUT, 6, 16, 1, 1, 0x38, 0x38, -32768, 32767}
    };
    static const Field consumer[] = {{INPUT, 0, 16, 1, 12, 0, 1023, 0, 1023}};
    static const Field aux[] = {{FEATURE, 2, 8, 1, 0xff00, 2, 2, 0, 255}};
    CHECK(bolt_keyboard, 0x10006, keyboard, 8, 1, 0);
    CHECK(bolt_mouse, 0x10002, mouse, 7, 0, 1);
    CHECK(bolt_consumer, 0xc0001, consumer, 2, 0, 0);
    CHECK(bolt_aux, 0xff000001, aux, 0, 0, 1);
    return 0;
}
