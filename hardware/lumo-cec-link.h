/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The HDMI-CEC section of SX7Link, the file that the host and the controller
 * share. The host writes which virtual device is at each HDMI socket and what
 * its user asks for. lumo-cec.h, in the controller's process, answers with the
 * state of the devices, counts, and the last messages on the wire.
 *
 * Only the layout is here, valid C and C++, because lumo-link.h also reaches
 * the ARM engine. sim/sx7a_cec.py reads and writes it by offset.
 * tests/sx7a_cec.cpp pins the offsets. All words have the host's byte order. */
#ifndef LUMO_CEC_LINK_H
#define LUMO_CEC_LINK_H

#include <stdint.h>

#define SX7_CEC_SOCKETS 5u
#define SX7_CEC_LOG 16u

/* A device. SX7CecLink.wanted has four bits per socket, HDMI 1 lowest. */
enum { SX7_CEC_NONE, SX7_CEC_PLAYER, SX7_CEC_SOUND_BAR };

/* SX7CecLink.request: bits 0-3 one of these, bits 4-7 the socket from zero,
 * and a count above that, so that the same wish twice is two requests. */
enum { SX7_CEC_PLAY = 1, SX7_CEC_STANDBY = 2 };

enum {
    SX7_CEC_ON = 1,            /* clear in standby */
    SX7_CEC_ACTIVE = 2,        /* the source that the TV was told to show */
    SX7_CEC_SYSTEM_AUDIO = 4,
    SX7_CEC_ARC = 8,           /* the TV reported its return channel started */
    SX7_CEC_MUTED = 16,
};

typedef struct {
    uint8_t kind;
    uint8_t address;           /* logical address, 15 while it has none */
    uint8_t flags;
    uint8_t volume;            /* 0 to 100 */
    uint8_t key, presses;      /* last User Control code and a running count */
    uint16_t physical;         /* 0xffff before the TV raised hot plug */
} SX7CecState;

typedef struct {
    uint64_t at;               /* controller ticks at the end of the message */
    uint8_t bytes[16];
    uint8_t length, accepted, reserved[6];
} SX7CecMessage;

/* What happened on the wire since the controller started. */
typedef struct {
    uint32_t messages;         /* logged, number n in slot n % SX7_CEC_LOG */
    uint32_t polls;            /* headers alone, most of them the TV's */
    uint32_t unanswered;       /* messages that nobody acknowledged */
    uint32_t errors;           /* too short, too long or cut off */
    /* What the virtual devices sent: arbitrations lost, messages sent again,
     * and messages given up. */
    uint32_t lost, retries, failed;
    uint32_t reserved;
} SX7CecCounts;

typedef struct {
    uint32_t wanted, request;  /* the host's */
    uint32_t handled;          /* the last request that was carried out */
    uint32_t begin;            /* equals end in a complete report, first 1 */
    SX7CecState devices[SX7_CEC_SOCKETS];
    SX7CecCounts counts;
    SX7CecMessage log[SX7_CEC_LOG];
    uint32_t reserved, end;
} SX7CecLink;

#endif
