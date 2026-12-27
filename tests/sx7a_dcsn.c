/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The register guard of lumo-dcsn.h: which pages belong to secure code, what
 * a refused access leaves in the guard's registers, and how the kernel's
 * interrupt handler reads and clears it. No guest or QEMU is involved. */
#include <assert.h>

#include "../hardware/lumo-dcsn.h"

static uint32_t page[1024];

int main(void)
{
    /* The kernel's list: pages for both directions, then those for reads. */
    static const uint32_t both[] = {0xf5003000, 0xf0017000, 0xfa001ffc, 0xf5005100, 0xf5008000,
                                    0xf5036fe8, 0xf1040000, 0xf1041100, 0xf105fffc};
    static const uint32_t reads[] = {0xf5002000, 0xf0016ffc, 0xfa000010};
    static const uint32_t open[] = {0xf5004000, 0xf5001ffc, 0xf0018000, 0xfa002000, 0xf1060000, 0xf103fffc, 0xf500ee80};
    for (unsigned i = 0; i < sizeof(both) / sizeof(*both); ++i) {
        assert(dcsn_secure_only(both[i], false) && dcsn_secure_only(both[i], true));
    }
    for (unsigned i = 0; i < sizeof(reads) / sizeof(*reads); ++i) {
        assert(dcsn_secure_only(reads[i], false) && !dcsn_secure_only(reads[i], true));
    }
    for (unsigned i = 0; i < sizeof(open) / sizeof(*open); ++i) {
        assert(!dcsn_secure_only(open[i], false) && !dcsn_secure_only(open[i], true));
    }

    /* Without the kernel's selection there is a report but no interrupt. */
    dcsn_refuse(page, 0xf1041100, false);
    assert(page[3] == 0xf1041100 && page[4] == (3u << 24 | 1u << 8) && !dcsn_pending(page));
    page[DCSN_INT_ENABLED / 4] = 1;
    assert(dcsn_pending(page));

    /* The first access stays until the handler clears it. */
    dcsn_refuse(page, 0xf5005104, true);
    assert(page[3] == 0xf1041100);
    dcsn_written(page, DCSN_INT_ENABLE, 1);
    assert(dcsn_pending(page));
    dcsn_written(page, DCSN_INT_CLEAR, 1);
    assert(!dcsn_pending(page));
    dcsn_refuse(page, 0xf5005104, true);
    assert(page[3] == 0xf5005104 && page[4] == 3u << 24 && dcsn_pending(page));
    return 0;
}
