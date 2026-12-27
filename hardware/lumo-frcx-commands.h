/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Commands of the panel converter by number, and how many bytes the stock
 * display library reads back for each, with the times that belong to the
 * receiver of HDMI 5.
 *
 * lumo-frcx.h carries the commands out and takes the size of a reply from
 * frcx_reply_size(). The backlight's and the picture's commands are in
 * lumo-backlight.h and lumo-picture.h. */
#ifndef LUMO_FRCX_COMMANDS_H
#define LUMO_FRCX_COMMANDS_H

#include <stdbool.h>
#include <stdint.h>

#define FRCX_ECHO 0x00f0u
#define FRCX_BOOT_STATUS 0x0105u
#define FRCX_BOOT_OVER 2u
#define FRCX_WATCHDOG 0x0106u
#define FRCX_DISPLAY 0x011cu
#define FRCX_DISPLAY_STATUS 0x011eu
#define FRCX_POWER_OFF 0x0127u
#define FRCX_LAMPS 0x031eu
#define FRCX_LATENCY 0x01f3u
#define FRCX_LOW_LATENCY 0x1027u
#define FRCX_PARAMETERS 0x01f0u
#define FRCX_PANEL_TYPE 0x0401u
#define FRCX_PANEL_NUMBER 27u /* of the M60-D1, which the converter knows from its flash */
#define FRCX_VIDEO_BLANK 0x0402u
#define FRCX_PLATFORM 0x0113u
#define FRCX_INPUT_PINS 0x01e1u
#define FRCX_SAVE 0x0102u
#define FRCX_CHECKSUM_SET 0x031bu
#define FRCX_CHECKSUM 0x031cu
#define FRCX_OSD_PLANE 0x0413u
#define FRCX_OSD_BLANK 0x0418u
#define FRCX_OSD_STRENGTH 0x0622u /* 4 bytes, lowest first, 0 to 0xfff */
#define FRCX_DATA_FORMAT 0x0503u
#define FRCX_INPUT 0x0506u
#define FRCX_LANES 0x050du
#define FRCX_MEASURE_LANES 0x053au /* the source, the lanes with bit 7 for once more, 0 */
#define FRCX_MP_SOURCE 0x050eu
#define FRCX_OSD_SOURCE 0x050fu
#define FRCX_HDMI_STATUS 0x0512u
#define FRCX_STATUS_READ 0x80000000u
#define FRCX_SSR 0x052eu
#define FRCX_PLL 0x051cu
#define FRCX_HDMI_ON 0x051du
#define FRCX_WAKE_NS INT64_C(5000000000)
#define FRCX_UNPLUG_NS INT64_C(800000000) /* hot plug low after FRCX_HDMI_ON */
/* From switching the receiver of HDMI 5 on to its first answer about a signal.
 * A TV with a PC there took 2.6 and 3.8 s. The size was right a second later,
 * which is not modeled. */
#define FRCX_LOCK_NS INT64_C(2600000000)
#define FRCX_HDMI5_VOLTAGE 0x053fu
#define FRCX_SET_EDID 0x0514u
#define FRCX_GET_EDID 0x0515u
#define FRCX_CALLBACK_MASK 0x0125u
#define FRCX_CALLBACKS 0x0126u
#define FRCX_PIN 0u /* SX7 input that carries the event pulse */
#define FRCX_SIGNAL 1u
#define FRCX_HOTPLUG 5u

/* Reply sizes the stock display library requests. Commands that are not
 * listed expect no reply bytes. */
static const struct {
    uint16_t command, size;
} frcx_replies[] = {
    {0x0104, 1},  /* last command status */
    {0x0105, 1},  /* boot status */
    {FRCX_WATCHDOG, 1},
    {0x0107, 8},  /* version */
    {0x0109, 1},  /* display turned on */
    {0x0111, 1},  /* GPIO level */
    {0x011d, 1},  /* converter temperature */
    {FRCX_DISPLAY_STATUS, 1},
    {0x0124, 6},  /* callback event */
    {FRCX_CALLBACKS, 32},
    {0x01e2, 1},  /* input GPIO mode */
    {FRCX_LATENCY, 2}, /* current latency in ms */
    {0x01f4, 16}, /* temperatures */
    {0x01fa, 3},  /* V-by-One lock */
    {0x01fb, 3},  /* V-by-One recovery reset */
    {0x01fc, 4},  /* flash identifier */
    {0x01fd, 1},  /* boot area */
    {0x0215, 4},  /* motion attributes */
    {0x0315, 4},  /* SPI delay */
    {0x0316, 4},  /* SPI size */
    {0x0318, 1},  /* SPI order */
    {0x031a, 6},  /* SPI current */
    {FRCX_CHECKSUM, 4},
    {0x0415, 4},  /* output window type */
    {FRCX_INPUT, 13},
    {0x0507, 7},  /* input timing */
    {0x0510, 5},  /* HDMI audio mode */
    {0x0511, 1},  /* HDCP status */
    {FRCX_HDMI_STATUS, 10},
    {0x0513, 1},  /* HDMI state */
    {FRCX_GET_EDID, 260},
    {0x0518, 1},  /* video status */
    {FRCX_PLL, 1},
    {0x0536, 1},  /* deskew start */
    {0x0538, 11}, /* deskew settings */
    {0x053c, 5},  /* HDCP receiver key vector */
    {FRCX_HDMI5_VOLTAGE, 1},
    {0x0611, 104}, /* backlight variables */
    {0x0613, 2},  /* blue screen */
    {0x100b, 2},  /* contrast */
    {0x100d, 2},  /* brightness */
    {0x100f, 2},  /* saturation */
    {0x1011, 2},  /* hue */
    {0x1013, 2},  /* sharpness */
    {0x102b, 2},  /* average picture level */
    {0x1032, 1},  /* gamma table valid */
    {0x103c, 1},  /* color table bypass */
    {0x103e, 4},  /* signal format */
    {0x103f, 4},  /* color space */
    {0x1040, 8},  /* color table checksum */
    {0x1102, 97}, /* customer window */
    {0x1104, 65}, /* customer OSD window */
};

/* Commands that write the converter's flash memory, which wears it. */
static inline bool frcx_writes_flash(unsigned command)
{
    return command == FRCX_SAVE || command == FRCX_INPUT_PINS || command == FRCX_PLATFORM ||
           command == FRCX_CHECKSUM_SET || command == 0x0319u || command == 0x0612u;
}

static unsigned frcx_reply_size(unsigned command)
{
    for (unsigned i = 0; i < sizeof(frcx_replies) / sizeof(frcx_replies[0]); i++) {
        if (frcx_replies[i].command == command) {
            return frcx_replies[i].size;
        }
    }
    return 0;
}

#endif
