/* SPDX-License-Identifier: GPL-2.0-or-later */
/* One participant on the HDMI-CEC wire: start and data bits, end of message,
 * acknowledgement, arbitration, signal-free time, retries and line errors.
 *
 * The wire is open drain and idles high. lumo-cec.h joins what the TV and all
 * participants pull and tells each participant the resulting level. Times are
 * ticks of the controller's clock (SX7A_C52_HZ), never host time. run() must
 * see each edge when it happens and otherwise be called every few tens of
 * microseconds. It returns what has finished. All calls come from the
 * controller's only thread.
 *
 * A participant decodes the wire all the time, also while it sends, so it
 * goes on as a follower when another initiator wins the arbitration. A
 * listener decodes only and never pulls the wire. All participants add to one
 * SX7CecCounts, where only the listener counts what it could not decode.
 *
 * Senders use the nominal times of the CEC specification (HDMI 1.4,
 * supplement 1) and receivers its limits. What the messages mean, and which
 * logical address a participant has, is up to lumo-cec-device.h. */
#ifndef LUMO_CEC_WIRE_H
#define LUMO_CEC_WIRE_H

#include <stdint.h>
#include "lumo-cec-link.h"
#include "lumo-clock.h"

constexpr uint32_t sx7_cec_ticks(uint32_t microseconds)
{
    return (uint32_t)((uint64_t)microseconds * SX7A_C52_HZ / 1000000u);
}

/* Every period runs from one falling edge to the next. */
enum SX7CecTime : uint32_t {
    CEC_START_LOW = sx7_cec_ticks(3700),
    CEC_START_LOW_MIN = sx7_cec_ticks(3500),
    CEC_START_LOW_MAX = sx7_cec_ticks(3900),
    CEC_START = sx7_cec_ticks(4500),
    CEC_START_MIN = sx7_cec_ticks(4300),
    CEC_START_MAX = sx7_cec_ticks(4700),
    CEC_BIT = sx7_cec_ticks(2400),
    CEC_BIT_MIN = sx7_cec_ticks(2050),
    CEC_BIT_MAX = sx7_cec_ticks(2750),
    CEC_ONE_LOW = sx7_cec_ticks(600),
    CEC_ZERO_LOW = sx7_cec_ticks(1500),
    CEC_SAMPLE = sx7_cec_ticks(1050),
    /* A sender's own start bit has to be over by then on the wire too. */
    CEC_START_FREE = sx7_cec_ticks(4100),
    /* A follower reports an impossible bit with 1.4 to 1.6 bit periods. */
    CEC_ERROR_LOW = sx7_cec_ticks(3600),
};

struct SX7CecFrame {
    uint8_t bytes[16];
    uint8_t length;

    unsigned from() const { return bytes[0] >> 4; }
    unsigned to() const { return bytes[0] & 15u; }
    bool broadcast() const { return to() == 15; }
};

class SX7CecWire {
public:
    enum { RECEIVED = 1, SENT = 2, FAILED = 4 };
    enum { UNREGISTERED = 15, QUEUE = 8, RETRIES = 5 };

    uint8_t address = UNREGISTERED;   /* acknowledges what is sent to it */
    /* RECEIVED: a whole message for this participant. A listener gets all
     * messages and polls, also what nobody accepted. Such a message is not
     * complete, because its sender stops at the first refused block. */
    SX7CecFrame received = {};
    bool accepted = false, complete = false;
    SX7CecFrame sent = {};            /* SENT, or FAILED after all retries */

    explicit SX7CecWire(SX7CecCounts *shared, uint64_t now = 0, bool listens = false)
        : counts(shared), listener(listens), edge(now) {}

    bool pulls() const { return pulling; }

    /* A full queue drops the message. */
    bool send(const SX7CecFrame &frame, unsigned again = RETRIES)
    {
        if (queued == QUEUE || !frame.length || frame.length > sizeof(frame.bytes)) {
            return false;
        }
        unsigned slot = (head + queued) % QUEUE;
        queue[slot] = frame;
        tries[slot] = again;
        if (!queued++) {
            left = again;
        }
        return true;
    }

    unsigned run(uint64_t now, bool level)
    {
        bool fell = high && !level, rose = !high && level;
        high = level;
        if (pulling && now >= release) {
            pulling = false;
        }
        unsigned events = receive(now, fell, rose);
        return events | transmit(now);
    }

private:
    enum { EOM = 8, ACK = 9, BITS = 10 };
    enum { IDLE, START, FRAME } state = IDLE;

    SX7CecCounts *counts;
    bool listener;
    bool high = true, pulling = false;
    uint64_t edge, release = 0;       /* last falling edge, end of our pull */

    SX7CecFrame frame = {};
    unsigned bit = 0;
    uint8_t value = 0;
    bool sampled = false, last = false;

    SX7CecFrame queue[QUEUE] = {};
    uint8_t tries[QUEUE] = {};
    unsigned head = 0, queued = 0, left = 0;
    bool sending = false, checked = false, disturbed = false;
    bool own = false, again = false;  /* what the previous frame was to us */
    int position = 0;                 /* -1 is the start bit */
    uint64_t begun = 0;

    void pull(uint64_t until)
    {
        pulling = true;
        release = until;
    }

    unsigned receive(uint64_t now, bool fell, bool rose)
    {
        uint64_t period = now - edge;
        if (fell) {
            edge = now;
        }
        if (state == IDLE) {
            if (rose && period >= CEC_START_LOW_MIN && period <= CEC_START_LOW_MAX) {
                state = START;
            }
        } else if (state == START) {
            if (fell && period >= CEC_START_MIN && period <= CEC_START_MAX) {
                state = FRAME;
                bit = 0;
                sampled = false;
                frame.length = 0;
                if (!sending) {
                    own = again = false;
                }
            } else if (fell || period > CEC_START_MAX) {
                state = IDLE;
            }
        } else if (fell) {
            if (period < CEC_BIT_MIN) {
                line_error(now);
                return 0;
            }
            bit = (bit + 1) % BITS;
            sampled = false;
            if (bit == ACK && !listener && !sending && address != UNREGISTERED &&
                frame.to() == address) {
                pull(now + CEC_ZERO_LOW);
            }
        } else if (!sampled && period >= CEC_SAMPLE) {
            sampled = true;
            return sample();
        } else if (period > CEC_BIT_MAX) {
            broken();                 /* the initiator stopped half-way */
        }
        return 0;
    }

    void broken()
    {
        state = IDLE;
        counts->errors += listener;
    }

    void line_error(uint64_t now)
    {
        broken();
        if (sending) {
            disturbed = true;
        } else if (!listener) {
            pull(now + CEC_ERROR_LOW);
        }
    }

    unsigned sample()
    {
        if (bit < EOM) {
            value = value << 1 | high;
            return 0;
        }
        if (bit == EOM) {
            last = high;
            frame.bytes[frame.length++] = value;
            return 0;
        }
        /* Low accepts a block sent to one device and rejects a broadcast. */
        bool ok = high == frame.broadcast();
        if (ok && !last) {
            if (frame.length == sizeof(frame.bytes)) {
                broken();
            }
            return 0;
        }
        state = IDLE;
        received = frame;
        accepted = ok;
        complete = last;
        bool ours = frame.broadcast() || frame.to() == address;
        return listener || (ok && ours && !sending && frame.length > 1) ? RECEIVED : 0;
    }

    /* End of message is part of the last block. The follower answers ACK. */
    bool one(unsigned at) const
    {
        const SX7CecFrame &f = queue[head];
        unsigned index = at % BITS, byte = at / BITS;
        return index == ACK || (index == EOM ? byte + 1u == f.length
                                             : (f.bytes[byte] >> (7 - index)) & 1);
    }

    void begin(uint64_t at)
    {
        begun = at;
        checked = false;
        pull(at + (position < 0 ? CEC_START_LOW : one(position) ? CEC_ONE_LOW : CEC_ZERO_LOW));
    }

    unsigned transmit(uint64_t now)
    {
        if (!sending) {
            /* Counted from the start of the last bit on the wire: 3 periods
             * to try again, 7 to go on after a message of our own, else 5. */
            uint64_t quiet = CEC_BIT * (again ? 3u : own ? 7u : 5u);
            if (queued && high && now - edge >= quiet) {
                sending = true;
                disturbed = false;
                position = -1;
                begin(now);
            }
            return 0;
        }
        uint64_t elapsed = now - begun;
        if (disturbed) {
            return retry();
        }
        if (position < 0) {
            if (elapsed >= CEC_START) {
                ++position;
                begin(begun + CEC_START);
            } else if (!high && elapsed >= CEC_START_FREE) {
                return retry();       /* somebody else holds the wire */
            }
            return 0;
        }
        if (!checked && elapsed >= CEC_SAMPLE) {
            const SX7CecFrame &f = queue[head];
            checked = true;
            if (position % BITS == ACK) {
                if (high != f.broadcast()) {
                    return retry();
                }
                if (position + 1 == BITS * f.length) {
                    own = true;
                    again = false;
                    return finish(SENT);
                }
            } else if (one(position) && !high) {
                if (position >= 4) {
                    return retry();
                }
                /* Another initiator with a lower address. Follow it. */
                ++counts->lost;
                sending = again = own = false;
                return 0;
            }
        }
        if (elapsed >= CEC_BIT) {
            if (!high && position >= 4) {
                return retry();
            }
            ++position;
            begin(begun + CEC_BIT);
        }
        return 0;
    }

    /* Silence is what a poll for a free address hopes for, so only messages
     * count as sent again or given up. */
    unsigned retry()
    {
        bool message = queue[head].length > 1;
        if (left) {
            --left;
            counts->retries += message;
            sending = pulling = false;
            again = true;
            return 0;
        }
        counts->failed += message;
        again = false;
        return finish(FAILED);
    }

    unsigned finish(unsigned event)
    {
        sending = pulling = false;
        sent = queue[head];
        head = (head + 1) % QUEUE;
        left = --queued ? tries[head] : 0;
        return event;
    }
};

#endif
