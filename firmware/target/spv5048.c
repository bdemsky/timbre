// SPDX-License-Identifier: GPL-3.0-only
#include "first.h"
#include "cold.h"
#include "usb_bus.h"
#include "trace.h"

static struct spv_target state;
static struct spv_ring ring;
static struct spv_ring_plan plan;
static struct first_observation observation;
static struct spv_pair pair;
static struct timbre_hardware diagnostics;
static struct spv_cycle_clock counter;
extern bool spv_switch_local(void);

#include "journal.h"
static struct spv_journal journal;
extern const uint8_t spv_island[], spv_island_end[];

/* One polling hart. No interrupt may fetch from flash during a ROM call. */
static bool banks_idle(void *context)
{
    uint32_t enabled, status;
    (void)context;
    __asm__ volatile("csrr %0, mie\n csrr %1, mstatus" : "=&r"(enabled), "=r"(status) :: "memory");
    return !enabled && !(status & 8);
}
/* The routines replace flash reads, so prove that their copy is intact. */
static bool banks_acquire(void *context)
{
    const volatile uint8_t *copy = (const volatile uint8_t *)4096;
    for (unsigned i = 0; spv_island + i != spv_island_end; ++i)
        if (copy[i] != spv_island[i]) return false;
    return banks_idle(context);
}
static void banks_release(void *context)
{
    (void)context;
}
static const struct spv_journal_binding banks = {
    .policy = {.idle = banks_idle, .layout_version = 1, .owned_mask = 3, .direct_read = true,
               .mutation_qualified = true, .preserve_on_update = true, .seal_qualified = true,
    },
    .acquire = banks_acquire, .release = banks_release, .mode = JOURNAL_AUTOMATIC,
    /* Outside BSS and below the stack. Whether a restart keeps it is unknown. */
    .restarts = (volatile uint32_t *)0x13eff0};

/* The review variant is linkable. No physical credentials are supplied. */
void spv5048_candidate(const struct first_board *board, const struct pair_binding *binding)
{
    const struct spv_io io = spv_mmio();
    spv_trace(&io, ENTERED_C);
    uint32_t word;
    if (!board || !board->local_xip || !board->owned ||
        (!board->experiment && (!board->isolated || !board->watchdog)) ||
        (board->experiment && binding) || !board->usb_access || !board->fifo ||
        (!board->experiment && !board->ticks_per_us) || board->ticks_per_us > 1000 ||
        !io.read(NULL, HEADER_ALIAS + 12, WORD, &word) || word != 0x4f414d41 || !spv_switch_local())
        return;
    spv_trace(&io, CLOCK_SWITCHED);
#ifdef __riscv
    /* SRAM is random after power-up and stale after a restart. Nothing has
     * used a static variable yet. The linker scripts check the end. */
    for (volatile uint32_t *p = (volatile uint32_t *)0x102000; p != (volatile uint32_t *)0x118000; ++p)
        *p = 0;
#endif
    struct first_board configured = *board;
    if (configured.experiment) {
        *configured.experiment = (struct timbre_hardware){0};
        if (configured.cycle_trace) {
            if (configured.hid_trace == configured.bench_audio || binding)
                return;
            spv_trace(&io, CYCLE_CHECK);
            if (!spv_cycle_begin(&counter, spv_machine_cycles))
                return;
            configured.cycle_clock = &counter;
            configured.ticks_per_us = CYCLE_SCALE;
            spv_trace(&io, CYCLE_RUNNING);
        } else
            configured.ticks_per_us = spv_measure_scale(&io, spv_cycles, configured.experiment);
        if (!configured.ticks_per_us)
            return;
    }
    state = (struct spv_target){0};
    ring = (struct spv_ring){0};
    pair = (struct spv_pair){0};
    if (binding)
        pair.binding = *binding;
    struct spv_indicator led = {0};
    uint32_t last_led = 0;
    if (spv_first_start(&state, &io, &configured, &observation, &ring, &plan,
                        configured.experiment && !configured.bench_audio ? NULL : &pair))
        while (spv_pump(&state) || spv_recovering(&state)) {
            if (state.elapsed_ms-last_led >= 10) {
                last_led = state.elapsed_ms;
                spv_status_led(&state,&led,last_led);
            }
        }
#ifdef __riscv
    /* Repurpose the LED cache only once polling has permanently ended. */
    unsigned path = state.usb.failed_path ? state.usb.failed_path : 7;
    if (path == 1) {
        volatile uint8_t *saved = (volatile uint8_t *)0x13efe0;
        for (unsigned i = 0; i < 8; ++i)
            saved[i] = state.usb.app.usb.setup[i];
        saved[8] = state.csr0;
        path |= spv_control_code(&state.usb) << 8;
    }
    *(volatile uint32_t *)0x13ef9c = path;
#endif
}
#ifdef __riscv
_Static_assert(__builtin_offsetof(struct first_board, class_two) == 34, "audit adaptive default");
_Static_assert(__builtin_offsetof(struct first_board, xti_mode) == 23, "audit XTI mode");
_Static_assert(__builtin_offsetof(struct first_board, high_range_qualified) == 32, "audit output range");
_Static_assert(__builtin_offsetof(struct first_board, dre_experiment) == 33, "audit DRE grant");
#endif
_Static_assert(__builtin_offsetof(struct first_board, cycle_trace) == 6, "audit timebase");
_Static_assert(__builtin_offsetof(struct first_board, bench_audio) == 4, "audit board flag");
/* Build-time bench option only. Exclusive domains and pin functions
 * inferred from testing. No analog qualification supplied. */
const struct first_board timbre_board = {
    .class_two = true,
    .journal = &journal,
    .banks = &banks,
    .bench_audio = true,
    .cycle_trace = true,
    .transport_probe = true,
    .xti_mode = SPV_CLOCK_SEQUENCE,
    .owned = true,
    .usb_access = true,
    .fifo = true,
    .local_xip = true,
    .ordered_status = true,
    .serial_verified = true,
    .dma_verified = true,
    .pullups_safe = true,
    .converters_powered = true,
    /* Sent to both converters while the outputs are still off. */
    .dre_experiment = true,
    /* Nominal 2 V as well as 1 V. Always 1 V again after power-up. */
    .high_range_qualified = true,
    .experiment = &diagnostics};
void spv5048_application(void)
{
    spv5048_candidate(&timbre_board, NULL);
}
