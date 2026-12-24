/* SPDX-License-Identifier: GPL-2.0-or-later */
/* An HDMI source on the M60-D1 that asks for copy protection (HDCP).
 *
 * A player or console sends no picture before the TV has answered. This is
 * the source's side for HDMI 1 to 4, so that a system which forgets the
 * receiver's setup does not pass here. It holds no key and no cipher, and
 * nothing is encrypted.
 *
 *   1.4  The receiver hardware answers alone, once the display firmware has
 *        loaded its keys (SX7A_RX_INIT) and enabled them (SX7A_RX_CONTROL).
 *        The source asks, waits the 100 ms that the HDCP 1.4 specification
 *        gives the receiver, and looks again every two seconds.
 *   2.2  Firmware answers. The source sends AKE_Init, the first message, and
 *        counts the TV as answering when its firmware has read all of it.
 *        The rest needs the key in the TV's fuses and is not modeled.
 *
 * sx7a_receiver() in lumo-receiver.h calls hdcp_tick() with the locked
 * input, and passes accesses to the message registers. The host selects the
 * kind for each port in SX7A_HDCP and reads the state behind it. It covers
 * the picture while there is no answer (sim/sx7a_hdcp.py). The registers'
 * use comes from the stock display firmware. The retry time is a choice of
 * the model. HDMI 5 has its receiver in the panel converter, whose program
 * is not run, so nothing is asked there. */
#ifndef LUMO_HDCP_H
#define LUMO_HDCP_H

#define HDCP_CONTROL  0x19c0041au /* bit 2: the firmware's service for 2.2 is on */
#define HDCP_LENGTH   0x19c00410u /* of the received message, 10 bits in two bytes */
#define HDCP_DATA     0x19c00416u /* its next byte */
#define HDCP_RECEIVED 0x19c00417u /* bit 0, cleared by writing a one */
#define HDCP_ANSWER_NS INT64_C(100000000)
#define HDCP_READ_NS   INT64_C(1000000000)
#define HDCP_RETRY_NS  INT64_C(2000000000)

enum { HDCP_OFF, HDCP_ASKED, HDCP_ANSWERED, HDCP_FAILED }; /* also in sim/sx7a_hdcp.py */

/* AKE_Init: its number, a random value (fixed here) and the source's
 * capabilities, as in the HDCP 2.2 specification for HDMI. */
static const uint8_t hdcp_init[12] = {2, 0x4c, 0x75, 0x6d, 0x6f, 0x20, 0x54, 0x56, 0x21, 2, 0, 0};

static void hdcp_state(SX7Media *s, unsigned state)
{
    SX7Hdcp *h = &s->capture.hdcp;
    h->state = state;
    h->asked += state == HDCP_ASKED;
    for (unsigned i = 0; i < 4; ++i) {
        sx7_put(s->video, SX7A_HDCP + 4 + 4 * i, 4, i == h->port ? state | h->asked << 8 : 0);
    }
}

static void hdcp_ask(SX7Media *s, int64_t now)
{
    SX7Hdcp *h = &s->capture.hdcp;
    hdcp_state(s, HDCP_ASKED);
    h->due = now + (h->kind == 2 ? HDCP_READ_NS : HDCP_ANSWER_NS);
    h->sent = false;
    h->next = 0;
}

/* The kind is 0 for none, 1 for HDCP 1.4 and 2 for HDCP 2.2. A new lock or
 * selection starts over, as a source does after its hot-plug line dropped. */
static void hdcp_tick(SX7Media *s, uint32_t locked, int64_t now)
{
    SX7Hdcp *h = &s->capture.hdcp;
    unsigned port = (locked >> 16) - 1;
    unsigned kind = locked ? sx7_get(s->video, SX7A_HDCP, 4) >> (8 * port) & 3 : 0;
    if (locked != h->locked || kind != h->kind) {
        h->locked = locked;
        h->kind = kind;
        h->port = port;
        h->asked = 0;
        if (kind) {
            hdcp_ask(s, now);
        } else {
            hdcp_state(s, HDCP_OFF);
        }
    }
    /* A message sent before the service is on is lost, so wait for it. */
    if (kind == 2 && h->state == HDCP_ASKED && !h->sent && (sx7_get(s->registers, HDCP_CONTROL, 1) & 4)) {
        h->sent = true;
        sx7_put(s->registers, HDCP_LENGTH, 1, sizeof(hdcp_init));
        sx7_put(s->registers, HDCP_LENGTH + 1, 1, sx7_get(s->registers, HDCP_LENGTH + 1, 1) & ~3u);
        sx7_put(s->registers, HDCP_RECEIVED, 1, sx7_get(s->registers, HDCP_RECEIVED, 1) | 1);
    }
    if (!kind || now < h->due) {
        return;
    }
    if (kind == 2) {
        if (h->state == HDCP_ASKED) {
            sx7_put(s->registers, HDCP_RECEIVED, 1, sx7_get(s->registers, HDCP_RECEIVED, 1) & ~1u);
            hdcp_state(s, HDCP_FAILED);
            h->due = now + HDCP_RETRY_NS;
        } else if (h->state == HDCP_FAILED) {
            hdcp_ask(s, now);
        }
        return;
    }
    bool ready = (sx7_get(s->registers, SX7A_RX_INIT, 1) & 1) && (sx7_get(s->registers, SX7A_RX_CONTROL, 1) & 0x20);
    if (h->state == HDCP_FAILED && ready) {
        hdcp_ask(s, now);
        return;
    }
    unsigned state = ready ? HDCP_ANSWERED : HDCP_FAILED;
    if (state != h->state) {
        hdcp_state(s, state);
    }
    h->due = now + HDCP_RETRY_NS;
}

/* A byte read by the display firmware. */
static uint32_t hdcp_read(SX7Media *s, unsigned reg, uint32_t value)
{
    SX7Hdcp *h = &s->capture.hdcp;
    if (reg != HDCP_DATA || h->kind != 2 || !h->sent || h->next >= sizeof(hdcp_init)) {
        return value;
    }
    value = hdcp_init[h->next++];
    if (h->next == sizeof(hdcp_init) && h->state == HDCP_ASKED) {
        hdcp_state(s, HDCP_ANSWERED);
    }
    return value;
}

static uint32_t hdcp_write(SX7Media *s, unsigned reg, uint32_t value)
{
    if (reg == HDCP_RECEIVED) {
        return (value & ~1u) | (sx7_get(s->registers, reg, 1) & ~value & 1);
    }
    return value;
}

#endif
