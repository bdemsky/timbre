// SPDX-License-Identifier: GPL-3.0-only
#include "audio_io.h"
#include "digital.h"
#include "first.h"
#include "usb_bus.h"
static bool phase(struct spv_i2c *i, enum wire_phase action, uint32_t command)
{
    const struct spv_bus *b = i->bus;
    uint32_t bit = action == WIRE_STOP ? I2C_STOP_DONE : I2C_BYTE_DONE, status;
    uint64_t start = 0;
    if (i->trace) {
        i->trace->last_command = command;
        if (!spv_time(b, &start))
            return false;
    }
    if (!audio_io_ready(b) || !b->read(b->ctx, STATUS, WORD, &status) ||
        (status & (I2C_STOP_DONE | I2C_BYTE_DONE)) || !b->write(b->ctx, COMMAND, WORD, command))
        return false;
    /* Poll cap guards the host model. It is not a silicon deadline. */
    for (unsigned poll = 0; poll < (i->trace ? 65536u : WIRE_POLLS); ++poll) {
        if (!b->read(b->ctx, STATUS, WORD, &status))
            return false;
        if (i->trace) {
            uint64_t now;
            i->trace->wire_status = status;
            if ((status & (3u ^ bit)) || !spv_time(b, &now))
                return false;
            if (now - start > 1000u * b->ticks_per_us) {
                i->trace->probe_error = PROBE_TIMEOUT;
                return false;
            }
        }
        if (status & bit) {
            bool confirmed = !i->proof || i->proof(b->ctx, action);
            return b->write(b->ctx, STATUS, WORD, bit) && confirmed;
        }
    }
    return false;
}

static bool transaction(void *ctx, uint8_t address, bool read, uint8_t *data, size_t n)
{
    struct spv_i2c *i = ctx;
    if (!i || i->failed || !audio_io_ready(i->bus) || !data ||
        (address != 0x31 && address != 0x33) || (read ? n != 1 : (n != 4 && n != 5)))
        return false;
    i->failed = true;
    uint32_t cmd = (read ? I2C_READ_ADDRESS : I2C_WRITE_ADDRESS) | (2u * address);
    if ((i->proof && !i->proof(i->bus->ctx, WIRE_READY)) || !phase(i, WIRE_ADDRESS, cmd))
        return false;
    uint8_t received = 0;
    if (read) {
        uint32_t word;
        /* Phase acknowledges bit 1 before the word
         * read. Neither the byte nor its freshness proves STOP. */
        if (!phase(i, WIRE_FINAL_NACK, I2C_DATA) ||
            !i->bus->read(i->bus->ctx, I2C_RECEIVE, WORD, &word) ||
            (i->proof && !i->proof(i->bus->ctx, WIRE_VALID)))
            return false;
        received = (uint8_t)word;
    } else {
        for (unsigned j = 0; j < n; ++j) {
            /* Both MAP transactions request auto-increment on this port. */
            uint8_t byte = j == 3 ? 1 : data[j];
            if (!phase(i, WIRE_DATA, I2C_DATA | byte))
                return false;
        }
    }
    if (!phase(i, WIRE_STOP, I2C_STOP))
        return false;
    if (read)
        *data = received;
    i->failed = false;
    return true;
}

bool spv_wire_start(struct spv_digital *digital, const struct spv_wire_plan *plan)
{
    if (!digital || !digital->owner || digital->wire != DIGITAL_COLD || !plan ||
        !plan->pads_owned || !plan->pullups_safe || !plan->converters_powered ||
        plan->reference_hz != 24000000 || !audio_io_ready(&digital->owner->bus))
        return false;
    struct spv_usb *owner = digital->owner;
    digital->wire = DIGITAL_FAILED;
    const struct spv_field function = {15, 4}, drive = {0xc0, 0xc0};
    if (!spv_configure(owner, RESET, (struct spv_field){I2C_GATE, 0}) ||
        !spv_configure(owner, PAD6, function) || !spv_configure(owner, PAD7, function) ||
        !spv_configure(owner, PAD6, drive) || !spv_configure(owner, PAD7, drive) ||
        !spv_domain(owner, I2C_GATE) ||
        !spv_configure(owner, I2C_DIVIDER, (struct spv_field){3, 0}) ||
        !wr(owner, I2C_DIVIDER, WORD, 1) || !wr(owner, I2C_CLOCK, WORD, 0x13c00))
        return false;
    digital->wire = DIGITAL_READY;
    return true;
}

/* Cold-only experiment. Observe completion without fabricating ACK.
 * No external power selection, HP enable, unmute or private registers. */
static bool cold_wait(const struct spv_bus *b, unsigned us)
{
    uint64_t start, now;
    if (!spv_time(b, &start))
        return false;
    for (unsigned i = 0; i < 65536; i++) {
        if (!spv_time(b, &now) || now - start > (us + 500u) * b->ticks_per_us)
            return false;
        if (now - start >= us * b->ticks_per_us)
            return true;
    }
    return false;
}
static bool probe_byte(struct spv_i2c *i, unsigned reg, bool read, uint8_t *value)
{
    uint8_t map[] = {(uint8_t)(reg >> 16), (uint8_t)(reg >> 8), (uint8_t)reg, 1, *value};
    return transaction(i, i->trace->chip, false, map, read ? 4 : 5) &&
           (!read || transaction(i, i->trace->chip, true, value, 1));
}
/* Isolated comparison on the measured board state. Do not touch reset or
 * gate words when already enabled. Never retry or roll back an ambiguous
 * analog-domain write. The caller holds both converters in reset. */
bool spv_xti_field(const struct spv_io *io)
{
    const uint32_t address = DOMAIN_CONTROL + 4;
    const uint32_t original = 0x012d3625u;
    const uint32_t cleared = original & ~0x000f0000u;
    uint32_t value;
    for (unsigned i = 0; i < 2; i++) {
        if (!io->read(io->context, RESET, WORD, &value) || !(value & (1u << 27)) ||
            !io->read(io->context, GATE, WORD, &value) || !(value & (1u << 27)) ||
            !io->read(io->context, PAD0 + 140, WORD, &value) || value != 16 ||
            !spv_boot_controls(io) || !io->read(io->context, address, WORD, &value) ||
            value != original)
            return false;
    }
    if (!io->write(io->context, address, WORD, cleared) || !io->fence(io->context))
        return false;
    for (unsigned i = 0; i < 2; i++)
        if (!io->read(io->context, address, WORD, &value) || value != cleared)
            return false;
    return true;
}
bool spv_probe_muted(struct spv_target *t)
{
    struct timbre_hardware *h = t->binding.experiment;
    if (!h || !t->ring || t->usb.exposed || t->usb.state != USB_COLD || !t->ring->trim.checked)
        return false;
    struct spv_i2c bus = {.bus = &t->usb.bus, .trace = h};
    h->stage = PROBE_CONTROLLER;
    h->probe_error = PROBE_BUS;
    const struct spv_wire_plan wire = {24000000, t->plan->serial.pads_owned, true, true};
    if (!spv_wire_start(&t->ring->digital, &wire))
        return false;
    h->stage = PROBE_RESET;
    if (!wr(&t->usb, PAD0 + 140, WORD, 16) || !cold_wait(bus.bus, 1000))
        return false;
    spv_xti_capture(&t->io, h, XTI_COLD_RESET);
    /* Boot markers. Command writes only, no inferred
     * readback, retry, pad mux change or enabling CPU interrupts. */
    if (!spv_boot_controls(&t->io) ||
        !wr(&t->usb, 0x200020f8, WORD, 0x106) || !bus.bus->fence(bus.bus->ctx) ||
        !wr(&t->usb, 0x20110300, WORD, 1) || !bus.bus->fence(bus.bus->ctx) ||
        !wr(&t->usb, 0x20110310, WORD, 0x400) || !bus.bus->fence(bus.bus->ctx))
        return false;
    /* Accept an inherited cleared word without writing it again. */
    if (!(h->xti.valid & (1u << XTI_COLD_RESET)) ||
        (h->xti.values[XTI_COLD_RESET][4] != 0x01203625u &&
         (h->xti.values[XTI_COLD_RESET][4] != 0x012d3625u || !spv_xti_field(&t->io)))) {
        h->probe_error = FIELD_REJECTED;
        return false;
    }
    if (!wr(&t->usb, PAD0 + 140, WORD, 0x210) || !cold_wait(bus.bus, 2000))
        return false;
    for (unsigned pass = 0; pass < 2; pass++) {
        h->stage = pass ? PROBE_REPEAT : PROBE_IDS;
        for (unsigned j = 0; j < 10; j++) {
            h->chip = j < 5 ? 0x31 : 0x33;
            unsigned k = j % 5;
            uint8_t v = 0;
            if (!probe_byte(&bus, 0x010000 + k + (k >= 3), true, &v))
                return false;
            if (pass && v != h->id[j]) {
                h->probe_error = ID_CHANGED;
                return false;
            }
            h->id[j] = v;
            ++h->samples;
        }
    }
    h->probe_error = ID_FAMILY;
    for (unsigned j = 0; j < 10; j += 5)
        if (h->id[j] != 0x43 || h->id[j + 1] != 0x13 || (h->id[j + 2] & 240) != 16)
            return false;
    h->probe_error = PROBE_BUS;
    static const uint8_t offsets[] = {3, 1, 2};
    for (unsigned pass = 0; pass < 2; pass++) {
        h->stage = pass ? PROBE_READBACK : PROBE_MUTE;
        for (unsigned j = 0; j < 6; j++) {
            h->chip = j < 3 ? 0x31 : 0x33;
            uint8_t expected = j % 3 ? 255 : 0xa3, v = pass ? 0 : expected;
            if (!probe_byte(&bus, 0x090000 + offsets[j % 3], pass != 0, &v))
                return false;
            if (v != expected) {
                h->probe_error = MUTE_MISMATCH;
                return false;
            }
        }
    }
    /* Bound both individual and aggregate polls even with a stalled timebase.
     * OMEL probe_error low five bits count accepted words on failure. */
    static const char message[] = "Open Melody audio ok!\n";
    _Static_assert(sizeof message == 23, "boot TX length");
    unsigned budget = 65536;
    if (!spv_boot_controls(&t->io))
        return false;
    for (unsigned i = 0; i < sizeof message - 1; ++i) {
        unsigned remaining = 8192;
        uint32_t status;
        h->probe_error = (uint8_t)(0x80 + i);
        do {
            if (!remaining || !budget) {
                h->probe_error |= 0x20;
                return false;
            }
            --remaining;
            --budget;
            if (!rd(&t->usb, 0x20040018, WORD, &status))
                return false;
        } while (status & 0x40);
        if (!wr(&t->usb, 0x20040020, WORD, (unsigned)message[i]))
            return false;
    }
    if (!bus.bus->fence(bus.bus->ctx) || !spv_boot_controls(&t->io)) {
        h->probe_error = 0x96;
        return false;
    }
    h->probe_error = NO_PROBE_ERROR;
    h->stage = PROBE_DIGITAL;
    return true;
}
