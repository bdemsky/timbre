// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_HEADSET_H
#define TIMBRE_HEADSET_H
#include <stdbool.h>
#include <stdint.h>
#include "timbre/controls.h"

/* Raw bands. headset_key() below assigns them. */
enum inline_band { INLINE_NONE, INLINE_LOW, INLINE_MIDDLE, INLINE_HIGH };
struct headset {
    uint32_t raw, since;
    enum inline_band band;
    bool valid, detected, checking;
};

static inline bool headset_candidate(uint32_t raw)
{
    return raw>=6 && raw<=899;
}

static inline void headset_boot(struct headset *h, bool valid, uint32_t raw)
{
    *h=(struct headset){.valid=valid, .raw=raw, .detected=valid && headset_candidate(raw)};
}

/* Returns a request to reconsider the USB personality. The caller owns
 * disconnect and must inhibit capture immediately on ambiguous input. */
static inline bool headset_sample(struct headset *h, uint32_t ms, bool valid,
                                  uint32_t raw, bool coax)
{
    h->valid=valid;
    h->raw=raw;
    h->band=INLINE_NONE;
    if (h->detected && valid && !coax) {
        if (raw<34) h->band=INLINE_LOW;
        else if (raw>=52 && raw<=118) h->band=INLINE_MIDDLE;
        else if (raw>=120 && raw<=278) h->band=INLINE_HIGH;
    }
    bool change=valid && !coax && (h->detected ? raw>900 : raw>=501 && raw<=899);
    if (!change) h->checking=false;
    else if (!h->checking) {
        h->checking=true;
        h->since=ms;
    } else if (ms-h->since>=500) {
        h->checking=false;
        h->detected=!h->detected;
        return true;
    }
    return false;
}

/* Common four-contact headset wiring: the lowest resistance is the
 * center button, then volume up, then volume down. Call every 10 ms. */
struct headset_keys {
    uint32_t last, since, pressed, tapped;
    uint8_t seen, held, taps;
    bool armed;
};

/* Releasing a button overshoots to 904 for about 10 ms on the test
 * headset, just past the unplug limit. A real unplug stays there. */
enum { HEADSET_BLIP_MS=60 };
static inline bool headset_gone(const struct headset *h, uint32_t ms)
{
    return !h->valid || !h->detected || (h->checking && ms-h->since>=HEADSET_BLIP_MS);
}

/* Report an action only after the reading has returned to a normal
 * headset. Pulling the plug cannot look like a press. Center taps
 * collect for 350 ms: play, next, previous. Holds of 1 s do nothing. */
static inline unsigned headset_key(struct headset_keys *k, const struct headset *h, uint32_t ms)
{
    enum { SETTLE=30, HOLD=1000, TAPS=350, GAP=100, BETWEEN=4 };
    if (headset_gone(h,ms) || ms-k->last>GAP) {
        *k=(struct headset_keys){.last=ms, .since=ms, .seen=BETWEEN};
        return MEDIA_NONE;
    }
    k->last=ms;
    uint8_t now=h->raw>=501 && h->raw<=899 ? INLINE_NONE : h->band ? (uint8_t)h->band : BETWEEN;
    if (now!=k->seen) {
        k->seen=now;
        k->since=ms;
    }
    bool settled=ms-k->since>=SETTLE;
    if (!k->armed) {
        k->armed=settled && now==INLINE_NONE;
        return MEDIA_NONE;
    }
    if (settled && now!=INLINE_NONE && now!=BETWEEN) {
        if (!k->held) {
            k->held=now;
            k->pressed=k->since;
        } else if (k->held!=now) {
            /* Two buttons, or a slow contact. Wait for a full release. */
            k->armed=false;
            k->held=k->taps=0;
        }
    } else if (settled && now==INLINE_NONE && k->held) {
        uint8_t key=k->held;
        k->held=0;
        if (k->since-k->pressed>=HOLD) k->taps=0;
        else if (key!=INLINE_LOW) {
            k->taps=0;
            return key==INLINE_MIDDLE ? MEDIA_UP : MEDIA_DOWN;
        } else {
            k->tapped=ms;
            if (++k->taps==3) {
                k->taps=0;
                return MEDIA_PREVIOUS;
            }
        }
    } else if (k->taps && !k->held && now==INLINE_NONE && ms-k->tapped>=TAPS) {
        unsigned action=k->taps==1 ? MEDIA_PLAY : MEDIA_NEXT;
        k->taps=0;
        return action;
    }
    return MEDIA_NONE;
}
#endif
