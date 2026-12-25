// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_RUNTIME_H
#define TIMBRE_RUNTIME_H
#include "timbre/audio.h"
#include "timbre/controls.h"
#include "timbre/dac.h"

enum timbre_state { OFFLINE, IDLE, STREAMING, SUSPENDED, AUDIO_ERROR };
enum timbre_route { NO_ROUTE, DUAL_MONO, COAX, ISOLATED_SERIAL };
struct timbre_board {
    bool qualified, channels_known, first_is_left, coax_verified, mic_bound;
    const char *manufacturer, *product, *serial;
};
struct timbre_runtime {
    enum timbre_state state;
    enum timbre_route route;
    struct timbre_identity identity;
    struct timbre_board board;
    struct timbre_audio audio;
    struct timbre_bank bank;
    struct timbre_keys keys;
    struct timbre_dac_report report;
    unsigned slot, phase, ticks_per_second;
    uint32_t active_revision;
    float effective_preamp_db;
    bool mic;
};
struct timbre_diagnostics {
    enum timbre_state state;
    enum timbre_route route;
    unsigned slot, queued, attenuation;
    uint32_t active_revision, stored_revision, rate;
    uint32_t underruns, overruns, malformed, clipped;
    float preamp_db;
    bool muted, eq_bypassed, mic;
};
struct timbre_output {
    int32_t dac[2]; /* logical mono samples in bus order */
    struct timbre_frame digital;
};

/* Completed converter worker result, consumed by the serialized owner. */
struct timbre_ready {
    enum timbre_dac_status status;
    struct timbre_dac_report report;
    struct timbre_pcm format;
    struct timbre_dac_revision approved[2];
};

/* All calls serialized. Input and output are PCM, no peripheral access. */
bool timbre_connect(struct timbre_runtime *r, timbre_decision decision,
                    const struct timbre_board *board, enum timbre_mode mode);
bool timbre_start_prepared(struct timbre_runtime *r, enum timbre_route route, unsigned slot,
                  uint32_t rate, unsigned bits, unsigned ticks,
                  const struct timbre_ready *ready);
bool timbre_start(struct timbre_runtime *r, enum timbre_route route, unsigned slot,
                  uint32_t rate, unsigned bits, unsigned ticks_per_second,
                  const struct timbre_dac_bus *bus,
                  const struct timbre_dac_revision approved[2]);
void timbre_stop(struct timbre_runtime *r);
void timbre_suspend(struct timbre_runtime *r, bool suspend);
void timbre_disconnect(struct timbre_runtime *r);
bool timbre_play(struct timbre_runtime *r, const uint8_t *packet, size_t n);
struct timbre_diagnostics timbre_diagnostics(const struct timbre_runtime *r);
uint32_t timbre_feedback_code(uint32_t samples, uint32_t ticks, bool full_speed);
size_t timbre_feedback(const struct timbre_runtime *r, uint32_t samples, uint32_t ticks,
                       uint8_t out[4]);
unsigned timbre_tick_frames(struct timbre_runtime *r);
struct timbre_output timbre_next(struct timbre_runtime *r);
bool timbre_mic_enable(struct timbre_runtime *r, bool enable);
#endif
