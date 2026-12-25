// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_DAC_H
#define TIMBRE_DAC_H

#include "timbre/recovery.h"
#include <stddef.h>

/* One bounded, serialized I2C transaction ending in STOP. Address is seven bits.
 * A read uses a separate transaction following the register preamble. */
typedef bool (*timbre_transfer)(void *context, uint8_t address, bool read,
                                uint8_t *data, size_t length);

struct timbre_dac_bus {
    timbre_transfer transfer;
    void *context;
    bool board_verified, power_ready;
    uint32_t us_since_power_ready_and_reset_released;
};

struct timbre_dac_revision {
    uint8_t revision, subrevision;
};

struct timbre_pcm {
    uint32_t rate_hz;
    unsigned bits;
    unsigned attenuation_half_db; /* 0..254, or 255 for digital silence */
};

enum timbre_dac_status {
    DAC_BLOCKED, DAC_INVALID_PCM, DAC_IO, DAC_WRONG_PART, DAC_UNQUALIFIED,
    DAC_PATH_ACTIVE, DAC_READBACK, DAC_IDENTIFIED, DAC_PREPARED_MUTED
};

struct timbre_dac_report {
    struct timbre_dac_revision observed[2]; /* bus order 0x31, 0x33 */
    uint8_t address;
    uint32_t reg;
    unsigned writes_attempted;
};

/* Pass NULL for approved to probe only. Otherwise supply two qualified
 * revision pairs and a PCM format. Never powers up or unmutes either DAC. */
enum timbre_dac_status timbre_dac_prepare(
    timbre_decision decision, const struct timbre_dac_bus *bus,
    const struct timbre_dac_revision approved[2], const struct timbre_pcm *pcm,
    struct timbre_dac_report *report);

#endif
