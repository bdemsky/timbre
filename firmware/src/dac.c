// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/dac.h"

/* Cirrus Logic CS43131 DS1155F2, sections 4.13.1, 7.1 and 7.5. */
enum {
    ID = 0x010000, REV = 0x010004, RATE = 0x01000b, WIDTH = 0x01000c,
    POWER = 0x020000, VOL_B = 0x090001, VOL_A = 0x090002, PATH = 0x090003
};
static const uint8_t addresses[] = { 0x31, 0x33 };

static bool encode(const struct timbre_pcm *p, uint8_t *rate, uint8_t *width)
{
    static const uint32_t rates[] = {
        32000, 44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000
    };
    if (!p || p->attenuation_half_db > 255)
        return false;
    switch (p->bits) {
    case 32: *width = 0; break;
    case 24: *width = 1; break;
    case 16: *width = 2; break;
    case 8:  *width = 3; break;
    default: return false;
    }
    for (uint8_t i = 0; i < sizeof rates / sizeof rates[0]; ++i) {
        if (p->rate_hz == rates[i]) {
            *rate = i;
            return true;
        }
    }
    return false;
}

static bool access_byte(const struct timbre_dac_bus *b, struct timbre_dac_report *r,
                        uint32_t reg, bool write, uint8_t *value)
{
    /* MAP high to low, 8-bit access, no auto-increment. */
    uint8_t packet[5] = { (uint8_t)(reg >> 16), (uint8_t)(reg >> 8),
                          (uint8_t)reg, 0, 0 };
    r->reg = reg;
    if (write) {
        packet[4] = *value;
        ++r->writes_attempted;
    }
    if (!b->transfer(b->context, r->address, false, packet, write ? 5 : 4))
        return false;
    return write || b->transfer(b->context, r->address, true, value, 1);
}

static enum timbre_dac_status identify(const struct timbre_dac_bus *b,
                                       struct timbre_dac_report *r)
{
    for (unsigned i = 0; i < 2; ++i) {
        r->address = addresses[i];
        uint8_t id[3];
        for (unsigned j = 0; j < 3; ++j)
            if (!access_byte(b, r, ID + j, false, &id[j]))
                return DAC_IO;
        if (id[0] != 0x43 || id[1] != 0x13 || (id[2] & 0xf0) != 0x10)
            return DAC_WRONG_PART;
        if (!access_byte(b, r, REV, false, &r->observed[i].revision) ||
            !access_byte(b, r, REV + 1, false, &r->observed[i].subrevision))
            return DAC_IO;
    }
    return DAC_IDENTIFIED;
}

enum timbre_dac_status timbre_dac_prepare(
    timbre_decision decision, const struct timbre_dac_bus *b,
    const struct timbre_dac_revision approved[2], const struct timbre_pcm *pcm,
    struct timbre_dac_report *r)
{
    if (!r)
        return DAC_BLOCKED;
    *r = (struct timbre_dac_report){0};
    if (decision != TIMBRE_NORMAL || !b || !b->transfer ||
        !b->board_verified || !b->power_ready ||
        b->us_since_power_ready_and_reset_released < 1500)
        return DAC_BLOCKED;
    uint8_t rate = 0, width = 0;
    if (approved && !encode(pcm, &rate, &width))
        return DAC_INVALID_PCM;
    enum timbre_dac_status status = identify(b, r);
    if (status != DAC_IDENTIFIED || !approved)
        return status;

    for (unsigned i = 0; i < 2; ++i) {
        r->address = addresses[i];
        if (r->observed[i].revision != approved[i].revision ||
            r->observed[i].subrevision != approved[i].subrevision)
            return DAC_UNQUALIFIED;
        uint8_t power;
        if (!access_byte(b, r, POWER, false, &power))
            return DAC_IO;
        /* Both serial paths, DSD and headphone drivers must be down. */
        if ((power & 0xf0) != 0xf0)
            return DAC_PATH_ACTIVE;
    }

    /* Finish each step on both parts before proceeding. Keep all paths down. */
    uint8_t volume = (uint8_t)pcm->attenuation_half_db;
    const struct { uint32_t reg; uint8_t mask, value; } steps[] = {
        { PATH, 3, 3 }, { VOL_B, 0xff, volume }, { VOL_A, 0xff, volume },
        { RATE, 0x0f, rate }, { WIDTH, 3, width }
    };
    for (size_t j = 0; j < sizeof steps / sizeof steps[0]; ++j) {
        for (unsigned i = 0; i < 2; ++i) {
            r->address = addresses[i];
            uint32_t reg = steps[j].reg;
            uint8_t old, actual;
            if (!access_byte(b, r, reg, false, &old))
                return DAC_IO;
            uint8_t next = (uint8_t)((old & ~steps[j].mask) | steps[j].value);
            if (next == old)
                continue;
            if (!access_byte(b, r, reg, true, &next) ||
                !access_byte(b, r, reg, false, &actual))
                return DAC_IO;
            if (actual != next)
                return DAC_READBACK;
        }
    }
    return DAC_PREPARED_MUTED;
}
