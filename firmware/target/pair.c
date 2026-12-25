// SPDX-License-Identifier: GPL-3.0-only
#include <string.h>
#include "pcm_rate.h"
#include "first.h"
#include "usb_bus.h"

/* One command or one completion per pump. All bytes
 * use separate evidence in strict mode. Bench uses DONE plus selected readbacks. */
enum {
    POWER_DAC = 0x020000,
    STATUS_DAC = 0x0f0000,
    STATUS_ASP = 0x0f0001,
    STATUS_DSD = 0x0f0004,
    DSD_VOLUME = 0x070000,
    MUTE_DSD = 0x070002,
    MUTE_DAC = 0x090003,
    KEY_DAC = 0x010010,
    READ_BYTE = 256,
    CLEAR_MASK = 512,
    SET_MASK = 1024
};
struct request {
    unsigned reg, value;
};
/* DS1155F2 4.7.2.1, table 4-5 and example 5-8. Keep RCO through
 * configuration. Clear old sticky events before unmasking and starting. */
static const struct request clock_setup[] = {
    {0x010006, 2}, {0x020052, 4},    {0x0f0010, 0xe7},        {POWER_DAC, 0xf2}, {0x040002, 3},
    {0x030008, 8}, {0x030002, 0},    {0x030003, 0},           {0x030004, 0},     {0x030005, 0x40},
    {0x03001b, 1}, {0x03000a, 0x83}, {STATUS_DAC, READ_BYTE}, {0x0f0010, 0xe1},  {0x030001, 1}};
/* Only compare defined bits. Zero entries are not read back here. */
static const uint8_t clock_mask[] = {7, 0, 0, 255, 3, 255, 255, 255, 255, 255, 2, 255, 0, 255, 1};
_Static_assert(sizeof clock_mask == sizeof clock_setup / sizeof clock_setup[0], "PLL readbacks");
static unsigned clock_slot(unsigned index)
{
    return index < 1 ? 0 : index < 12 ? index - 2 : index - 3;
}
static const struct request interface_setup[] = {{0x0f0011, 7},
                                                 {MUTE_DAC, 0xa3},
                                                 {0x01000b, 2},
                                                 {0x01000c, 0},
                                                 {0x040010, 1},
                                                 {0x040011, 0},
                                                 {0x040012, 8},
                                                 {0x040013, 0},
                                                 {0x040014, 31},
                                                 {0x040015, 0},
                                                 {0x040016, 63},
                                                 {0x040017, 0},
                                                 {0x040018, 12},
                                                 {0x040019, 10},
                                                 {0x050000, 0},
                                                 {0x050001, 0},
                                                 {0x05000a, 7},
                                                 {0x05000b, 15},
                                                 {0x090000, CLEAR_MASK | 224},
                                                 {0x090004, 0}};
static const struct request bracket[] = {
    {KEY_DAC, 0x99}, {0x080032, 32}, {POWER_DAC, CLEAR_MASK | 64}};
static const struct request restore[] = {{0x080032, 0}, {KEY_DAC, 0}};
static const struct request stop[] = {
    {KEY_DAC, 0x99}, {0x080046, 0x21}, {MUTE_DAC, SET_MASK | 3},
    /* DS1155F2 7.6.2. One destructive sample before the mute dwell
     * and one after it. Neither reading substitutes for PDN_DONE. */
    {STATUS_ASP, READ_BYTE},
};
static const struct request hp_down[] = {
    {STATUS_ASP, READ_BYTE},
    {0x0f0010, CLEAR_MASK | 1}, {STATUS_DAC, READ_BYTE}, {POWER_DAC, SET_MASK | 16}};
static const struct request asp_down[] = {
    {POWER_DAC, SET_MASK | 64}, {MUTE_DAC, CLEAR_MASK | 3}, {0x080046, 32}, {KEY_DAC, 0}};

/* Indices refer to the canonical DS1155F2 configuration and readback
 * masks. The power-last comparison is diagnostic only. The last status
 * read drains the interval between unmasking and the power request. */
/* Deliberately absent from ordinary RV32 builds and the XTI menu. */
static bool audition(const struct spv_pair *p)
{
#ifndef __riscv
    if (!p->audition)
        return false;
#else
    (void)p;
    return false;
#endif
    return p->bench_audio && !p->experiment;
}
static bool late_status(const struct spv_pair *p)
{
    return p->bench_audio;
}
static bool pll_only(const struct spv_pair *p)
{
#ifdef __riscv
    (void)p;
    return false;
#else
    return audition(p) && p->pll_only;
#endif
}
/* Page 40 fields retain their original register positions. */
static unsigned probe_slot(unsigned index)
{
    return index == 16 ? 5 : index == 22 ? 6 : index - 17;
}
/* Revisit all masked fields after both filter/status pairs. */
static const uint8_t deferred[] = {3, 4, 9, 6, 7, 8, 10, 5, 11, 13, 14};
enum { POST_FILTER = 17, FIRST_ID = 18, DIRECT_CHECK = 23, VERIFY = 24 };
static unsigned clock_request(struct spv_pair *p, struct request *q)
{
    static const uint8_t late[] = {0, 1, 2, 4, 5, 6, 7, 8, 9, 10, 11, 12, 14, 12, 13, 12, 3};
    static const uint8_t order[] = {0, 1, 2, 3, 4, 9, 6, 7, 8, 10, 5, 11, 12, 13, 14};
    unsigned i = p->index, n = sizeof(clock_mask);
    if (p->follow.quiet_us) {
        static const unsigned regs[] = {0x010000, 0x010001, 0x010002, 0x010004,
                                        0x010005, 0x090000, 0x010006};
        if (i >= sizeof(order)) {
            if (i >= VERIFY) {
                if (i - VERIFY >= sizeof deferred)
                    return 0;
                p->clock_index = deferred[i - VERIFY];
                *q = (struct request){clock_setup[p->clock_index].reg, READ_BYTE};
                return VERIFY + sizeof deferred;
            }
            if (i == POST_FILTER) {
                *q = (struct request){STATUS_DAC, READ_BYTE};
                return VERIFY;
            }
            if (i >= FIRST_ID) {
                *q = (struct request){regs[probe_slot(i - 1)], READ_BYTE};
                return VERIFY;
            }
            if (i == 15)
                *q = (struct request){0x01000b, 2};
            else
                *q = (struct request){regs[probe_slot(i)], READ_BYTE};
            return 23;
        }
        /* Stop after the same-chip probe. No automatic immediate readback. */
        i = order[(i + 1) % sizeof(order)];
        /* E1 before the single pre-START status read. */
        if (i == 12 || i == 13)
            i ^= 1u;
        p->clock_index = i;
        *q = clock_setup[i];
        if (!i)
            q->value = 0;
        return p->follow.quiet_us == 150 ? 16 : 22;
    }
    if (audition(p)) {
        /* Preserve reset RCO and divider order, direct MCLK after START. */
        i = order[(i + 1) % sizeof(order)];
        if (pll_only(p))
            --n; /* Skip the failed direct source transfer. */
    } else if (p->experiment == CLOCK_POWER_LAST) {
        i = late[i];
        n = sizeof(late);
    } else if (p->experiment == CLOCK_DIV_ORDER)
        i = order[i];
    else if (p->experiment == CLOCK_KEEP_RCO) {
        ++i;
        --n;
    }
    p->clock_index = i;
    *q = clock_setup[i];
    if (audition(p) && !i)
        q->value = 0;
    return n;
}
enum { CHECK_IDS, READ_DEFAULTS, WRITE_QUIET };
#ifdef __riscv
/* Startup and shutdown I2C tables are never used in steady playback. */
__attribute__((noinline, section(".text.converter_setup")))
#endif
static unsigned request(struct spv_pair *p, struct request *q)
{
    unsigned i = p->index;
#define TABLE(x)                                                                                   \
    do {                                                                                           \
        *q = x[i];                                                                                 \
        return sizeof(x) / sizeof(x[0]);                                                           \
    } while (0)
    switch (p->phase) {
    case IDENTIFY:
    case CONFIRM_ID:
        if (p->reset_step == READ_DEFAULTS) {
            static const unsigned regs[] = {0x010006, POWER_DAC, 0x030001,
                                            MUTE_DAC, 0x090001,  0x090002};
            *q = (struct request){regs[i], READ_BYTE};
            return 6;
        }
        if (p->reset_step == WRITE_QUIET) {
            static const struct request quiet[] = {
                {MUTE_DAC, 0xa3}, {0x090001, 255}, {0x090002, 255}};
            TABLE(quiet);
        }
        *q = (struct request){0x010000 + i + (i >= 3), READ_BYTE};
        return 5;
    case PLL_SETUP:
        return clock_request(p, q);
    case PLL_EVENT:
    case PDN_EVENT:
        *q = (struct request){STATUS_DAC, READ_BYTE};
        break;
    case PLL_SELECT:
        *q = (struct request){0x010006, i ? READ_BYTE : 1};
        return 2;
        *q = (struct request){0x010006, 1};
        break;
    case INTERFACE_SETUP:
        *q = interface_setup[i];
        if (p->dsd) {
            /* 24-bit words in the same 32-bit slots, see ROUTE. */
            if (q->reg == 0x01000c) q->value = 1;
        }
        return sizeof interface_setup / sizeof *interface_setup;
    case ATTENUATE:
    case LEVEL:
        if (p->dsd && p->phase == LEVEL && i < 2) {
            /* PCM stays at its lowest level. dsd_service sets the volume. */
            *q = (struct request){DSD_VOLUME + i, 255};
            return 3;
        }
        if (p->phase == LEVEL && late_status(p)) {
            if (i == 2)
                *q = (struct request){STATUS_DAC, READ_BYTE};
            else
                *q = (struct request){0x090001 + i, SPV_FIXED_LOSS};
            return 3;
        }
        *q = (struct request){0x090001 + i, p->phase == LEVEL ? SPV_FIXED_LOSS : 255u};
        return 2;
    case ROUTE:
        *q = (struct request){0x05000a + i, (p->chip ? 15u : 7u) - p->dsd};
        return 2;
    case SUPPLY:
        *q = (struct request){0x0b0000, p->binding.class_ab ? 7u : 31u};
        break;
    case RANGE:
        *q = i ? (struct request){0x0f0010, 17}
               : (struct request){0x080000, p->binding.boosted ? 49u : 16u};
        return 2;
    case CALIBRATE: {
        if (p->dsd) {
            /* The second output runs inverted, as the mono coefficients do
             * for PCM. DS1155F2 7.4 and examples 5-11 and 5-12, with DSD0 dB 3 dB below PCM full
             * scale. The converter must clock its own DSD
             * processor. The interface stays off, so no pin toggles. */
            const struct request dsd[] = {
                {DSD_VOLUME, 255}, {DSD_VOLUME + 1, 255}, {MUTE_DSD, 0xa3}, {0x070003, 4},
                {0x070005, 0}, {0x070006, 0x44}, {0x070004, p->pcm.hz > 176400 ? 0x56u : 0x52u},
                {0x0f0014, 0}, {STATUS_DAC, READ_BYTE}};
            TABLE(dsd);
        }
        if (late_status(p) && i == 24) {
            *q = (struct request){STATUS_DAC, READ_BYTE};
            return 25;
        }
        static const uint8_t trim[4][6] = {{47, 180, 37, 128, 85, 250},
                                           {47, 180, 37, 128, 78, 253},
                                           {47, 180, 37, 128, 124, 253},
                                           {47, 180, 37, 128, 82, 254}};
        unsigned j = i % 6;
        *q = (struct request){0x180009 + 16 * (i / 6) + j + (j >= 4 ? 2u : 0u), trim[i / 6][j]};
        return late_status(p) ? 25 : 24;
    }
    case BRACKET:
        /* Reuse the already-open per-chip key window
         * after verified interface power and before either HP is started.
         * RESTORE_KEY or the interrupted-bracket stop path closes it. */
        if (p->dre_experiment) {
            const unsigned n = sizeof bracket / sizeof bracket[0];
            if (i < n)
                *q = bracket[i];
            else if (i == n)
                *q = (struct request){0x0c0001, p->dre_on ? 1u : 0u};
            else
                *q = (struct request){0x0c0056, 0x2f};
            return n + (p->dre_on ? 2u : 1u);
        }
        TABLE(bracket);
    case HP_ON:
        *q = (struct request){POWER_DAC, CLEAR_MASK | 16};
        break;
    case RESTORE_KEY:
        TABLE(restore);
    case UNMUTE:
        *q = (struct request){MUTE_DAC, CLEAR_MASK | 3};
        break;
    case STOP_MUTE:
        if (!i && (p->keys & (1u << p->chip))) {
            /* Interrupted startup bracket. Restore the temporary value
             * inside the existing key window instead of nesting keys. */
            *q = (struct request){0x080032, 0};
            return 3;
        }
        TABLE(stop);
    case HP_DOWN:
        TABLE(hp_down);
    case ASP_DOWN:
        TABLE(asp_down);
    case INTERNAL_OFF:
        *q = (struct request){0x0b0000, CLEAR_MASK | 3};
        break;
    default:
        return 0;
    }
    return 1;
#undef TABLE
}
bool spv_pair_pad(struct spv_target *t, unsigned n, bool high)
{
    unsigned reg = PAD0 + 4 * n, v = high ? 0x210u : 16u;
    if (!wr(&t->usb, reg, WORD, v) || (n == 5 && !wr(&t->usb, reg, WORD, v | 192)))
        return false;
    if (t->pair->bench_audio && n < 32) {
        uint32_t word;
        if (!rd(&t->usb, reg, WORD, &word) || word != (n == 5 ? v | 192 : v))
            return false;
        unsigned mask = 1u << n;
        t->pair->high_pads = (t->pair->high_pads & ~mask) | (high ? mask : 0);
    }
    return true;
}
static void publish(struct spv_target *t)
{
    struct spv_pair *p = t->pair;
    struct timbre_health *h = &t->usb.app.health;
    if (p->phase!=PLAYING || !p->released || p->fault || p->shutdown!=SHUT_NONE)
        t->usb.editor.converter_running=false;
    h->pair_phase = (uint8_t)p->phase;
    h->pair_fault = (uint8_t)p->fault;
    h->pair_addr = (uint8_t)p->addr;
    h->pair_last = (uint8_t)p->last_addr;
    h->pair_reg = p->last_reg;
    h->pair_count = (uint16_t)p->confirmed;
    t->usb.app.pair_quiet = !p->released;
    if (p->bench_audio) {
        struct timbre_hardware *hw = t->binding.experiment;
        hw->phase = (uint8_t)p->phase;
        hw->pair_fault = (uint8_t)p->fault;
        hw->shutdown = (uint8_t)p->shutdown;
        hw->release = p->released;
        hw->loss = t->usb.app.usb.live.loss;
        hw->high_pads = p->high_pads;
    }
}
static bool gate_off(struct spv_target *t)
{
    struct spv_pair *p = t->pair;
    p->released = false;
    t->usb.app.pair_quiet = true;
    t->usb.app.pipe.dop_ready = false;
    bool ok = p->bench_audio || (p->binding.inhibit && p->binding.inhibit(p->binding.ctx, true));
    /* Attempt both even on a one-sided failure. */
    if (!spv_pair_pad(t, 5, false))
        ok = false;
    if (!spv_pair_pad(t, 14, false))
        ok = false;
    return ok;
}
#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
static void cancel_start(struct spv_target *t, uint32_t now)
{
    struct spv_pair *p = t->pair;
    /* Never clear the sample buffer synchronously on the audio path.
     * Only the recorded prefix on each chip is visible to OMEL.
     * Without a reader nothing was written since the last silence. */
    if (t->ring->digital.dma != DMA_FREE)
        t->ring->quiet_published = t->ring->quiet_consumed = 0;
    p->pdn_seen = p->pdn_low = p->rail_step = 0;
    p->stop.asp_us = 0;
    p->stop.asp_valid = 0;
    p->stop.start = now;
    p->stop.blocks = t->ring->blocks;
    p->stop.cause = p->fault ? (uint8_t)p->fault : t->draining_download ? 0xfe : 0xff;
    p->stop.terminal = p->stop.phase = p->stop.chip = p->stop.overflow = 0;
    p->stop.elapsed = 0;
    for (unsigned i = 0; i < 2; ++i) {
        p->stop.power[i] = p->stop.mask[i] = p->stop.last[i] = p->stop.stale[i] = 0;
        p->stop.count[i] = 0;
        p->stop.asp[i][0] = p->stop.asp[i][1] = 0;
        p->stop.old_power[i] = p->stop.mute[i] = 0;
        p->stop.rail_us[i] = p->stop.request_us[i] = p->stop.first_us[i] = p->stop.done_us[i] = 0;
    }
    p->shutdown = SHUT_RUNNING;
    p->stop_started = now;
    p->silent_since = t->ring->blocks;
    p->cancelling = true;
}
void spv_pair_abort(struct spv_target *t, enum pair_fault fault)
{
    spv_pair_abort_reason(t, fault, AUDIO_PAIR);
}
void spv_pair_abort_reason(struct spv_target *t, enum pair_fault fault, enum audio_fault reason)
{
    struct spv_pair *p = t->pair;
    if (!p || p->fault)
        return;
    p->fault = fault;
    bool gated = gate_off(t);
    if (!gated)
        p->fault = OUTPUT_FAULT;
    /* Only resume a known transaction boundary. A failed shutdown
     * transaction, ambiguous STOP or failed timebase must not be retried. */
    if (!gated || fault == BUS_FAULT || fault == NO_RESPONSE || fault == UNSAFE ||
        (fault == AMBIGUOUS && (p->active || p->shutdown == SHUT_RUNNING)) ||
        (fault == EVENT_TIMEOUT && !(p->phase == PLL_EVENT && !p->pending && !p->active &&
                                     !p->supplies && !p->keys && !p->hp && !p->high_pads)) ||
        !t->binding.ticks_per_us)
        p->shutdown = SHUT_INCOMPLETE;
    else if (p->shutdown == SHUT_NONE)
        cancel_start(t, t->pump_us);
    publish(t);
    app_serial_fault(&t->usb.app, reason);
}
static bool faulted(struct spv_target *t, enum pair_fault fault)
{
    struct spv_pair *p = t->pair;
    if (p->shutdown == SHUT_RUNNING) {
        p->stop.terminal = (uint8_t)fault;
        p->stop.phase = (uint8_t)p->phase;
        p->stop.chip = (uint8_t)p->addr;
        p->stop.elapsed = t->pump_us - p->stop.start;
        p->shutdown = SHUT_INCOMPLETE;
    }
    if (t->pair->fault)
        t->pair->shutdown = SHUT_INCOMPLETE;
    else
        spv_pair_abort(t, fault);
    return false;
}

#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool open_ports(struct spv_target *t)
{
    struct spv_serial_plan serial = t->plan->serial;
    serial.source_hz = t->pair->pcm.source_hz;
    return spv_serial_start_rate(&t->ring->digital, &serial, t->pair->pcm.hz) && spv_asp1_internal(&t->usb, spv_asp1_clock(t->pair));
}
/* Enable only the two observed domains. Keep the timer controls stopped and leave UART pins untouched. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool gate_comparison(struct spv_target *t, struct timbre_hardware *hw)
{
    const unsigned mask = TIMER_GATE | (1u << 9);
    static const unsigned regs[] = {GATE,         RESET,         SYSTEM_PLL,    AUDIO_TRIM,
                                    TIMER_SELECT, TIMER_SELECT1, TIMER_CONTROL, TIMER_CONTROL1,
                                    0x20120084,   0x2012009c,    0x201200a4,    0x201200a8};
    struct spv_usb *u = &t->usb;
    if (!hw || !hw->gate_probe || hw->gates_valid || t->ring->digital.dma != DMA_FREE ||
        t->ring->blocks)
        return false;
    if (!u->gpio_owned || t->pair->high_pads != (1u << 14) ||
        !u->bus.known(u->bus.ctx, OUTPUT_POLICY_OK))
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t check;
        if (!rd(u, regs[i], WORD, &hw->gates[i]) || !rd(u, regs[i], WORD, &check) ||
            hw->gates[i] != check)
            return false;
    }
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t check, value = hw->gates[i] | mask;
        if (!rd(u, regs[i], WORD, &check) || check != hw->gates[i] ||
            (check != value && !wr(u, regs[i], WORD, value)) || !rd(u, regs[i], WORD, &check) ||
            check != value)
            return false;
    }
    for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; ++i)
        if (!rd(u, regs[i], WORD, &hw->gates[2 + i]))
            return false;
    if (hw->gates[2] != (hw->gates[0] | mask) || hw->gates[3] != (hw->gates[1] | mask))
        return false;
    hw->gates_valid = true;
    /* Preserve the original selector readings
     * in pages 42/43. Change only stopped, exclusively owned calibration
     * timers. Do not arm either channel or enable interrupt delivery. */
    if (!t->plan || !t->plan->clock.timers_exclusive || hw->gates[6] != 5 ||
        hw->gates[7] != 11 || hw->gates[8] || hw->gates[9])
        return false;
    for (unsigned i = 0; i < 2; ++i) {
        const unsigned reg = i ? TIMER_SELECT : TIMER_SELECT1;
        const unsigned next = i ? 1 : 13;
        uint32_t check;
        if (!wr(u, reg, WORD, next) || !u->bus.fence(u->bus.ctx) ||
            !rd(u, reg, WORD, &check) || check != next)
            return false;
    }
    if (hw->stage != PROBE_DIGITAL || !t->plan ||
        !open_ports(t))
        return false;
    return true;
}

/* Same pump timestamps as F2 and START. No extra timer or converter reads. */
static void stamp(struct timbre_hardware *h, unsigned index, uint32_t now)
{
    if (h->history_count == index && index < 7) {
        h->reset_history[index] = now;
        ++h->history_count;
    }
}

/* Separate from START snapshots. After both filter observations only. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static void analog_after_filter(struct spv_usb *u, struct timbre_hardware *h)
{
    static const unsigned words[] = {0x20120088, 0x2012008c, 0x20120090, 0x20120094, 0x201200a0};
    uint32_t gate, reset, domain;
    if (h->analog_state || h->start_valid != 3)
        return;
    h->analog_state = 1;
    const unsigned needed = (1u << 27) | (1u << 23);
    if (!rd(u, GATE, WORD, &gate) || !rd(u, RESET, WORD, &reset) ||
        (gate & reset & needed) != needed || !rd(u, DOMAIN_CONTROL, WORD, &domain) ||
        !(domain & 4096) || h->start_domains[1][3] != 9)
        return;
    for (unsigned i = 0; i < 5; ++i)
        if (!rd(u, words[i], WORD, &h->analog_sample[i]))
            return;
    h->analog_state = 2;
}

/* Snapshot once before the START write. No retries or reads of adjacent holes. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static void start_domains(struct spv_usb *u, struct timbre_hardware *h, unsigned chip)
{
    static const unsigned regs[] = {TIMER_SELECT, TIMER_SELECT1, 0x20120084, 0x2012009c,
                                    0x201200a4, 0x201200a8, AUDIO_TRIM};
    if (chip >= 2 || !h->start_probe || !h->gates_valid)
        return;
    uint8_t bit = (uint8_t)(1u << chip);
    if (h->start_attempted & bit)
        return;
    h->start_attempted |= bit;
    for (unsigned i = 0; i < 7; ++i)
        if (!rd(u, regs[i], WORD, &h->start_domains[chip][i]))
            return;
    h->start_valid |= bit;
}

static unsigned command(const struct spv_pair *p)
{
    switch (p->byte) {
    case 0:
        return I2C_WRITE_ADDRESS | 2 * p->addr;
    case 1:
        return I2C_DATA | (p->reg >> 16);
    case 2:
        return I2C_DATA | ((p->reg >> 8) & 255);
    case 3:
        return I2C_DATA | (p->reg & 255);
    case 4:
        return I2C_DATA | 1;
    case 5:
        return p->reading ? I2C_STOP : I2C_DATA | p->value;
    case 6:
        return p->reading ? I2C_READ_ADDRESS | 2 * p->addr : I2C_STOP;
    case 7:
        return I2C_DATA;
    default:
        return I2C_STOP;
    }
}
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool tick(struct spv_target *t, uint32_t now)
{
    struct spv_pair *p = t->pair;
    if (p->settling) {
        if (now - p->issued < (pll_only(p) ? 1000u : 150u))
            return true;
        p->settling = false;
    }
    unsigned cmd = command(p), done = cmd == I2C_STOP ? 1u : 2u;
    uint32_t s;
    if (!rd(&t->usb, STATUS, WORD, &s))
        return faulted(t, BUS_FAULT);
    if (!p->pending) {
        if ((s & 3) || !wr(&t->usb, COMMAND, WORD, cmd))
            return faulted(t, BUS_FAULT);
        p->issued = now;
        p->pending = true;
        return true;
    }
    if (now - p->issued > 1000)
        return faulted(t, NO_RESPONSE);
    if (!(s & 3))
        return true;
    if ((s & 3) != done || !wr(&t->usb, STATUS, WORD, done))
        return faulted(t, BUS_FAULT);
    if (!p->bench_audio &&
        (!p->binding.confirmed ||
         !p->binding.confirmed(p->binding.ctx, p->addr, p->reg, p->reading, cmd)))
        return faulted(t, AMBIGUOUS);
    if (p->byte == 7) {
        if (!rd(&t->usb, I2C_RECEIVE, WORD, &s))
            return faulted(t, BUS_FAULT);
        p->result = s & 255;
    }
    p->pending = false;
    if (++p->byte < (p->reading ? 9u : 7u))
        return true;
    p->last_reg = p->reg;
    p->last_addr = p->addr;
    ++p->confirmed;
    if (!p->reading && p->phase == HP_DOWN && p->reg == POWER_DAC)
        p->stop.request_us[p->chip] = now - p->stop.start;
    if (p->reading && p->shutdown == SHUT_RUNNING && p->chip < 2) {
        struct stop_record *r = &p->stop;
        unsigned c = p->chip;
        if (p->reg == STATUS_ASP) {
            unsigned stage = p->phase == HP_DOWN ? 1u : 0u;
            r->asp[c][stage] = (uint8_t)p->result;
            r->asp_valid |= (uint8_t)(1u << (c * 2 + stage));
        }
        if ((p->reg == MUTE_DAC || p->reg == MUTE_DSD) && p->checking && p->phase == STOP_MUTE)
            r->mute[c] = (uint8_t)p->result;
        if (p->reg == POWER_DAC) {
            if (p->phase == HP_DOWN && !p->checking)
                r->old_power[c] = (uint8_t)p->result;
            r->power[c] = (uint8_t)p->result;
        }
        if (p->reg == 0x0f0010)
            r->mask[c] = (uint8_t)p->result;
        if (p->reg == STATUS_DAC) {
            if (p->phase == HP_DOWN) {
                r->stale[c] = (uint8_t)p->result;
                if (!(p->result & 1))
                    p->pdn_low |= (uint8_t)(1u << c);
            }
            if (p->phase == PDN_EVENT && !r->first_us[c])
                r->first_us[c] = now - r->start;
            r->last[c] = (uint8_t)p->result;
            if (r->count[c] < sizeof r->samples[c])
                r->samples[c][r->count[c]++] = (uint8_t)p->result;
            else
                r->overflow |= (uint8_t)(1u << c);
        }
    }
    if (!p->reading) {
        if (audition(p) && p->reg == 0x010006) {
            p->settling = true;
            p->issued = now;
        }
        if (p->phase == PLL_SETUP && p->reg == 0x030001 && p->bench_audio) {
            struct xti_record *x = &t->binding.experiment->xti;
            if (x->mode) {
                x->start_us[p->chip] = now;
                x->started |= (uint8_t)(1u << p->chip);
            }
        }
        if (p->phase == PLL_SETUP && p->reg == POWER_DAC && p->experiment) {
            struct xti_record *x = &t->binding.experiment->xti;
            x->power_us[p->chip] = now;
            x->powered |= (uint8_t)(1u << p->chip);
        }
        unsigned bit = 1u << p->chip;
        if (p->reg == KEY_DAC)
            p->keys = p->value ? p->keys | bit : p->keys & ~bit;
        if (p->reg == POWER_DAC && !(p->value & 16))
            p->hp |= bit;
        if (p->reg == 0x0b0000 && (p->value & 3))
            p->supplies |= bit;
    }
    /* Do not treat controller completion as a slave ACK. Verify
     * readable steady-state settings, never repeat event reads. */
    if (p->checking) {
        /* A complete STOP with a mismatched value allows a bounded
         * teardown, unlike an uncertain bus transaction. */
        p->checking = p->active = false;
        unsigned mask = 255;
        if (p->phase == PLL_SETUP) {
            mask = clock_mask[p->clock_index];
            t->binding.experiment->clock_probe[p->chip][clock_slot(p->clock_index)] =
                (uint8_t)p->result;
        }
        if (audition(p) && p->phase == PLL_SELECT) {
            mask = 7;
            t->binding.experiment->audition_log[3 + p->chip] = (uint8_t)p->result;
        }
        if ((p->result ^ p->value) & mask)
            return faulted(t, AMBIGUOUS);
    } else if ((p->bench_audio || (p->phase == CONFIRM_ID && p->reset_step == WRITE_QUIET)) &&
               !p->reading &&
               p->phase != PLL_SETUP &&
               !(p->follow.quiet_us && p->reg == 0x010006) &&
               !(p->phase == PLL_SETUP && p->index == 15 && p->reg == 0x01000b) &&
               ((p->phase == PLL_SETUP && clock_mask[p->clock_index]) ||
                (audition(p) && p->phase == PLL_SELECT) || p->reg == POWER_DAC ||
                (p->phase == HP_DOWN && p->reg == 0x0f0010) ||
                (p->phase == INTERFACE_SETUP && p->reg == 0x090000) ||
                p->reg == MUTE_DAC || p->reg == 0x090001 || p->reg == 0x090002 ||
                p->reg == 0x0b0000 || p->reg == 0x080000 || p->reg == 0x05000a ||
                p->reg == 0x05000b || (p->reg & ~7u) == DSD_VOLUME)) {
        p->byte = 0;
        p->checking = p->reading = true;
    } else if (p->cancelling && p->reading) {
        p->active = false;
    } else if (p->reading && p->modify) {
        unsigned mask = p->value & 255;
        p->value = (p->value & SET_MASK) ? p->result | mask : p->result & ~mask;
        if (p->reg==0x090000 && p->phase==INTERFACE_SETUP) {
            static const uint8_t bits[] = {0,0x40,0x80,0xc0,0x20};
            if (p->result==255 || p->filter>=sizeof bits)
                return faulted(t, AMBIGUOUS);
            p->value |= bits[p->filter];
        }
        p->byte = 0;
        p->reading = false;
    } else
        p->active = false;
    return true;
}

/* Timestamp on the *next* pass, after the later STOP, so that the
 * service time of the command can never shorten a minimum wait. */
static void advance(struct spv_pair *p, enum pair_phase next, unsigned delay)
{
    p->phase = next;
    p->delay = delay;
    p->pass = 0;
    p->index = p->chip = 0;
}
static bool safe(const struct spv_pair *p, const struct pair_measurement *m, enum pair_phase phase)
{
    if (!m->clocks || (!p->released && (!m->isolated || !m->serial_silent)) || !m->jack ||
        !m->dma_visible || (phase >= LEVEL && phase <= PLAYING && !m->level_safe))
        return false;
    for (unsigned i = 0; i < 2; i++) {
        if (m->vp_mv[i] < 3300 || m->vp_mv[i] > 5250 || m->ohms[i] < 600)
            return false;
        if ((phase <= RAIL4 || phase == INTERNAL_OFF) &&
            (m->positive_z[i] <= 1000 || m->negative_z[i] <= 10000))
            return false;
        unsigned low = p->binding.boosted ? 3000u : 2850u;
        if (phase >= BRACKET && phase <= LOWER3 &&
            (m->positive_mv[i] < low || m->positive_mv[i] > 3150 ||
             m->negative_magnitude_mv[i] < low || m->negative_magnitude_mv[i] > 3150))
            return false;
    }
    return true;
}
/* Only events captured after START count. Require a second status transaction
 * on each chip even if both ready bits were already consumed after filter. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool music_ready(const struct timbre_hardware *hw, unsigned chip)
{
    const struct timbre_cadence *c = &hw->cadence[chip];
    const uint8_t *log = hw->clock_probe[chip];
    return hw->start_valid == 3 && c->valid == 7 && c->verified == sizeof deferred &&
           hw->follow.present[chip] == 127 && hw->follow.matched[chip] == 95 &&
           log[15] && ((c->status | log[14]) & 0x1e) == 0x14;
}
/* DS1155F2 4.3.4 specifies the rail command separately from 4.1.9's
 * serial retirement. The phase starts after both PDN_HP readbacks. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool stop_rails(struct spv_target *t, uint32_t now)
{
    struct spv_pair *p = t->pair;
    if (p->active || p->pending || now - p->since < 8000u)
        return true;
    if (!p->rail_step) {
        for (unsigned i = 0; i < 2; ++i)
            if (!(p->stop.power[i] & 16) || p->stop.power[i] == 255 ||
                (p->stop.mute[i] & 3) != 3 || p->stop.mute[i] == 255)
                return faulted(t, AMBIGUOUS);
        if (p->released || !spv_pair_pad(t, 3, false))
            return faulted(t, OUTPUT_FAULT);
        p->rail_at = t->pump_us;
        p->stop.rail_us[0] = p->rail_at - p->stop.start;
        p->rail_step = 1;
    } else if (p->rail_step == 1 && now - p->rail_at >= 1000u) {
        if (!spv_pair_pad(t, 4, false) || !spv_controls_low(&t->io))
            return faulted(t, OUTPUT_FAULT);
        p->rail_at = t->pump_us;
        p->stop.rail_us[1] = p->rail_at - p->stop.start;
        p->rail_step = 2;
    }
    return true;
}

/* Only a clean, fully muted stop may wait with the serial port powered.
 * Keep the external supply selection untouched. A new start must use
 * the physical reset pulse, ID/clock checks and a silent DMA revolution.
 * This is not serial retirement or permission to reset the processor. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool park_or_fail(struct spv_target *t, uint32_t now)
{
    struct spv_pair *p = t->pair;
    if (t->draining_download || p->fault || !p->bench_audio || !p->hp || p->rail_step != 2 ||
        p->high_pads || p->released || p->pending || p->active ||
        now - p->rail_at < 5000 || p->stop.overflow ||
        (p->pdn_low & p->hp) != p->hp ||
        t->ring->digital.dma != DMA_ACTIVE || !spv_silence_confirmed(t->ring) ||
        !spv_controls_low(&t->io))
        return faulted(t, EVENT_TIMEOUT);
    for (unsigned i = 0; i < 2; ++i)
        /* A stop between the two amplifier writes leaves only one on. */
        if (!(p->hp & (1u << i))) continue;
        else if (p->stop.count[i] < 2 || p->stop.power[i] != 0xb2 || p->stop.mute[i] != 0xa3 ||
            p->stop.stale[i] & 1 || p->stop.last[i] & 0x0a)
            return faulted(t, EVENT_TIMEOUT);
    p->stop.elapsed = now - p->stop.start;
    p->stop.terminal = SERIAL_PARKED;
    p->stop.phase = PDN_EVENT;
    p->stop.chip = (uint8_t)p->addr;
    p->shutdown = SHUT_INCOMPLETE;
    advance(p, STOPPED, 0);
    return true;
}

#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool restart_pair(struct spv_target *t)
{
    struct spv_pair *p = t->pair;
    struct timbre_hardware *h = t->binding.experiment;
    struct xti_record *x = &h->xti;
    bool parked = p->shutdown == SHUT_INCOMPLETE && p->stop.terminal == SERIAL_PARKED &&
                  (t->ring->digital.dma == DMA_ACTIVE || t->reclocked) &&
                  spv_silence_confirmed(t->ring);
    if ((!parked && p->shutdown != SHUT_COMPLETE) || p->fault || p->released || p->active || p->pending ||
        t->ring->disable_requested || !spv_controls_low(&t->io) || !spv_pair_pad(t, 14, true))
        return faulted(t, STREAM_LOST);
    t->reclocked = false;
    p->restart = true;
    p->shutdown = SHUT_NONE;
    p->keys = p->hp = p->supplies = p->locked = p->protected_chips = 0;
    p->follow = (struct timbre_follow){.quiet_us = 12000};
    h->follow = p->follow;
    h->start_valid = h->start_attempted = h->history_count = 0;
    x->attempted &= (1u << XTI_STREAM_RESET) - 1;
    x->valid &= x->attempted;
    x->started = x->powered = x->polled = x->protected_chips = 0;
    for (unsigned i = 0; i < 2; ++i) {
        h->cadence[i] = (struct timbre_cadence){0};
        x->reset_count[i] = x->status_reads[i] = x->between[i] = x->armed_status[i] = 0;
        x->first_us[i] = x->last_us[i] = x->start_us[i] = x->power_us[i] = 0;
        x->first[i] = 0;
    }
    p->transport_probe = true;
    advance(p, PAIR_OFF, 0);
    return true;
}
static bool converter_transaction(struct spv_target *, uint32_t, struct xti_record *);

/* Stream setup runs once before release. Keep the guard and shutdown
 * paths in local memory even when this initialization runs from flash. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool begin_pair(struct spv_target *t, struct xti_record *x)
{
    struct spv_pair *p = t->pair;
    struct pair_binding *b = &p->binding;
    struct application *a = &t->usb.app;
    p->dsd = a->pipe.dop;
    p->dsd_seen = 0;
    p->dsd_polled = 0;
    p->dsd_next = 0;
    p->dsd_status[0] = p->dsd_status[1] = 0;
    memset(p->dsd_loss, 255, sizeof p->dsd_loss);
    const struct timbre_editor *e = a->usb.service.editor;
    if (p->dre_experiment && (!e || !(e->converter_options & 16)))
        return faulted(t, UNSAFE);
    p->dre_on = p->dre_experiment && e->dre && !p->dsd;
    if (e && e->converter_options) {
        if (e->filter>4) return faulted(t, UNSAFE);
        if (e->high_range && (!b->high_range_qualified || e->range_mask!=3))
            return faulted(t, UNSAFE);
        timbre_range(a->usb.service.editor,a->usb.live.loss);
        p->binding.boosted=e->high_range;
        p->filter=e->filter;
        p->binding.class_ab=e->class_ab;
    }
    if (!spv_pcm_plan(a->usb.live.rate,32,&p->pcm))
        return faulted(t, CLOCK_ERROR);
    if (p->dsd) {
        /* DS1155F2 4.9.11: a 22.5792 MHz converter clock would have to be
         * synchronous to the serial port. Only 24.576 MHz may run free. */
        struct spv_pcm_rate free_running;
        if (!spv_pcm_plan(48000, 32, &free_running))
            return faulted(t, CLOCK_ERROR);
        p->pcm.mclk_bit = free_running.mclk_bit;
        p->pcm.pll_integer = free_running.pll_integer;
        p->pcm.pll_fraction_msb = free_running.pll_fraction_msb;
        p->pcm.pll_divider = free_running.pll_divider;
        p->pcm.pll_cal = free_running.pll_cal;
    }
    p->coax = a->usb.service.editor && a->usb.service.editor->coax && !p->dsd;
    if (t->ring->digital.wire != DIGITAL_READY ||
        (!p->bench_audio && (!b->topology || !b->external || !b->measure || !b->inhibit ||
                             !b->inhibit(b->ctx, true))))
        return faulted(t, UNSAFE);
    /* One cold transport observation before any PLL request. Stop,
     * fault and recovery still take precedence on every pass. */
    if (audition(p)) {
        uint8_t *log = t->binding.experiment->audition_log;
        log[0] = pll_only(p) ? 2 : 1;
        log[1] = 0;
        log[2] = 0;
        log[9] = 0;
        for (unsigned i = 3; i <= 8; i++)
            log[i] = 255;
    }
    p->reset_step = CHECK_IDS;
    p->protected_chips = 0;
    if (x)
        x->protected_chips = 0;
    p->locked = 0;
    if (p->bench_audio)
        for (unsigned chip = 0; chip < 2; chip++)
            for (unsigned k = 0; k < 16; k++)
                t->binding.experiment->clock_probe[chip][k] = k < 12 ? 255 : 0;
    p->generation = a->usb.generation;
    t->stream.generation = p->generation;
    memset(&t->rx_stats, 0, sizeof t->rx_stats);
    memset(t->pass, 0, sizeof t->pass);
    t->load = t->completed = (struct spv_load){0};
    t->load_start = 0;
    t->stream.muted = t->stream.starvation = t->stream.delayed = 0;
    t->stream.low = RING_BLOCKS;
    t->stream.high = t->stream.max_gap = t->stream.max_render = 0;
    t->stream.last_pcm = t->stream.max_pcm_gap = 0;
    t->stream.under_base = a->runtime.audio.underruns;
    t->stream.over_base = a->runtime.audio.overruns;
    advance(p, RESET_LOW, 0);
    return true;
}

static bool valid_binding(struct spv_pair *p, const struct xti_record *x)
{
    /* Independent build guard against a lost or misconfigured trace binding. */
    if (!x || x->mode != SPV_CLOCK_SEQUENCE)
        return false;
    if (!x || !p->bench_audio || p->experiment != SPV_CLOCK_SEQUENCE || p->follow.quiet_us != 12000 ||
        (p->binding.boosted && !p->binding.high_range_qualified) || audition(p))
        return false;
    if (p->experiment != (x ? x->mode : 0u))
        return false;
    return true;
}

/* A start cancelled before the reader ran. No supply or amplifier is on.
 * Leave the state a change of rate family leaves, so that the next start
 * may use another rate and recording may set its own clocks. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool close_ports(struct spv_target *t)
{
    struct spv_usb *u = &t->usb;
    struct spv_digital *d = &t->ring->digital;
    const struct spv_field stop = {1, 0}, first = {ASP_GATE, 0}, second = {ASP1_GATE, 0};
    if (t->pair->fault || d->dma != DMA_FREE)
        return true;
    if (d->serial == DIGITAL_FAILED || t->ring->blocks || !spv_pair_pad(t, 35, false))
        return false;
    if (d->serial == DIGITAL_READY &&
        (!spv_configure(u, ASP_FORMAT, stop) || !spv_configure(u, ASP1_FORMAT, stop) ||
         !spv_configure(u, RESET, first) || !spv_configure(u, RESET, second) ||
         !spv_configure(u, GATE, first) || !spv_configure(u, GATE, second)))
        return false;
    d->serial = DIGITAL_COLD;
    t->reclocked = true;
    return true;
}

/* Loss of one side in half dB: the volume, and what the PCM path would take
 * off in software for the EQ, the slot and the balance. EQ and room effects
 * themselves need PCM. Rounds towards quieter. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static unsigned dsd_loss(struct spv_target *t, unsigned chip)
{
    struct application *a = &t->usb.app;
    struct timbre_editor *e = a->usb.service.editor;
    if (a->usb.live.mute)
        return 255;
    unsigned tenths = 0;
    if (a->runtime.effective_preamp_db < 0)
        tenths = (unsigned)(-10 * a->runtime.effective_preamp_db + 0.99f);
    if (e && e->selected && e->selected <= TIMBRE_SLOTS)
        tenths += e->listen[e->selected - 1].trim_tenths;
    if (e && (chip ? e->balance > 12 : e->balance < 12))
        tenths += 5u * (chip ? e->balance - 12u : 12u - e->balance);
    unsigned loss = timbre_loss(e, a->usb.live.loss) + (tenths + 4) / 5;
    return loss > 254 ? 254 : loss;
}

/* One register transaction at a time while the converters wait or play:
 * volume first, then before unmuting the proof that both decode the stream.
 * Without it the output stays silent and the status shows why. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool dsd_service(struct spv_target *t, uint32_t now, bool *busy)
{
    struct spv_pair *p = t->pair;
    if (p->phase < ARMED || p->phase > PLAYING || p->phase == UNMUTE) {
        *busy = false;
        return true;
    }
    if (p->active) {
        if (!tick(t, now))
            return false;
        if (p->active)
            return true;
        if (p->reg == STATUS_DSD) {
            uint8_t s = p->dsd_status[p->chip] = (uint8_t)p->result;
            unsigned shift = 2 * p->chip;
            /* Stuck, invalid level or wrong rate. Decoder on and markers
             * found can arrive in separate reads. */
            if (p->phase == PLAYING)
                ; /* status only */
            else if (s & 0xe4)
                p->dsd_seen &= (uint8_t)~(3u << shift);
            else
                p->dsd_seen |= (uint8_t)((s & 3u) << shift);
            p->dsd_polled = now;
            p->dsd_next = (uint8_t)(p->chip ^ 1u);
        }
        p->chip = 0;
    }
    for (unsigned i = 0; i < 4; ++i) {
        unsigned chip = i >> 1, want = dsd_loss(t, chip);
        if (p->dsd_loss[chip][i & 1] == want)
            continue;
        p->dsd_loss[chip][i & 1] = (uint8_t)want;
        p->chip = chip;
        p->reg = DSD_VOLUME + (i & 1);
        p->value = want;
        p->reading = false;
        goto start;
    }
    if (p->phase == ARMED ? p->dsd_seen == 15 :
        p->phase != PLAYING || now - p->dsd_polled < 100000) {
        *busy = false;
        return true;
    }
    if (p->phase == ARMED && (t->ring->blocks < RING_BLOCKS || now - p->dsd_polled < 1000))
        return true;
    p->chip = p->dsd_next;
    p->reg = STATUS_DSD;
    p->value = READ_BYTE;
    p->reading = true;
start:
    p->active = true;
    p->modify = false;
    p->byte = 0;
    p->addr = p->chip ? 0x33u : 0x31u;
    return true;
}

static bool work(struct spv_target *t, bool live, bool progress)
{
    struct spv_pair *p = t->pair;
    struct pair_binding *b = &p->binding;
    struct application *a = &t->usb.app;
    struct timbre_hardware *hw = t->binding.experiment;
    struct xti_record *x = hw && hw->xti.mode ? &hw->xti : NULL;
    uint32_t now = t->pump_us;
    if (p->phase == STOPPED) {
        if (!live || t->download)
            return true;
        if (t->ring->digital.dma == DMA_ACTIVE &&
            (!progress || !spv_silence_confirmed(t->ring)))
            return true;
        if (!restart_pair(t))
            return false;
    }
    if (p->shutdown == SHUT_NONE &&
        (!live || (p->phase != PAIR_OFF && p->generation != a->usb.generation))) {
        if (!gate_off(t))
            return faulted(t, OUTPUT_FAULT);
        cancel_start(t, now);
    }
    if (p->shutdown == SHUT_RUNNING && now - p->stop_started > 750000)
        return faulted(t, EVENT_TIMEOUT);
    if (p->cancelling) {
        /* Finish only the in-flight transaction including its readback.
         * Do not advance to another startup command or energize another rail. */
        if (p->active && !p->pending && !p->byte && !p->reading)
            p->active = false;
        if (p->active) {
            if (!tick(t, now))
                return false;
            if (p->active)
                return true;
        }
        p->cancelling = false;
        if (!p->supplies && !p->hp && !p->keys) {
            p->stop.elapsed = now - p->stop.start;
            p->shutdown = SHUT_COMPLETE;
            if (!close_ports(t))
                return faulted(t, BUS_FAULT);
            advance(p, STOPPED, 0);
            return true;
        }
        advance(p, STOP_GATE, 3000);
    }
    if (p->phase > PLL_EVENT && p->phase < STOP_GATE &&
        (p->locked != 3 || p->protected_chips != 3))
        return faulted(t, UNSAFE);
    if (p->phase == PAIR_OFF)
        return !live || begin_pair(t, x);
    /* Reset and reselect before the reader exists. The idle diagnostic
     * substitutes a port check for the normal muted transport preflight. */
    if (p->phase == IDENTIFY && p->transport_probe) {
        if (!spv_ports_held(t))
            return faulted(t, CLOCK_ERROR);
        p->transport_probe = false;
    }
    if (!p->pass) {
        p->since = now;
        p->pass = 1;
    }
    /* Poll immediately, but never shorten the supply guard. The phase
     * clock starts after both commands and readbacks have completed. */
    if (p->phase == PDN_EVENT) {
        if (!stop_rails(t, now))
            return false;
        if (p->rail_step == 1)
            return true;
    }
    if (p->phase == PDN_EVENT && (p->pdn_seen & p->hp) == p->hp) {
        if (p->rail_step == 2 && now - p->rail_at >= 5000u) {
            p->stop.asp_us = now - p->stop.start;
            advance(p, ASP_DOWN, 0);
        }
        return true;
    }
    if (p->phase == STOP_GATE && t->ring->digital.dma == DMA_ACTIVE &&
        !spv_silence_confirmed(t->ring))
        return true;
    if (p->phase == STOP_GATE && now - p->since < p->delay)
        return true;
    struct pair_measurement m = {0};
    if (!p->bench_audio && (!b->measure(b->ctx, &m) || !safe(p, &m, p->phase)))
        return faulted(t, UNSAFE);
    if (now - p->since < p->delay)
        return true;
    if (p->phase != ARMED && p->phase != PLAYING && p->phase != RELEASE_WAIT &&
        now - p->since > 500000)
        return faulted(t, EVENT_TIMEOUT);
    if (p->dsd) {
        bool busy = true;
        if (!dsd_service(t, now, &busy))
            return false;
        if (busy)
            return true;
    }
    switch (p->phase) {
    case RESET_LOW:
        if (p->restart && hw->gates_valid) {
            if (t->ring->digital.dma == DMA_FREE && t->ring->digital.serial == DIGITAL_COLD &&
                !open_ports(t))
                return faulted(t, CLOCK_ERROR);
            if (!spv_ports_held(t))
                return faulted(t, CLOCK_ERROR);
        } else
        if (!gate_comparison(t,hw))
            return faulted(t,CLOCK_ERROR);
        if (!spv_pair_pad(t, 35, false))
            return faulted(t, BUS_FAULT);
        stamp(hw, 0, now);
        advance(p, RESET_HIGH, 1000);
        return true;
    case RESET_HIGH:
        if (!spv_ports_held(t))
            return faulted(t, CLOCK_ERROR);
        spv_xti_capture(&t->io, hw, XTI_STREAM_RESET);
        if (!spv_pair_pad(t, 35, true))
            return faulted(t, BUS_FAULT);
        /* Reuse only the verified, continuously running same-rate source.
         * Never retune a PLL under a live circular DMA reader. */
        if (p->restart && t->ring->digital.dma == DMA_ACTIVE) {
            if (!t->ring->trim.checked || !p->transport_probe || !spv_ports_held(t))
                return faulted(t, CLOCK_ERROR);
        } else
        if (t->ring->digital.dma != DMA_FREE || t->ring->blocks || !p->transport_probe ||
            !spv_reselect_rate(&t->usb, &t->ring->trim, p->pcm.hz))
            return faulted(t, CLOCK_ERROR);
        stamp(hw, 1, now);
        advance(p, IDENTIFY, 2000);
        return true;
    case RAIL4:
    case RAIL3:
    case LOWER3:
    case LOWER4: {
        bool high = p->phase <= RAIL3;
        if (!spv_pair_pad(t, (p->phase == RAIL4 || p->phase == LOWER4) ? 4 : 3, high))
            return faulted(t, BUS_FAULT);
        advance(p, p->phase + 1, 1000);
        return true;
    }
    case REGULATE:
    case DISCHARGE: {
        if (p->bench_audio) {
            /* Fixed delays are scheduling assumptions,
             * not voltage or impedance readings. */
            if (now - p->since >= 5000)
                advance(p, p->phase + 1, 0);
            return true;
        }
        enum pair_phase next = p->phase + 1;
        if (safe(p, &m, next))
            advance(p, next, 0);
        else if (now - p->since > 50000)
            return faulted(t, UNSAFE);
        return true;
    }
    case ARMED:
        if (!a->usb.live.mute && a->pipe.primed && t->ring->blocks >= RING_BLOCKS)
            advance(p, UNMUTE, 0);
        return true;
    case RELEASE_WAIT: {
        /* The last STOP may coincide with a stopped reader. Require a
         * subsequent progress observation and fresh host data under silence. */
        if (!progress || a->usb.live.mute || !a->pipe.primed ||
            a->runtime.audio.used < BLOCK_FRAMES)
            return true;
        uint64_t finish;
        bool timed = spv_time(&t->usb.bus, &finish);
        if (!timed || finish - t->previous > 125u * t->binding.ticks_per_us) {
            /* A Class 1 packet carries a whole millisecond, so the pass that
             * receives one is always late. Stay muted for a shorter pass. */
            if (timed && app_adaptive(a))
                return true;
            return faulted(t, STREAM_LOST);
        }
        if (!spv_pair_pad(t, 5, true) || (!p->bench_audio && !b->inhibit(b->ctx, false)))
            return faulted(t, OUTPUT_FAULT);
        if (audition(p))
            hw->audition_log[9] = 1;
        p->released = true;
        t->usb.editor.live_high_range=b->boosted;
        t->usb.editor.live_filter=p->filter;
        t->usb.editor.live_supply_ab=b->class_ab;
        t->usb.editor.commanded_dre=p->dre_on;
        t->usb.editor.converter_running=true;
        advance(p, PLAYING, 0);
        return true;
    }
    case PLAYING:
        return true;
    case STOP_GATE:
        advance(p, p->hp || p->keys ? STOP_MUTE : LOWER3, 0);
        return true;
    default:
        break;
    }
    return converter_transaction(t, now, x);
}

/* Once the startup or shutdown transaction is complete, the steady
 * PLAYING path returns above. Keep its state and safety checks in ILM
 * and execute the infrequent register sequence from program flash. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool converter_transaction(struct spv_target *t, uint32_t now, struct xti_record *x)
{
    struct spv_pair *p = t->pair;
    struct pair_binding *b = &p->binding;
    struct timbre_hardware *hw = t->binding.experiment;
    if (p->phase == PLL_SELECT && p->index == 1 && now - p->since < 2000)
        return true;
    /* Cold probe read both IDs twice. Recheck against that snapshot during
     * deferred source verification, before transferring ownership to DMA. */
    if (p->phase == IDENTIFY) {
        if (hw->samples != 20 || hw->probe_error != NO_PROBE_ERROR)
            return faulted(t, BAD_PART);
        for (unsigned chip = 0; chip < 2; ++chip)
            for (unsigned j = 0; j < 5; ++j)
                p->observed.bytes[chip][j] = hw->id[5 * chip + j];
        p->reset_step = WRITE_QUIET;
        advance(p, CONFIRM_ID, 0);
        return true;
    }
    if (p->phase == PLL_SETUP && p->protected_chips != 3)
        return faulted(t, UNSAFE);
    unsigned source_bit = 0;
    (void)source_bit;
    struct request q;
    unsigned n = request(p, &q);
    /* 5.8.2: DSD has its own mutes in the same bits. PCM stays muted. */
    if (p->dsd && q.reg == MUTE_DAC &&
        (p->phase == UNMUTE || p->phase == STOP_MUTE || p->phase == ASP_DOWN))
        q.reg = MUTE_DSD;
    source_bit = p->pcm.mclk_bit;
    if (p->phase == PLL_SETUP || p->phase == PLL_SELECT || p->phase == INTERFACE_SETUP)
        q.value = spv_pcm_register(&p->pcm, q.reg, q.value);
    if (p->phase == PLL_SETUP && !p->active && (p->index == 15 || p->index == 16)) {
        unsigned c = p->chip;
        unsigned gap = now - p->follow.stop[c];
        if (p->index == 15) {
            if (gap < (c ? 6905u : 4859u))
                return true;
            hw->follow.rate_100us[c] = (uint8_t)(gap < 25500 ? gap / 100 : 255);
        } else {
            if (gap < (c ? 11978u : 10002u))
                return true;
            hw->follow.gap[c] = gap;
        }
    }
    if (!n)
        return faulted(t, UNSAFE);
    if (!p->active) {
        if (x && p->phase == PLL_SETUP && q.reg == 0x030001)
            spv_xti_capture(&t->io, hw, p->chip ? XTI_START_B : XTI_START_A);
        if (p->phase == IDENTIFY && !p->chip && !p->index)
            stamp(hw, 2, now);
        if (x && p->phase == PLL_SETUP && q.reg == 0x030001 && q.value == 1)
            start_domains(&t->usb, hw, p->chip);
        p->active = true;
        p->addr = p->chip ? 0x33u : 0x31u;
        p->reg = q.reg;
        p->value = q.value;
        p->byte = 0;
        p->reading = q.value >= READ_BYTE;
        p->modify = q.value >= CLEAR_MASK;
    }
    if (!tick(t, now))
        return false;
    /* If a byte completed, submit at most one next command on this pass.
     * Never poll in a loop or advance into another transaction here. */
    bool quick = p->phase == PLL_SETUP;
    quick |= p->phase == CONFIRM_ID;
    if (quick && p->active && !p->pending && p->byte && !tick(t, now))
        return false;
    if (p->active)
        return true;
    if (p->follow.quiet_us && p->phase == PLL_SETUP) {
        unsigned c = p->chip;
        if (p->index == 14)
            p->follow.stop[c] = now;
        hw->follow.stop[c] = p->follow.stop[c];
        hw->follow.quiet_us = p->follow.quiet_us;
        struct timbre_cadence *trace = &hw->cadence[c];
        if (p->index == 12) {
            trace->before_start = now;
            trace->valid |= 1;
        } else if (p->index == 14) {
            trace->direct = now;
            trace->valid |= 2;
            /* Program both chips before issuing either rate request. */
            p->index = c ? 15 : 0;
            p->chip ^= 1u;
            return true;
        } else if (p->index == POST_FILTER) {
            trace->after_filter = now;
            trace->status = (uint8_t)p->result;
            trace->valid |= 4;
            if (x->status_reads[c] < 255)
                x->status_reads[c]++;
            if (p->result & 2)
                return faulted(t, CLOCK_ERROR);
            if (c)
                analog_after_filter(&t->usb, hw);
            p->index = c ? FIRST_ID : 15;
            p->chip ^= 1u;
            return true;
        } else if (p->index >= VERIFY) {
            unsigned j = p->clock_index;
            hw->clock_probe[c][clock_slot(j)] = (uint8_t)p->result;
            unsigned expected = clock_setup[j].value;
            expected = spv_pcm_register(&p->pcm, clock_setup[j].reg, expected);
            if (p->result == 255 || ((p->result ^ expected) & clock_mask[j]))
                return faulted(t, AMBIGUOUS);
            if (++trace->verified == sizeof deferred) {
                if (c == 0) {
                    p->chip = 1;
                    p->index = FIRST_ID;
                } else
                    advance(p, PLL_EVENT, 0);
                return true;
            }
        }
        if (p->index == 16 || (p->index >= FIRST_ID && p->index <= DIRECT_CHECK)) {
            unsigned k = probe_slot(p->index == 16 ? 16 : p->index - 1);
            unsigned v = p->result;
            p->follow.bytes[c][k] = (uint8_t)v;
            p->follow.present[c] |= (uint8_t)(1u << k);
            hw->follow.bytes[c][k] = (uint8_t)v;
            hw->follow.present[c] = p->follow.present[c];
            if (v == 255 || (k < 5 && v != p->observed.bytes[c][k]) || (k == 6 && (v & 7) != source_bit))
                return faulted(t, AMBIGUOUS);
            /* A non-FF filter sample alone does not validate the source. */
            if (k != 5)
                p->follow.matched[c] |= (uint8_t)(1u << k);
            hw->follow.matched[c] = p->follow.matched[c];
            if (k == 6) {
                p->index = VERIFY;
                return true;
            }
        }
    }
    if (p->phase == CONFIRM_ID && p->reset_step == READ_DEFAULTS) {
        if (pll_only(p) && !p->index)
            hw->clock_probe[p->chip][0] = (uint8_t)p->result;
        if (x) {
            x->reset[p->chip][p->index] = (uint8_t)p->result;
            x->reset_count[p->chip] = (uint8_t)(p->index + 1);
            if (p->experiment == CLOCK_KEEP_RCO && !p->index)
                hw->clock_probe[p->chip][0] = (uint8_t)p->result;
        }
        /* RCO, all blocks down including HP and PLL, START clear.
         * Snapshot mute/levels before changing them. */
        if ((!p->index && (p->result & 7) != 6) || (p->index == 1 && p->result != 0xfe) ||
            (p->index == 2 && (p->result & 1)))
            return faulted(t, AMBIGUOUS);
    } else if (p->phase == CONFIRM_ID && p->reset_step == WRITE_QUIET) {
        if (p->index + 1 == n) {
            p->protected_chips |= (uint8_t)(1u << p->chip);
            if (x)
                x->protected_chips = p->protected_chips;
        }
    } else if (p->phase == IDENTIFY || p->phase == CONFIRM_ID) {
        uint8_t *id = p->observed.bytes[p->chip];
        if (p->phase == IDENTIFY)
            id[p->index] = (uint8_t)p->result;
        else if (id[p->index] != p->result ||
                 p->result != (p->bench_audio ? t->binding.experiment->id[5 * p->chip + p->index]
                                              : b->approved.bytes[p->chip][p->index]) ||
                 id[0] != 0x43 || id[1] != 0x13 || (id[2] & 240) != 16)
            return faulted(t, BAD_PART);
    }
    if (p->phase == PLL_SELECT) {
        if (!p->index)
            p->since = now;
        else {
            hw->clock_probe[p->chip][0] = (uint8_t)p->result;
            if ((p->result & 7) != (1u | source_bit))
                return faulted(t, AMBIGUOUS);
        }
    }
    if (q.reg == STATUS_DAC) {
        if (p->bench_audio && (p->phase == PLL_SETUP || p->phase == PLL_EVENT)) {
            uint8_t *log = t->binding.experiment->clock_probe[p->chip];
            if (x && x->status_reads[p->chip] < 255)
                x->status_reads[p->chip]++;
            if (p->phase == PLL_SETUP) {
                if (x && p->experiment == CLOCK_POWER_LAST && (x->started & (1u << p->chip))) {
                    if (p->index == 13)
                        x->between[p->chip] = (uint8_t)p->result;
                    else
                        x->armed_status[p->chip] = (uint8_t)p->result;
                } else
                    log[12] = (uint8_t)p->result;
            } else {
                if (x) {
                    unsigned k = p->chip;
                    x->last_us[k] = now - x->start_us[k];
                    if (!log[15]) {
                        x->first[k] = (uint8_t)p->result;
                        x->first_us[k] = x->last_us[k];
                        x->polled |= (uint8_t)(1u << k);
                        spv_xti_capture(&t->io, hw, k ? XTI_POLL_B : XTI_POLL_A);
                    }
                }
                log[13] = (uint8_t)p->result;
                log[14] |= (uint8_t)p->result;
                if (log[15] < 255)
                    ++log[15];
            }
        }
        /* Late checks separately retain destructive observations without changing the
         * initial poll count. Never suppress an explicit PLL/XTAL error. */
        if (audition(p) && (p->phase == CALIBRATE || p->phase == LEVEL)) {
            hw->audition_log[(p->phase == CALIBRATE ? 5 : 7) + p->chip] = (uint8_t)p->result;
        }
        if ((p->result & 2) || (late_status(p) && p->phase < STOP_GATE && (p->result & 8)))
            return faulted(t, CLOCK_ERROR);
        if (p->phase == PLL_EVENT) {
            if (x && (x->started != 3 || x->powered != 3))
                return faulted(t, UNSAFE);
            if ((hw->cadence[p->chip].status | p->result) & 0x0a)
                return faulted(t, CLOCK_ERROR);
            if (now - p->since >= 100000)
                return faulted(t, EVENT_TIMEOUT);
            if (music_ready(hw, p->chip))
                p->locked |= (uint8_t)(1u << p->chip);
            p->chip ^= 1u;
            if (p->locked == 3) {
                advance(p, INTERFACE_SETUP, 0);
                /* The output buffer starts next. Fill it with markers. */
                t->usb.app.pipe.dop_ready = p->dsd;
            }
            return true;
            if (now - p->since > 100000) {
                if (audition(p) && now - p->since <= 105000 && hw->clock_probe[0][15] &&
                    hw->clock_probe[1][15]) {
                    /* Missing event is not evidence of lock. Keep the actual
                     * ready mask and perform the guarded late selection. */
                    hw->audition_log[1] = 1;
                    hw->audition_log[2] = (uint8_t)p->locked;
                    advance(p, pll_only(p) ? PLL_SELECT : INTERFACE_SETUP, 0);
                    return true;
                }
                spv_xti_capture(&t->io, hw, XTI_TIMEOUT);
                return faulted(t, EVENT_TIMEOUT);
            }
            if (p->result & 4)
                p->locked |= 1u << p->chip;
            if (p->locked != 3) {
                p->chip ^= 1u;
                return true;
            }
            if (x) {
                /* End the event-only comparison with controls low. */
                if (!gate_off(t))
                    return faulted(t, OUTPUT_FAULT);
                cancel_start(t, now);
                return true;
            }
            if (audition(p))
                hw->audition_log[2] = 3;
            advance(p, audition(p) && !pll_only(p) ? INTERFACE_SETUP : PLL_SELECT, 0);
            return true;
        }
        if (p->phase == PDN_EVENT) {
            /* Even the final chip must meet the deadline. Retain the raw
             * byte for diagnostics but never authorize a late transition.
             * A continuously high status across the request is ambiguous. */
            if (now - p->since > 100000)
                return park_or_fail(t, now);
            if (!(p->result & 1))
                p->pdn_low |= (uint8_t)(1u << p->chip);
            else if (p->pdn_low & (1u << p->chip)) {
                p->pdn_seen |= (uint8_t)(1u << p->chip);
                p->stop.done_us[p->chip] = now - p->stop.start;
            }
            unsigned waiting = p->hp & ~(unsigned)p->pdn_seen;
            if (waiting) {
                if (waiting & (1u << (p->chip ^ 1u)))
                    p->chip ^= 1u;
                return true;
            }
            return true;
        }
    }
    if (++p->index < n)
        return true;
    p->index = 0;
    if (++p->chip < 2)
        return true;
    if (p->phase == IDENTIFY)
        stamp(hw, 3, now);
    if (p->phase == CONFIRM_ID)
        stamp(hw, 4 + p->reset_step, now);
    if (p->phase == CONFIRM_ID && p->reset_step < WRITE_QUIET) {
        ++p->reset_step;
        p->chip = 0;
        return true;
    }
    if (p->phase == INTERNAL_OFF && p->fault) {
        struct spv_usb *u = &t->usb;
        if (!spv_configure(u, ASP_FORMAT, (struct spv_field){1, 0}) ||
            !spv_configure(u, RESET, (struct spv_field){ASP_GATE, 0}) ||
            !spv_configure(u, GATE, (struct spv_field){ASP_GATE, 0}))
            return faulted(t, BUS_FAULT);
        spv_ring_quarantine(t->ring);
        if (!t->ring->disable_requested)
            return faulted(t, BUS_FAULT);
    }
    if (p->phase == INTERNAL_OFF) {
        p->stop.elapsed = now - p->stop.start;
        /* Both rail pads are low and both chips took the command. A start
         * cancelled before the amplifier must not look powered later. */
        p->supplies = 0;
        p->shutdown = SHUT_COMPLETE;
    }
    unsigned delay = p->phase == PLL_SELECT                      ? 150u
                     : p->phase == SUPPLY || p->phase == HP_DOWN ? 8000u
                     : p->phase == HP_ON                         ? 12000u
                     : p->phase == STOP_MUTE                     ? 150000u
                                                                 : 0;
    if (p->phase == HP_DOWN)
        delay = 0;
    if (p->phase == ASP_DOWN) {
        /* The rail commands and discharge dwell already preceded ASP. */
        advance(p, INTERNAL_OFF, 0);
        return true;
    }
    if (p->phase == ROUTE)
        advance(p, PLL_SELECT, 0);
    else if (p->phase == PLL_SELECT)
        advance(p, SUPPLY, delay);
    else
    if (audition(p) && !pll_only(p) && p->phase == RANGE)
        advance(p, PLL_SELECT, 0);
    else if (audition(p) && !pll_only(p) && p->phase == PLL_SELECT)
        advance(p, CALIBRATE, delay);
    else
        advance(p, p->phase + 1, delay);
    return true;
}
bool spv_pair_service(struct spv_target *t, bool live, bool progress)
{
    struct spv_pair *p = t->pair;
    struct timbre_hardware *hw = t->binding.experiment;
    if (!valid_binding(p, hw && hw->xti.mode ? &hw->xti : NULL)) {
        bool result = faulted(t, UNSAFE);
        publish(t);
        return result;
    }
    if (p->fault && p->shutdown != SHUT_RUNNING) {
        publish(t);
        return false;
    }
    /* No converter timer runs in sustained playback. A lost guard,
     * generation change or stop must still take the full path below. */
    if (hw && p->phase == PLAYING && p->bench_audio && p->released && live &&
        p->generation == t->usb.app.usb.generation && p->shutdown == SHUT_NONE &&
        !p->cancelling && p->pass && !p->delay && p->locked == 3 && !p->dsd &&
        p->protected_chips == 3 && !t->usb.app.pair_quiet) {
        /* Transition telemetry is already published. Only the host
         * attenuation and the pin survey can change independently. */
        hw->loss = t->usb.app.usb.live.loss;
        hw->high_pads = p->high_pads;
        return true;
    }
    bool ok = work(t, live, progress);
    publish(t);
    return ok;
}
