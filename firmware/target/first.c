// SPDX-License-Identifier: GPL-3.0-only
#include "first.h"
#include "journal.h"
#include "adc_scheduler.h"
#include <string.h>
#include "timbre/headset.h"
#include "timbre/serial_id.h"
#ifdef __riscv
#include "adc_stage.h"
static struct adc_scheduler rx_scheduler;
static struct adc_storage rx_storage;
/* Generated at build time by tools/adc_design.py in DMA byte order. */
const uint8_t timbre_adc_table[] __attribute__((section(".timbre.adc"), aligned(16), used)) = {
#include <adc_coefficients.inc>
};
_Static_assert(sizeof timbre_adc_table == ADC_STAGE_BYTES, "receive coefficient count");

bool spv_adc_stage_local(bool authorized, uint8_t *sram, size_t capacity)
{
    return spv_adc_stage(authorized, (const volatile uint8_t *)timbre_adc_table,
                         sizeof timbre_adc_table, sram, capacity);
}
#endif
static const struct {
    char marker[16];
    uint8_t record[32];
} serial_id __attribute__((used)) = {
    {'T','I','M','B','R','E','-','S','E','R','I','A','L','-','0','1'},
    {[16] = 255,255,255,255,255,255,255,255,255,255,255,255,255,255,255,255}
};
_Static_assert(sizeof serial_id == 48, "USB serial record layout");
#include "usb_bus.h"
#include "trace.h"

/* Only used on terminal exit. Classify the saved SETUP, which can be
 * the preceding request if a new transfer has not yet been read. */
unsigned spv_control_code(const struct spv_usb *usb)
{
    const uint8_t *q = usb->app.usb.setup;
    unsigned mask = 7;
    if (q[0] == 0xa1 && q[1] == 2 && q[4] == 1 && q[5] == 1)
        mask = 1;
    else if (q[0] == 0xa1 && q[1] == 1 && q[4] == 1 && q[5] == 1)
        mask = 2;
    else if (q[0] == 0x21 && q[1] == 1 && q[4] == 1 && q[5] == 1)
        mask = 3;
    else if (q[0] == 1 && q[1] == 11)
        mask = 4;
    else if ((q[0] & 127) == 0x21 && q[4] == 1 && q[5] == 10)
        mask = 5;
    else if ((q[0] & 127) == 1 || ((q[0] & 127) == 0x21 && !q[4] && !q[5]))
        mask = 6;
    unsigned count = usb->control_failure ? usb->control_failure : 7;
    return ((count - 1) << 3) | mask;
}

/* Preserve progress across reset, detach, error paths and subsequent SETUP.
 * Pads are active low. A second pulse distinguishes the last three stages. */
#ifdef __riscv
#define PROGRESS (*(volatile uint32_t *)0x13ef98)
#define DISPLAY (*(volatile uint32_t *)0x13ef9c)
#else
static uint32_t PROGRESS, DISPLAY;
#endif
static void display_stage(const struct spv_io *io, unsigned mask)
{
    if (mask == DISPLAY) return;
    DISPLAY = mask;
    const unsigned pads[] = {21,32,33};
    for (unsigned i=0;i<3;i++)
        (void)io->write(io->context, PAD0 + 4*pads[i], WORD, mask & (1u<<i) ? 16 : 528);
}
/* Steady light while headset audio reaches the host. Silence from an
 * absent or disabled microphone does not count as recording. */
static bool recording(const struct spv_target *t)
{
    const struct adc_scheduler *s=t->binding.microphone;
    return s && s->phase==ADC_CAPTURE && s->packets;
}
void spv_enum_tick(const struct spv_io *io, uint32_t ms)
{
    unsigned code = PROGRESS, phase = ms & 2047;
    if (code >= 6 && code < 11)
        display_stage(io, phase < 240 || (code > 7 && phase >= 400 && phase < 640) ? code & 7 : 0);
}
/* Use the same active-low pads as startup. No PWM or busy waits.
 * Bits are red, green and blue. Steady blue is ready, cyan is recording.
 * Playback is green to 48 kHz, yellow to 96, purple to 192, white above.
 * On a selection change, flash white once per USER slot instead. */
void spv_status_led(struct spv_target *t, struct spv_indicator *led, uint32_t ms)
{
    struct timbre_editor *ed = t->usb.app.usb.service.editor;
    if (!ed || !t->pair || !t->usb.app.usb.live.configuration) {
        if (PROGRESS < 11) spv_enum_tick(&t->io, ms);
        else display_stage(&t->io,0);
        led->selected = led->pulses = 0;
        return;
    }
    ed->converter_options |= 4;
    if (led->selected && led->selected != ed->selected) {
        led->changed = ms;
        led->pulses = ed->selected;
    }
    led->selected = ed->selected;
    unsigned mask = 0;
    uint32_t age = ms-led->changed;
    if (age >= 1300) led->pulses = 0;
    if (!ed->brightness || t->usb.app.usb.suspended) {
        led->pulses = 0;
    } else if (led->pulses) {
        if (age/320 < led->pulses && age%320 < 160) mask = 7;
    } else if (recording(t)) {
        mask = 6;
    } else if (t->pair->released && t->pair->phase == PLAYING && !t->pair->fault) {
        uint32_t rate = t->usb.app.usb.live.rate;
        mask = rate <= 48000 ? 2 : rate <= 96000 ? 3 : rate <= 192000 ? 5 : 7;
    } else if (!t->pair->fault && !t->usb.app.health.reason) {
        mask = 4;
    }
    display_stage(&t->io, mask);
}
static unsigned checkpoint(enum spv_light light)
{
    switch (light) {
    case ENTERED_C: return 2;
    case DESCRIPTORS_READY: return 3;
    case PHY_READY: return 4;
    case FIFO_READY: return 5;
    case SOFT_CONNECTED: return 6;
    case RESET_SEEN: return 7;
    case RESET_LAYOUT: return 9;
    case FIRST_SETUP: return 10;
    case HID_CONFIGURED: case AUDIO_CONFIGURED: return 11;
    default: return 0;
    }
}

void spv_trace(const struct spv_io *io, enum spv_light light)
{
#ifdef __riscv
    *(volatile uint32_t *)0x13ef80 = (uint32_t)light;
#endif
    unsigned stage = checkpoint(light);
    if (light == ENTERED_C) {
#ifndef __riscv
        PROGRESS = 1;
#endif
        DISPLAY = 1;
    }
    if (stage > PROGRESS) {
        PROGRESS = stage;
        display_stage(io, stage & 7);
    }
}

/* Pre-attach only. Exclusive configuration fields, never echo W1C events. */
static bool read32(const struct spv_io *io, unsigned reg, uint32_t *v)
{
    return io->read(io->context, reg, WORD, v);
}
static bool write32(const struct spv_io *io, unsigned reg, unsigned v)
{
    return io->write(io->context, reg, WORD, v);
}
static bool field(const struct spv_io *io, unsigned reg, unsigned mask, unsigned v)
{
    uint32_t a, b;
    return read32(io, reg, &a) && read32(io, reg, &b) && a == b &&
           write32(io, reg, (a & ~mask) | v);
}
static bool release(const struct spv_io *io, unsigned mask)
{
    return field(io, RESET, mask, mask) && field(io, GATE, mask, mask);
}
static bool pause_ms(const struct spv_io *io, const struct first_board *board)
{
    unsigned scale = board->ticks_per_us;
    struct spv_bus b = {.ctx = io->context, .read = io->read};
    b.cycle_clock = board->cycle_clock;
    uint64_t start, now;
    if (!spv_time(&b, &start))
        return false;
    for (unsigned i = 0; i < 65536; i++) {
        if (!spv_time(&b, &now))
            return false;
        if (now - start >= 1000u * scale)
            return now - start <= 1100u * scale;
    }
    return false;
}
enum { ANALOG_DOMAIN = 1u << 27, FUSE_CMD = 0x20160008 };
static bool identity(const struct spv_io *io, const struct first_board *board,
                     struct first_observation *o, unsigned cmd)
{
    if (!release(io, ANALOG_DOMAIN) || !release(io, 4) || !field(io, DOMAIN_CONTROL, 2048, 2048))
        return false;
    bool ok = pause_ms(io, board) && write32(io, FUSE_CMD, cmd);
    uint32_t flags = 1;
    for (unsigned i = 0; ok && (flags & 1) && i < 65536; i++)
        ok = read32(io, FUSE_CMD, &flags);
    ok = ok && !(flags & 1);
    if (ok && cmd == 1) {
        spv_trace(io, ID_READ);
        ok = read32(io, 0x20000000, &o->processor) && (o->processor & ~0x10000u) == 0x49004480;
    } else if (ok) {
        ok = read32(io, FUSE_CMD + 32, o->trim) && read32(io, FUSE_CMD + 36, o->trim + 1);
        if (ok && ((o->trim[0] & 255) == 3 || (o->trim[1] & 255) == 3)) {
            o->alternate = true;
            ok = read32(io, FUSE_CMD + 40, o->trim) && read32(io, FUSE_CMD + 44, o->trim + 1);
        }
        /* (1,1) selects the primary pair. For unknown tags keep the raw
         * diagnostic samples and leave the inherited trim settings alone.
         * A failed transaction still fails startup. */
    }
    return field(io, DOMAIN_CONTROL, 2048, 0) && ok;
}
/* These are clock and pad configuration registers,
 * never destructive interrupt or FIFO registers. No writes or retries. */
void spv_xti_capture(const struct spv_io *io, struct timbre_hardware *hw, enum xti_phase phase)
{
    if (!hw || !hw->xti.mode || (unsigned)phase >= XTI_COUNT)
        return;
    struct xti_record *x = &hw->xti;
    uint32_t bit = 1u << phase;
    if (x->attempted & bit)
        return;
    x->attempted |= bit;
    static const unsigned regs[] = {
        RESET,          GATE,       OSC_CONTROL, DOMAIN_CONTROL, DOMAIN_CONTROL + 4,
        0x20002070,     0x20002074, ASP_CLOCK,   0x2000207c,     AUDIO_PLL,
        AUDIO_FRACTION, PAD0,       PAD1,        PAD2,           PAD0 + 12,
        PAD0 + 16,      PAD0 + 20,  PAD0 + 56,   PAD0 + 88,      PAD0 + 140};
    for (unsigned i = 0; i < 20; ++i)
        if (!read32(io, regs[i], x->values[phase] + i))
            return;
    x->valid |= bit;
}
/* Fixed inhibited codec supply and delay comparisons.
 * Never echo unrelated pending events into the acknowledgement register. */
static bool bias_wait(const struct spv_io *io, const struct first_board *b, unsigned ms)
{
    for (unsigned i = 0; i < ms; i++)
        if (!pause_ms(io, b))
            return false;
    return true;
}
static bool bias_finish(const struct spv_io *io, const struct first_board *b)
{
    const unsigned power = 0x2012009c, ctrl = 0x201200a4, gate = 0x20120084, status = 0x2101004c;
    if (b->xti_mode == CLOCK_DELAY)
        return bias_wait(io, b, 26);
    if (b->xti_mode != CLOCK_BIAS)
        return true;
    if (!field(io, power, 8, 8) || !field(io, power, 2, 0) || !field(io, power, 0xf0, 0) ||
        !field(io, ctrl, 0x13870000, 0x13870000) || !write32(io, 0x201200a8, 0xf40014) ||
        !field(io, ctrl, 2, 0) || !field(io, ctrl, 1, 0) || !field(io, ctrl, 1, 1) ||
        !field(io, gate, 256, 256) || !bias_wait(io, b, 1) || !field(io, power, 1, 1) ||
        !bias_wait(io, b, 15) || !field(io, gate, 256, 0) || !bias_wait(io, b, 10))
        return false;
    for (unsigned i = 0; i < 256; i++) {
        uint32_t v;
        if (!read32(io, status, &v))
            return false;
        if (!(v & 1))
            continue;
        if (!write32(io, status, 1) || !read32(io, 0x21010050, &v))
            return false;
        b->experiment->accessory_raw = v;
        b->experiment->accessory_valid = true;
        b->experiment->accessory_polls = (uint16_t)(i+1);
        return !headset_candidate(v) || field(io, 0x21010000, 0x3ff00, 500u << 8);
    }
    /* Only a clean timeout after all power writes and successful status
     * reads is optional. Do not change the channel parameter on timeout. */
    b->experiment->accessory_raw = 0;
    b->experiment->accessory_valid = false;
    b->experiment->accessory_polls = 256;
    return true;
}
static bool clocks(const struct spv_io *io, const struct first_board *b)
{
    if (!release(io, ANALOG_DOMAIN) || !field(io, 0x21003000, 1, 1) ||
        !field(io, 0x21002000, 1, 1) || !write32(io, 0x21002010, 0) ||
        (b->xti_mode == CLOCK_BIAS && !write32(io, 0x2101002c, 3)) ||
        !field(io, DOMAIN_CONTROL, 4096, 4096) ||
        (b->xti_mode == CLOCK_BIAS &&
         (!write32(io, 0x21010000, 0x352c0f) || !write32(io, 0x21005000, 0x20) ||
          !write32(io, 0x2101004c, 4096) || !field(io, 0x21010044, 4096, 4096) ||
          !write32(io, 0x21010030, 0x101) || !write32(io, 0x21010040, 1))) ||
        !release(io, ANALOG_DOMAIN) || !field(io, DOMAIN_CONTROL, 4096, 4096) ||
        !release(io, 1u << 23) || !field(io, 0x20002074, 1, 1) ||
        !field(io, DOMAIN_CONTROL + 4, 0x7000, 0) ||
        !field(io, DOMAIN_CONTROL + 4, 0x7000, 0x3000) || !field(io, DOMAIN_CONTROL, 4096, 4096))
        return false;
    for (unsigned n = 2; n--;) {
        unsigned mask = 1u << (22 + n), reg = 0x20002070 + 4 * n;
        uint32_t reset, out, osc;
        if (!read32(io, RESET, &reset) || !read32(io, reg, &out))
            return false;
        if ((reset & mask) && (out & 1))
            continue;
        if (!release(io, mask) || !read32(io, OSC_CONTROL, &osc))
            return false;
        if (!(osc & 1) && (!release(io, ANALOG_DOMAIN) || !field(io, DOMAIN_CONTROL, 4096, 4096) ||
                           !field(io, OSC_CONTROL, 1, 1)))
            return false;
        if (!write32(io, reg, 0x13))
            return false;
    }
    return bias_finish(io, b);
}
/* A configuration readback, never evidence of electrical isolation. */
/* No ROM callback or RX pin. */
static bool boot_uart(const struct spv_io *io)
{
    const unsigned bit = 1u << 9;
    return field(io, RESET, bit, 0) && field(io, GATE, bit, 0) &&
           field(io, GATE, bit, bit) && write32(io, 0x20002030, 1) &&
           field(io, RESET, bit, bit) && write32(io, PAD0 + 56, 3) &&
           write32(io, 0x20040000, 0x1103) && write32(io, 0x20040004, 0xf000f) &&
           write32(io, 0x2004000c, 1) && io->fence(io->context);
}

bool spv_boot_controls(const struct spv_io *io)
{
    uint32_t v;
    return read32(io, PAD0 + 12, &v) && v == 16 && read32(io, PAD0 + 16, &v) && v == 16 &&
           read32(io, PAD0 + 20, &v) && v == 0xd0 && read32(io, PAD0 + 56, &v) && v == 3;
}
bool spv_controls_low(const struct spv_io *io)
{
    uint32_t v;
    return read32(io, PAD0 + 12, &v) && v == 16 && read32(io, PAD0 + 16, &v) && v == 16 &&
           read32(io, PAD0 + 20, &v) && v == 0xd0 && read32(io, PAD0 + 56, &v) && v == 16;
}
/* Read back both internal clocks before reset release and before DMA ownership. */
bool spv_ports_held(const struct spv_target *t)
{
    const struct spv_io *io = &t->io;
    uint32_t v;
    unsigned pin = 0;
    if (t->ring->coax.enabled) pin = 6;
    if (!t->pair || !t->pair->pcm.hz)
        return false;
    const unsigned expected = t->pair->pcm.asp_clock;
    return ((t->ring->digital.dma == DMA_FREE && !t->ring->blocks)
            || (t->pair && t->pair->restart && t->ring->digital.dma == DMA_ACTIVE &&
                !t->ring->disable_requested && spv_silence_confirmed(t->ring))
            ) &&
           t->ring->digital.serial == DIGITAL_READY &&
           read32(io, PAD0 + 12, &v) && v == 16 && read32(io, PAD0 + 16, &v) && v == 16 &&
           read32(io, PAD0 + 20, &v) && v == 0xd0 && read32(io, PAD0 + 56, &v) && v == 0x210 &&
           read32(io, PAD22, &v) && v == pin && read32(io, ASP_CLOCK, &v) && v == expected &&
           read32(io, ASP1_CLOCK, &v) && v == spv_asp1_clock(t->pair);
}
bool spv_board_prepare(const struct spv_io *io, const struct first_board *b,
                       struct first_observation *o)
{
    if (!io || !io->read || !io->write || !io->fence || !o || !b || !b->owned ||
        (!b->experiment && (!b->isolated || !b->watchdog)) || !b->usb_access || !b->fifo ||
        !b->local_xip || !b->ticks_per_us || b->ticks_per_us > 1000)
        return false;
    if (b->cycle_trace != (b->cycle_clock != NULL) ||
        (b->cycle_trace && (b->hid_trace == b->bench_audio || !b->experiment ||
                            b->ticks_per_us != CYCLE_SCALE || !b->cycle_clock->read)))
        return false;
    if (b->xti_mode != SPV_CLOCK_SEQUENCE)
        return false;
    *o = (struct first_observation){0};
    bool ok = write32(io, PAD0 + 12, 16) && pause_ms(io, b) && write32(io, PAD0 + 16, 16) &&
              boot_uart(io) && write32(io, PAD0 + 20, 16) && field(io, PAD0 + 20, 0xc0, 0xc0) &&
              spv_boot_controls(io);
    if (!ok)
        return false;
    spv_trace(io, LOW_PADS);
    if (!identity(io, b, o, 17))
        return false;
    spv_trace(io, TRIM_DONE);
    if (!identity(io, b, o, 1))
        return false;
    spv_trace(io, ID_DONE);
    if (b->xti_mode && (!b->experiment || !b->bench_audio || b->xti_mode > CLOCK_BIAS))
        return false;
    if (b->experiment)
        b->experiment->xti.mode = b->xti_mode;
    spv_xti_capture(io, b->experiment, XTI_INHERITED);
    if (!clocks(io, b) || !io->fence(io->context))
        return false;
    spv_xti_capture(io, b->experiment, XTI_PREPARED);
    return true;
}

/* Only explicit OMEL extension reads touch the machine timer. No
 * conversion or calibration from these observations affects startup. */
static bool diagnostic_sample(void *ctx, uint32_t *cycles, uint64_t *ticks)
{
    const struct spv_target *t = ctx;
    const struct spv_bus raw = {.ctx = t->io.context, .read = t->io.read};
    *cycles = t->binding.cycle_clock->read();
    return spv_time(&raw, ticks);
}
/* Volatile selection only before the first stream. The same USB pump
 * serializes this callback and admission to the pair state machine. */
static bool select_clock_case(void *ctx, uint8_t mode)
{
    struct spv_target *t = ctx;
    if (!t || !t->ring || !t->pair || !t->binding.experiment || t->download ||
        t->usb.app.usb.live.alt || !t->usb.app.usb.live.configuration || t->usb.app.usb.suspended ||
        t->ring->digital.dma != DMA_FREE || t->ring->blocks || t->pair->phase != PAIR_OFF ||
        !t->pair->bench_audio || t->pair->fault || t->pair->experiment != CLOCK_BASE ||
        (mode != CLOCK_POWER_LAST && mode != CLOCK_DIV_ORDER && mode != CLOCK_KEEP_RCO))
        return false;
    struct timbre_hardware *h = t->binding.experiment;
    if (h->xti.mode != CLOCK_BASE || h->xti.attempted != 7 || h->xti.valid != 7)
        return false;
    h->xti.mode = mode;
    t->pair->experiment = mode;
    h->select_clock = NULL;
    return true;
}
#ifdef __riscv
#include "stack_mark.h"
/* Seed once on the cold polling path with interrupts masked. Using the
 * current SP as an exclusive upper bound excludes all live frames. */
static unsigned seeded;
static inline unsigned unused_stack(void)
{
    uintptr_t top;
    __asm__ volatile("mv %0, sp" : "=r"(top) :: "memory");
    return (unsigned)(top-MARK_BASE);
}
#endif

bool spv_first_start(struct spv_target *t, const struct spv_io *io, const struct first_board *b,
                     struct first_observation *o, struct spv_ring *r, struct spv_ring_plan *p,
                     struct spv_pair *pair)
{
    if (!t || !b || (b->bench_audio && (!b->experiment || !pair)) ||
        (b->experiment && pair && !b->bench_audio) || t->initialized || !r || !p ||
        !spv_board_prepare(io, b, o))
        return false;
#ifdef __riscv
    unsigned room = unused_stack();
    if (!seeded && mark_seed((volatile uint32_t *)MARK_BASE, room))
        seeded = room;
#endif
    if (b->experiment) {
        spv_trace(io, BOARD_READY);
        b->experiment->processor = o->processor;
        b->experiment->alternate = o->alternate;
        b->experiment->trim[0] = o->trim[0];
        b->experiment->trim[1] = o->trim[1];
        b->experiment->scale = b->ticks_per_us;
        b->experiment->stage = PROBE_CLOCK;
        b->experiment->probe_error = NO_DIGITAL_CLOCK;
        b->experiment->pads = 1;
    }
    struct spv_binding policy = {.experiment = b->experiment,
                                 .class_two = b->class_two,
                                 .journal = b->journal,
                                 .banks = b->banks,
                                 .ticks_per_us = b->ticks_per_us,
                                 .fifo_bytes = FIFO_RESERVATION,
                                 .isolated = b->isolated,
                                 .core_accessible = b->usb_access,
                                 .watchdog_margin = b->watchdog,
                                 .inherited_clocks = b->local_xip,
                                 .measure_service = true,
                                 .volatile_editor = true,
                                 .tolerate_phy_inference = true,
                                 .ordered_dataend = b->ordered_status};
    struct timbre_board board = {.qualified = b->owned,
                                 .manufacturer = "FiiO",
                                 .product = "SNOWSKY MELODY",
                                 .serial = b->serial};
    /* One controller. Keep the decoded string alive through bus resets. */
    static char identity[17];
    if (!board.serial && timbre_serial_decode(serial_id.record, identity) && identity[0])
        board.serial = identity;
    policy.cycle_clock = b->cycle_clock;
    policy.software_download = b->cycle_trace && b->bench_audio;
    if (b->hid_trace) {
        if (!b->experiment || pair || b->bench_audio)
            return false;
        b->experiment->hid_trace = b->cycle_trace ? 2 : 1;
        if (b->cycle_trace) {
            b->experiment->sample = diagnostic_sample;
            b->experiment->sample_ctx = t;
        }
#ifdef __riscv
        b->experiment->window = (uint8_t)*(volatile uint32_t *)0x13ef94;
#endif
        b->experiment->stage = PROBE_NONE;
        b->experiment->probe_error = NO_PROBE_ERROR;
        policy.volatile_editor = false;
        return spv_start(t, io, &policy, &board);
    }
    *p = (struct spv_ring_plan){
        .clock = {.timers_exclusive = b->owned},
        .serial = {32, 49152000, b->owned,
                   b->serial_verified &&
                       (!b->experiment || (b->pullups_safe && b->converters_powered))},
        .dma = {.unit = COUNT_BYTES,
                .exclusive_quiescent = b->owned,
                .coherent_local_ram = b->dma_verified},
        .remaining = BYTES_LEFT_MINUS_ONE,
        .prefetch_bytes = 192,
        .publication_us = 625,
        .circular_source = b->dma_verified,
        .isolated_sink = b->isolated || (b->experiment && spv_boot_controls(io))};
#ifdef __riscv
    /* Early admission before attachment. An invalid filter or sensor leaves
     * the playback personality alone. Without a headset it also attaches
     * for playback only, but keeps watching for one. */
    if (b->experiment && b->experiment->accessory_valid &&
        spv_adc_stage_local(true,rx_storage.table,sizeof rx_storage.table)) {
        rx_scheduler=(struct adc_scheduler){
            .memory=&rx_storage, .address=(uint32_t)(uintptr_t)&rx_storage,
            .slot=(const volatile uint8_t *)timbre_adc_table};
        policy.microphone=&rx_scheduler;
        policy.mic_automatic=true; /* the host decides which apps record */
        policy.accessory_valid=true;
        policy.accessory_raw=b->experiment->accessory_raw;
        board.mic_bound=true;
    }
#endif
    if (!spv_start_serial(t, io, &policy, &board, r, p))
        return false;
    if (t->ring && pair) {
        t->usb.app.usb.service.converter_loss = SPV_FIXED_LOSS;
        t->usb.app.converter_loss = SPV_FIXED_LOSS;
        t->usb.app.pair_quiet = true;
        if (b->bench_audio) {
            /* The cold probe already owns this bus. Retain its raw ID and
             * revision bytes for comparison across the streaming reset. */
            if (b->experiment->stage != PROBE_DIGITAL || r->digital.wire != DIGITAL_READY)
                return false;
            *pair = (struct spv_pair){.bench_audio = true, .experiment = b->xti_mode};
            pair->transport_probe = b->transport_probe;
            if (b->xti_mode != SPV_CLOCK_SEQUENCE || !pair->transport_probe)
                return false;
            b->experiment->timed_probe = true;
            b->experiment->gate_probe = true;
            b->experiment->start_probe = true;
            pair->follow.quiet_us = 12000;
            b->experiment->follow.quiet_us = 12000;
            t->pair = pair;
            if (t->usb.app.usb.service.editor) {
                pair->dre_experiment = b->dre_experiment;
                t->usb.editor.converter_options = 8 | 32 | (b->dre_experiment ? 16 : 0);
                pair->binding.high_range_qualified = b->high_range_qualified;
                t->usb.editor.range_mask = b->high_range_qualified ? 3 : 1;
                if (!b->high_range_qualified) t->usb.editor.high_range = false;
            }
            b->experiment->clock_ctx = t;
            t->usb.uart_owner = t;
            if (b->xti_mode == CLOCK_BASE) {
                b->experiment->select_clock = select_clock_case;
                b->experiment->clock_ctx = t;
            }
            b->experiment->bench_audio = 1;
            b->experiment->loss = TIMBRE_START_LOSS;
            if (b->journal) (void)spv_journal_attach(t, b->journal);
            return true;
        }
        t->pair = pair;
        const struct spv_wire_plan wire = {24000000, b->owned, b->pullups_safe,
                                           b->converters_powered};
        if (!b->pullups_safe || !b->converters_powered || pair->phase != PAIR_OFF || pair->fault ||
            !pair->binding.inhibit || !pair->binding.inhibit(pair->binding.ctx, true) ||
            !spv_wire_start(&r->digital, &wire) || !write32(io, PAD0 + 140, 0x210))
            spv_pair_abort(t, UNSAFE);
    }
    return true;
}

/* Post-switch ratio only. Nominal 360 MHz is the reference assumption.
 * Reject a fractional scale outside 1% rather than guessing its divider. */
unsigned spv_measure_scale(const struct spv_io *io, uint32_t (*cycles)(void),
                           struct timbre_hardware *h)
{
    const struct spv_bus bus = {.ctx = io->context, .read = io->read};
    unsigned previous = 0;
    for (unsigned pass = 0; pass < 2; pass++) {
        uint64_t start, end;
        spv_trace(io, pass ? TIMER_RATIO : TIMER_READ);
        if (!spv_time(&bus, &start))
            return 0;
        uint32_t origin = cycles(), delta = 0;
        for (unsigned i = 0; i < 1000000 && delta < 720000; i++)
            delta = cycles() - origin;
        bool read_ok = spv_time(&bus, &end);
#ifdef __riscv
        volatile uint32_t *sample = (volatile uint32_t *)0x13efa0 + 3 * pass;
        sample[0] = pass + 1;
        sample[1] = delta;
        sample[2] = read_ok ? (uint32_t)(end - start) : UINT32_MAX;
#endif
        if (delta < 720000 || delta > 730000 || !read_ok || end - start > 2100000)
            return 0;
        if (!pass) {
            h->first_cycles = delta;
            h->first_ticks = (uint32_t)(end - start);
        }
        h->cycles = delta;
        h->ticks = (uint32_t)(end - start);
        unsigned scaled = h->ticks * 360;
        unsigned candidate = (scaled + delta / 2) / delta;
        unsigned ideal = candidate * delta;
        if (!candidate || candidate > 1000 || scaled < ideal - ideal / 100 ||
            scaled > ideal + ideal / 100 || (pass && previous != candidate))
            return 0;
        h->timer_passes = (uint8_t)(pass + 1);
        previous = candidate;
    }
    spv_trace(io, TIMER_READY);
    return previous;
}

static void metric(uint8_t *p, uint32_t n)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(n >> (8 * i));
}

/* No register reads here. In particular never sample destructive status for a client. */
bool spv_read_session(const struct timbre_hardware *hw, unsigned page, uint8_t *out)
{
    const struct spv_target *t = hw->clock_ctx;
    if (page==103) {
        if (!t || t->binding.experiment!=hw || !t->binding.microphone ||
            !t->binding.ticks_per_us || t->binding.ticks_per_us>1000) return false;
        const struct adc_scheduler *s=t->binding.microphone;
        out[0]=1;
        out[1]=103;
        out[2]=(uint8_t)s->phase;
        out[3]=s->failure;
        metric(out+4,t->usb.app.usb.mic.epoch);
        metric(out+8,s->packets);
        metric(out+12,s->late);
        metric(out+16,s->stream.corrections);
        metric(out+20,(uint32_t)s->stream.last_delta);
        metric(out+24,s->peak_cycles);
        metric(out+28,s->stream.max_poll_us);
        out[32]=(uint8_t)t->binding.ticks_per_us;
        out[33]=(uint8_t)(t->binding.ticks_per_us>>8);
        return true;
    }
    if (!hw->bench_audio || hw->select_clock || !t || !t->pair || !t->ring ||
        t->binding.experiment != hw || page < 52 || (page > 89 && page < 92) || page == 103 ||
        page > 105)
        return false;
    const struct stop_record *r = &t->pair->stop;
    const struct timbre_audio *a = &t->usb.app.runtime.audio;
    out[0] = 1;
    out[1] = (uint8_t)page;
    if (page == 102) {
        metric(out+2,t->stream.generation);
        const struct timbre_pipe *pipe=&t->usb.app.pipe;
        const struct spv_pair *pair=t->pair;
        out[0]=2;
        out[6]=(uint8_t)(pipe->dop | pipe->dop_ready<<1);
        memset(out+7,0,27);
        if (pair && pair->dsd) {
            out[7]=pair->dsd_seen;
            memcpy(out+8,pair->dsd_status,2);
            memcpy(out+10,pair->dsd_loss,4);
        }
        metric(out+14,pipe->dop_bad);
        return true;
    }
    if (page == 101) {
        if (!t->buttons_ready || !t->keys.contacts || !t->button_log.stable ||
            t->keys.generation!=t->usb.app.usb.generation) return false;
        metric(out+2,t->button_log.low);
        metric(out+6,t->button_log.high);
        metric(out+10,t->button_log.stable);
        metric(out+14,t->button_log.scans);
        metric(out+18,t->keys.last);
        metric(out+22,t->keys.generation);
        return true;
    }
    if (page == 99) {
        const struct application *app=&t->usb.app;
        const struct timbre_consumer *k=&app->usb.keys;
        out[2]=(uint8_t)(t->buttons_ready | (t->keys.armed<<1) | (t->keys.local<<2) |
                         (k->inflight<<3) | (k->release<<4) |
                         ((k->inflight && app->key_late)<<5) | (t->keys.extended<<6));
        out[3]=t->keys.contacts;
        out[4]=t->button_log.action;
        out[5]=t->button_log.slot;
        metric(out+6,t->button_log.gestures);
        metric(out+10,t->button_log.last_ms);
        metric(out+14,t->button_log.scans);
        metric(out+18,t->button_log.invalid);
        metric(out+22,k->ticket);
        metric(out+26,app->lost_keys);
        metric(out+30,app->usb.generation);
        return true;
    }
    if (page == 97) {
        if (!hw->accessory_polls) return false;
        out[2] = hw->accessory_valid;
        out[3] = hw->accessory_valid && headset_candidate(hw->accessory_raw);
        metric(out+4, hw->accessory_raw);
        metric(out+8, hw->accessory_polls);
        return true;
    }
    if (page == 100) {
        if (!t->rx_stats.shortage_seen) return false;
        metric(out+2,t->stream.generation);
        metric(out+6,t->rx_stats.shortage_packet);
        metric(out+10,t->rx_stats.packets);
        metric(out+14,t->rx_stats.shortage_age);
        metric(out+18,t->rx_stats.shortage_service);
        metric(out+22,t->rx_stats.shortage_lead);
        metric(out+26,t->rx_stats.shortage_queued);
        out[30]=t->rx_stats.shortage_phase;
        out[31]=t->stream.last_pcm!=t->rx_stats.shortage_pcm;
        out[32]=out[33]=0;
        return true;
    }
    if (page == 98) {
        metric(out+2, t->stream.generation);
        metric(out+6, app_interval_us(&t->usb.app));
        for (unsigned i = 0; i < 2; ++i) {
            metric(out+10+12*i, t->pass[i].count);
            metric(out+14+12*i, t->pass[i].peak);
            metric(out+18+12*i, t->pass[i].at_limit);
        }
        return true;
    }
    if (page == 96) {
#ifdef __riscv
        if (!seeded || t->usb.app.usb.live.alt || t->usb.app.draining)
            return false;
        unsigned room = unused_stack(), untouched = 0;
        if (room > MARK_SIZE) return false;
        bool ok = mark_count((const volatile uint32_t *)MARK_BASE,
                             room < seeded ? room : seeded, &untouched);
        metric(out+2, ok);
        metric(out+6, MARK_SIZE);
        metric(out+10, ok ? MARK_SIZE-MARK_GUARD-untouched : 0);
        metric(out+14, untouched);
        metric(out+18, MARK_GUARD);
        return true;
#else
        return false;
#endif
    }
    if (page == 95) {
        metric(out+2, t->stream.generation);
        metric(out+6, t->rx_stats.first_packet);
        metric(out+10, t->rx_stats.first_gap);
        metric(out+14, t->rx_stats.first_phase);
        metric(out+18, t->rx_stats.first_reg);
        metric(out+22, t->rx_stats.first_csr);
        metric(out+26, t->rx_stats.first_usb);
        metric(out+30, t->rx_stats.first_ring);
        return true;
    }
    if (page == 94) {
        const struct spv_load *l = &t->completed;
        metric(out+2, t->stream.generation);
        metric(out+6, l->wall);
        metric(out+10, l->frames);
        metric(out+14, l->packet);
        metric(out+18, l->dsp);
        metric(out+22, l->ring-l->render);
        metric(out+26, l->ten);
        metric(out+30, l->plain);
        return true;
    }
    if (page == 93) {
        const struct spv_load *l = &t->completed;
        metric(out+2, t->stream.generation);
        metric(out+6, l->wall);
        metric(out+10, l->usb);
        metric(out+14, l->ring);
        metric(out+18, l->render);
        metric(out+22, l->productive);
        metric(out+26, l->frames);
        metric(out+30, l->peak);
        return true;
    }
    if (page == 104 || page == 105) {
        /* Settings banks. Raw results of the last ROM calls, uninterpreted. */
        const struct spv_journal *j = t->journal;
        if (!j) return false;
        if (page == 104) {
            out[2] = (uint8_t)j->binding.mode;
            out[3] = (uint8_t)j->found;
            out[4] = j->rom.store.damaged;
            out[5] = (uint8_t)(j->known | j->skipped << 1 | j->failed << 2 | j->saved << 3);
            out[6] = j->faults;
            out[7] = (uint8_t)j->rom.store.phase;
            metric(out + 8, j->rom.completed);
            for (unsigned i = 0; i < 3; ++i) metric(out + 12 + 4 * i, j->rom.cycles[i]);
            metric(out + 24, j->settings.generation);
        } else {
            for (unsigned i = 0; i < 8; ++i)
                metric(out + 2 + 4 * i, j->rom.seen[i / 3][i % 3]);
        }
        return true;
    }
    if (page == 96 || page == 98) return false;
    if (page == 92) {
        metric(out+2, t->stream.generation);
        metric(out+6, t->rx_stats.packets);
        metric(out+10, t->rx_stats.bytes);
        metric(out+14, t->rx_stats.overrun);
        metric(out+18, t->rx_stats.data_error);
        metric(out+22, t->rx_stats.gaps);
        metric(out+26, t->rx_stats.csr);
        metric(out+30, t->ring->timing.rate);
    } else if (page == 52) {
        metric(out + 2, r->start);
        metric(out + 6, r->elapsed);
        metric(out + 10, r->blocks);
        out[14] = r->cause;
        out[15] = r->terminal;
        out[16] = r->phase;
        out[17] = r->chip;
        out[18] = r->overflow;
        out[19] = t->reset_attempted;
        for (unsigned c = 0; c < 2; ++c) {
            unsigned i = 20 + 6 * c;
            out[i] = r->mask[c];
            out[i+1] = r->power[c];
            out[i+2] = r->stale[c];
            out[i+3] = r->last[c];
            out[i+4] = (uint8_t)r->count[c];
            out[i+5] = (uint8_t)(r->count[c] >> 8);
        }
        out[32] = (uint8_t)t->pair->shutdown;
        out[33] = t->ring->disable_requested;
    } else if (page <= 84) {
        unsigned c = (page - 53) / 16, offset = (page - 53) % 16 * 32;
        for (unsigned i = 0; i < 32; ++i)
            out[i+2] = offset+i < r->count[c] ? r->samples[c][offset+i] : 0;
    } else if (page == 89) {
        metric(out + 2, r->start);
        metric(out + 6, r->rail_us[0]);
        metric(out + 10, r->rail_us[1]);
        out[14] = r->terminal == SERIAL_PARKED;
        out[15] = 1; /* Post-stop converter reset and DMA retirement supported. */
        out[16] = (uint8_t)t->exit_step;
        out[17] = t->exit_failed;
        out[18] = t->exit_reason;
        metric(out + 19, t->exit_before);
        metric(out + 23, t->exit_raw);
        metric(out + 27, t->exit_pending);
    } else if (page == 88) {
        metric(out + 2, r->start);
        out[6] = r->asp_valid;
        for (unsigned c = 0; c < 2; ++c) {
            unsigned i = 7 + c * 4;
            out[i] = r->asp[c][0];
            out[i+1] = r->asp[c][1];
            out[i+2] = r->mute[c];
            out[i+3] = r->old_power[c];
        }
        out[15] = 14; /* EP7, pump and DSP observations on pages 92-94 */
        if (t->reader_fault.rate) {
            out[15] |= 1;
            metric(out + 16, t->reader_fault.rate);
            metric(out + 20, t->reader_fault.generation);
            metric(out + 24, t->reader_fault.ahead);
            metric(out + 28, t->reader_fault.queued);
            out[32] = t->reader_fault.bits;
            out[33] = t->reader_fault.phase;
        }
    } else if (page == 87) {
        metric(out + 2, r->start);
        for (unsigned c = 0; c < 2; ++c) {
            metric(out + 6 + 12*c, r->request_us[c]);
            metric(out + 10 + 12*c, r->first_us[c]);
            metric(out + 14 + 12*c, r->done_us[c]);
        }
        metric(out + 30, r->asp_us);
    } else if (page == 85) {
        metric(out + 2, t->stream.generation);
        metric(out + 6, t->stream.muted);
        metric(out + 10, t->stream.starvation);
        metric(out + 14, t->stream.delayed);
        metric(out + 18, a->underruns - t->stream.under_base);
        metric(out + 22, a->overruns - t->stream.over_base);
        metric(out + 26, t->stream.low);
        metric(out + 30, t->stream.high);
    } else {
        metric(out + 2, t->stream.generation);
        metric(out + 6, t->stream.max_gap);
        metric(out + 10, t->stream.max_render);
        metric(out + 14, t->binding.ticks_per_us);
        metric(out + 18, t->ring->ahead);
        metric(out + 22, a->used);
        metric(out + 26, t->stream.max_pcm_gap);
        out[30] = (uint8_t)t->ring->quiet_consumed;
        out[31] = (uint8_t)(t->ring->quiet_consumed >> 8);
        out[32] = (uint8_t)t->ring->quiet_published;
        out[33] = (uint8_t)(t->ring->quiet_published >> 8);
    }
    return true;
}
