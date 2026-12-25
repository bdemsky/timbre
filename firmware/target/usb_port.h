// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_USB_PORT_H
#define TIMBRE_USB_PORT_H
#include "timbre/usb.h"
#include "application.h"

/* No default bus, live addresses or physical
 * approvals are supplied by this interface. Widths are in bytes. */
enum spv_width { BYTE = 1, HALF = 2, WORD = 4 };
enum spv_fact {
    OUTPUT_POLICY_OK,
    INHERITED_CLOCKS,
    CORE_ACCESS,
    TIMER_SCALE,
    WATCHDOG_MARGIN,
    SERVICE_MARGIN,
    IRQ_CONTEXT,
    EVENT_RULES,
    FIFO_LAYOUT,
    GROUPED_WRITES,
    RESET_COMPLETE,
    PHY_STABLE,
    FLUSH_COMPLETE,
    RESET_DELIVERY,
    HIGH_SPEED,
    EVENTS_DRAINED,
    DETACH_SAFE
};
enum spv_stage { USB_COLD, USB_WAIT_RESET, USB_WAIT_SPEED, USB_ONLINE, USB_FAILED };
/* Single polling owner. The low counter must be observed at least once
 * per wrap. No interrupt writer and no 64-bit hardware CSR assumption. */
struct spv_cycle_clock {
    uint32_t (*read)(void);
    uint32_t last;
    uint64_t elapsed;
};
enum { CYCLE_SCALE = 360 };
bool spv_cycle_begin(struct spv_cycle_clock *, uint32_t (*)(void));
struct spv_bus {
    void *ctx;
    bool (*read)(void *, uint32_t, enum spv_width, uint32_t *);
    bool (*write)(void *, uint32_t, enum spv_width, uint32_t);
    bool (*known)(void *, enum spv_fact);
    bool (*fence)(void *);
    /* Independent evidence, never synthesized from CSR0 RX-ready clear.
     * Pop the oldest completed setup ticket or zero if none is proven.
     * Success alongside RX requires proof that status preceded the new
     * setup. Tickets survive reset monotonically and never wrap. */
    uint32_t (*status)(void *, bool *success);
    bool (*pending)(void *);
    uint32_t ticks_per_us, fifo_bytes;
    /* Independent binding operations. No inferred clear/flush writes. */
    bool (*recover_stall)(void *);
    /* Certify all remaining FIFO contents belong to the new generation. */
    bool (*retire_endpoints)(void *, uint32_t old_generation, uint32_t new_generation);
    /* Drain n bytes at the current FIFO position. Queue wrap may use
     * two consecutive calls with one RX acknowledgement after both. */
    bool (*pcm_packet)(uint8_t *, unsigned);
    bool polling, reservation_limits, strict_cutover;
    /* EP7 only. Unpack S16/S24/S32 into reserved queue slots, without
     * committing them or acknowledging the endpoint. */
    bool (*pcm_expand)(struct timbre_frame *, unsigned, unsigned, unsigned);
    bool native_reads; /* Set only by the native polling owner. */
    /* Owner's tracked USB index. A null pointer keeps injected writes. */
    uint8_t *native_index;
    /* Same four ordered preconditions as the generic event loop. */
    bool (*poll_ready)(void *);
    const struct spv_io *trace_io;
    struct spv_cycle_clock *cycle_clock;
    bool class_two; /* Cold attachment only. Zero retains adaptive mode. */
    /* A valid settings record to restore instead of the linked one. */
    const uint8_t *saved;
};
struct spv_usb;
/* Single-hart mailbox. Only an installed one-shot interrupt binding
 * can open this window. The polling board leaves the hook null. */
struct spv_capture {
    bool (*window)(struct spv_usb *, bool enable);
    volatile uint32_t produced, consumed;
    volatile bool armed, failed;
    uint32_t generation;
    unsigned length, csr;
    _Alignas(4) uint8_t bytes[APP_PACKET_MAX];
};
struct spv_usb {
    struct {
        struct timbre_class_control binding;
        enum { CLASS_IDLE, CLASS_PENDING, CLASS_SENT, CLASS_ACK, CLASS_DETACHED } phase;
        uint32_t generation, since;
        uint8_t token[8], wanted;
        bool reply_owned;
    } change;
    struct spv_capture capture;
    struct spv_target *uart_owner;
    bool render_checked;
    bool gpio_owned;
    struct spv_bus bus;
    struct application app;
    struct port audio;
    struct timbre_editor editor;
    uint32_t key_ticket;
    bool playback, io_fault;
    enum spv_stage state;
    uint32_t ticket, deferred_tx, deferred_rx, deferred_bus, ms;
    uint32_t waiting_ticket, waiting_ms, reset_ms;
    bool control_serviced;
    bool pending_setup, sampled_power;
    uint32_t headset_raw; /* confirmed before a planned disconnect, else 0 */
    bool speed_committed, full_speed_only;
    uint8_t reset_power;
    bool saw_setup;
    uint8_t failed_path, control_failure;
    /* EP1 answered register reads but its status was inconsistent. Never
     * submit or flush it again in this attachment. Other endpoints live. */
    bool mic_quarantined;
    unsigned offset, requested;
    bool busy, queued, tx_owned, rx_wait, irq_live, exposed;
    bool stuck_source, mask_requested, detach_requested;
    _Alignas(4) uint8_t rx[64], tx[64];
};
/* Call only under the serialized bus owner, outside IRQ dispatch. A
 * successful arm requires fresh ADC buffers and an applied hardware format. */
bool spv_mic_silence(struct spv_usb *, uint32_t epoch, unsigned *fraction);
bool spv_mic_arm(struct spv_usb *, uint32_t epoch, struct mic_format applied);
bool spv_mic_prime(struct spv_usb *);
bool spv_mic_submit(struct spv_usb *, uint32_t epoch, const int32_t *pcm24, unsigned frames);
bool spv_mic_revoke(struct spv_usb *);
bool spv_mic_sense(struct spv_usb *, uint32_t ms, bool valid, uint32_t raw, bool *reattach);
/* Caller supplies zeroed cold storage. No reuse after a failure.
 * Attach and IRQ entry require exclusive serialized access. */
bool spv_attach(struct spv_usb *, const struct spv_bus *, const struct timbre_board *);
/* Separate, injected playback personality. Never selected by cold entry. */
bool spv_attach_player(struct spv_usb *, const struct spv_bus *, const struct port *);
/* Opt into the injected editor once, serialized before the first reset.
 * Optional journal and preferences must outlive the connection. On failure
 * the read-only service remains available. */
bool spv_editor(struct spv_usb *, const struct timbre_storage *, struct timbre_settings *);
/* USB class wanted by the record that spv_editor will restore. Descriptors
 * must be chosen before attachment. */
bool spv_saved_class_one(const uint8_t *saved);
/* Deliver one timer, key, audio or completion event. A true return can
 * include contained audio failure. False rejects delivery or fails USB. */
bool spv_audio_event(struct spv_usb *, const struct input_event *);
/* Handle one delivered source under exclusive ownership. Failed servicing
 * requests masking and detachment where safe. Never re-enter. */
bool spv_usb_irq(struct spv_usb *, uint32_t now_ms);
/* Sample a coherent timer. On failure leave the caller's output intact. */
bool spv_time(const struct spv_bus *, uint64_t *ticks);
/* Raw bounded transfer on a selected endpoint. False may represent a
 * partial transfer, so the caller must abandon this endpoint generation. */
bool spv_fifo(const struct spv_bus *, unsigned ep, bool input, uint8_t *bytes, unsigned n);
/* Compute the next control packet size and whether DATAEND is due. */
unsigned spv_packet(unsigned available, unsigned requested, unsigned offset, bool *last);
/* Mask or route a single known source while globally masked. Only enable
 * after a working external vector wrapper is installed. */
bool spv_irq_route(struct spv_usb *, unsigned source, bool enable);
/* Complete one already delivered vector after peripheral handling. */
bool spv_irq_complete(struct spv_usb *, unsigned source);
/* Start exclusively owned timer 0. Units are multiples of 512 source
 * ticks. Reject stale pending state or an overflowing load. */
bool spv_timer_start(struct spv_usb *, unsigned interval);
/* Acknowledge channel zero only when pending. No controller completion. */
#endif
