// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/runtime.h"
#include <string.h>

bool timbre_connect(struct timbre_runtime *r, timbre_decision decision,
                    const struct timbre_board *board, enum timbre_mode mode)
{
    if (!r)
        return false;
    memset(r, 0, sizeof *r);
    if (decision != TIMBRE_NORMAL || !board || !board->qualified ||
        !timbre_identity(&r->identity, mode, board->manufacturer, board->product,
                         board->serial))
        return false;
    r->board = *board;
    r->state = IDLE;
    r->keys.candidate = KEY_CHORD;
    return true;
}

static bool timbre_start_common(struct timbre_runtime *r, enum timbre_route route, unsigned slot,
                  uint32_t rate, unsigned bits, unsigned ticks,
                  const struct timbre_dac_bus *bus,
                  const struct timbre_dac_revision approved[2],
                  const struct timbre_ready *ready)
{
    if (r->state != IDLE || !slot || slot > TIMBRE_SLOTS ||
        (ticks != 1000 && ticks != 8000))
        return false;
    if (route == DUAL_MONO) {
        if (!r->board.channels_known || (!ready && (!bus || !approved)))
            return false;
    } else if (route == ISOLATED_SERIAL) {
        /* Memory-only stereo rendering, with no converter or coax access. */
        if (bus || ready || approved) return false;
        if (r->identity.pid == 0x127) {
            if (ticks!=1000 || (bits!=16 && bits!=24) ||
                (rate!=44100 && rate!=48000 && rate!=88200 && rate!=96000))
                return false;
        } else if (r->identity.pid != 0x126) {
            return false;
        } else
        if (rate<44100 || rate>384000 || ticks!=8000)
            return false;
        if (r->mic && !r->board.mic_bound) return false;
    } else if (route != COAX || !r->board.coax_verified || r->mic) {
        return false;
    }
    const struct timbre_slot *selected = &r->bank.user[slot-1];
    if (!timbre_audio_open(&r->audio, rate, bits, &selected->profile))
        return false;
    if (route == DUAL_MONO) {
        /* The DSP produces 32-bit serial words even
         * when the USB source is packed 16- or 24-bit PCM. */
        const struct timbre_pcm format = { rate, 32, 255 };
        enum timbre_dac_status status;
        if (ready) {
            if (ready->format.rate_hz!=rate || ready->format.bits!=32 ||
                ready->format.attenuation_half_db!=255) return false;
            for (unsigned i=0;i<2;++i)
                if (ready->approved[i].revision!=ready->report.observed[i].revision ||
                    ready->approved[i].subrevision!=ready->report.observed[i].subrevision)
                    return false;
            r->report=ready->report;
            status=ready->status;
        } else {
            status=timbre_dac_prepare(TIMBRE_NORMAL,bus,approved,&format,&r->report);
        }
        if (status!=DAC_PREPARED_MUTED) {
            r->state = AUDIO_ERROR;
            r->mic = false;
            return false;
        }
    }
    r->route = route;
    r->slot = slot;
    r->active_revision = selected->revision;
    r->effective_preamp_db = selected->profile.eq ?
                              selected->profile.preamp_db : 0;
    r->ticks_per_second = ticks;
    r->phase = 0;
    r->state = STREAMING;
    return true;
}

bool timbre_start(struct timbre_runtime *r, enum timbre_route route, unsigned slot,
                  uint32_t rate, unsigned bits, unsigned ticks,
                  const struct timbre_dac_bus *bus,
                  const struct timbre_dac_revision approved[2])
{
    return timbre_start_common(r,route,slot,rate,bits,ticks,bus,approved,NULL);
}

bool timbre_start_prepared(struct timbre_runtime *r, enum timbre_route route, unsigned slot,
                  uint32_t rate, unsigned bits, unsigned ticks,
                  const struct timbre_ready *ready)
{
    if (!ready || route!=DUAL_MONO) return 0;
    return timbre_start_common(r,route,slot,rate,bits,ticks,NULL,NULL,ready);
}

void timbre_stop(struct timbre_runtime *r)
{
    timbre_flush(&r->audio);
    r->route = NO_ROUTE;
    if (r->state == STREAMING)
        r->state = IDLE;
}

void timbre_suspend(struct timbre_runtime *r, bool suspend)
{
    if (suspend && (r->state == STREAMING || r->state == IDLE)) {
        timbre_stop(r);
        r->mic = false;
        r->keys = (struct timbre_keys){ .candidate = KEY_CHORD };
        r->state = SUSPENDED;
    } else if (!suspend && r->state == SUSPENDED) {
        r->state = IDLE;
    }
}

void timbre_disconnect(struct timbre_runtime *r)
{
    memset(r, 0, sizeof *r);
}

bool timbre_play(struct timbre_runtime *r, const uint8_t *packet, size_t n)
{
    return r->state == STREAMING && timbre_enqueue(&r->audio, packet, n);
}

unsigned timbre_tick_frames(struct timbre_runtime *r)
{
    if (r->state != STREAMING)
        return 0;
    r->phase += r->audio.rate;
    unsigned frames = r->phase / r->ticks_per_second;
    r->phase %= r->ticks_per_second;
    return frames;
}

struct timbre_output timbre_next(struct timbre_runtime *r)
{
    struct timbre_output out = {0};
    if (r->state != STREAMING)
        return out;
    struct timbre_frame f = timbre_render(&r->audio);
    if (r->audio.fault) {
        timbre_stop(r);
        r->mic = false;
        r->state = AUDIO_ERROR;
    } else if (r->route == COAX || r->route == ISOLATED_SERIAL) {
        out.digital = f;
    } else if (r->route == DUAL_MONO) {
        unsigned left = r->board.first_is_left ? 0u : 1u;
        out.dac[left] = f.left;
        out.dac[1-left] = f.right;
    }
    return out;
}

bool timbre_mic_enable(struct timbre_runtime *r, bool enable)
{
    if (enable && (!r->board.mic_bound || r->route == COAX ||
                   (r->state != IDLE && r->state != STREAMING)))
        return false;
    r->mic = enable;
    return true;
}

struct timbre_diagnostics timbre_diagnostics(const struct timbre_runtime *r)
{
    const struct timbre_audio *a = &r->audio;
    struct timbre_diagnostics d = {
        .state = r->state, .route = r->route, .mic = r->mic,
        .muted = r->state != STREAMING || a->muted,
        .queued = a->used, .underruns = a->underruns, .overruns = a->overruns,
        .malformed = a->malformed, .clipped = a->clipped
    };
    if (r->state == STREAMING) {
        d.slot = r->slot;
        d.active_revision = r->active_revision;
        d.stored_revision = r->bank.user[r->slot-1].revision;
        d.rate = a->rate;
        d.attenuation = a->attenuation;
        d.preamp_db = r->effective_preamp_db;
        d.eq_bypassed = a->eq_bypassed;
    }
    return d;
}

/* USB 2.0 section 5.12.4.2. The adapter supplies observed sample frames
 * consumed over an integral number of bus frames or microframes. */
uint32_t timbre_feedback_code(uint32_t samples, uint32_t ticks, bool full_speed)
{
    if (!ticks || !samples)
        return 0;
    unsigned bits = full_speed ? 14u : 16u;
    uint32_t limit = full_speed ? 0xffffffu : UINT32_MAX;
    /* One native divide for short windows. For longer ones, extend
     * the integer quotient by exactly the required fractional bits.
     * Comparing r with ticks-r avoids overflow when doubling r. */
    if (samples <= ((UINT32_MAX - ticks/2) >> bits)) {
        uint32_t code = ((samples << bits) + ticks/2) / ticks;
        return code <= limit ? code : 0;
    }
    uint32_t code = samples / ticks;
    if (code > (limit >> bits))
        return 0;
    uint32_t r = samples % ticks;
    for (unsigned i = 0; i < bits; ++i) {
        uint32_t gap = ticks - r;
        code = (code << 1) | (r >= gap);
        r = r >= gap ? r-gap : r+r;
    }
    if (r >= ticks-r)
        return code == limit ? 0 : code+1;
    return code;
}

size_t timbre_feedback(const struct timbre_runtime *r, uint32_t samples, uint32_t ticks,
                       uint8_t out[4])
{
    if (r->state != STREAMING || !ticks || !samples || !out)
        return 0;
    bool full = r->ticks_per_second == 1000;
    unsigned width = full ? 3u : 4u;
    uint32_t rounded = timbre_feedback_code(samples, ticks, full);
    if (!rounded)
        return 0;
    for (unsigned i = 0; i < width; ++i)
        out[i] = (uint8_t)(rounded >> (8*i));
    return width;
}
