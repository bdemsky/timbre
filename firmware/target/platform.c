// SPDX-License-Identifier: GPL-3.0-only
#include "platform.h"
#include "first.h"
#include "ring.h"
#include "usb_bus.h"
#include "trace.h"
#include "journal.h"
#include "adc_scheduler.h"

#ifdef __riscv
#include "pcm_fifo.h"
static inline uint32_t ep7_word(void)
{
    return *(volatile const uint32_t *)(uintptr_t)(USB_FIFO + 7 * 4);
}
static inline uint16_t ep7_half(void)
{
    return *(volatile const uint16_t *)(uintptr_t)(USB_FIFO + 7 * 4);
}
static bool pcm_expand(struct timbre_frame *queue, unsigned tail, unsigned frames, unsigned bytes)
{
    __asm__ volatile("fence iorw, iorw" ::: "memory");
    spv_unpack_fifo(queue,tail,frames,bytes,ep7_word,ep7_half);
    __asm__ volatile("fence iorw, iorw" ::: "memory");
    return true;
}
/* Only the physical EP7 FIFO. Repeated volatile reads of a single
 * ordered port, with packet fences before data and before CSR ack.
 * Preserve the exact halfword tail of odd-frame packed 24-bit PCM. */
static bool pcm_packet(uint8_t *out, unsigned n)
{
    const uintptr_t port = USB_FIFO + 7 * 4;
    __asm__ volatile("fence iorw, iorw" ::: "memory");
    while (n >= 16) {
        /* Four ordered word reads from the same FIFO address. */
        uint32_t words[4];
        words[0] = *(volatile const uint32_t *)port;
        words[1] = *(volatile const uint32_t *)port;
        words[2] = *(volatile const uint32_t *)port;
        words[3] = *(volatile const uint32_t *)port;
        __builtin_memcpy(__builtin_assume_aligned(out, 4), words, 16);
        out += 16;
        n -= 16;
    }
    while (n >= 4) {
        uint32_t word = *(volatile const uint32_t *)port;
        __builtin_memcpy(__builtin_assume_aligned(out, 4), &word, 4);
        out += 4;
        n -= 4;
    }
    if (n >= 2) {
        uint16_t half = *(volatile const uint16_t *)port;
        __builtin_memcpy(__builtin_assume_aligned(out, 2), &half, 2);
        out += 2;
    }
    if (n & 1) *out = *(volatile const uint8_t *)port;
    __asm__ volatile("fence iorw, iorw" ::: "memory");
    return true;
}
#endif

/* Do not reread interrupt maps for diagnosis. */
static bool load(void *context, uint32_t address, enum spv_width width, uint32_t *value)
{
    struct spv_target *target = context;
    if (!target->io.read(target->io.context, address, width, value))
        return false;
    if (address == USB_TX_CSR && width == BYTE)
        target->csr0 = (uint8_t)*value;
    return true;
}

static bool store(void *context, uint32_t address, enum spv_width width, uint32_t value)
{
    struct spv_target *target = context;
    if (!target->io.write(target->io.context, address, width, value))
        return false;
    if (address == USB_INDEX_GROUP)
        target->index = (uint8_t)(value >> 16);
    if (!target->index && address == USB_TX_LIMIT && width == WORD) {
        unsigned command = value >> 16;
        target->armed_ticket =
            (command == EP_FINISH || command == EP_DATA_END) ? target->usb.ticket : 0;
    }
    return true;
}

static bool sync_io(void *context)
{
    struct spv_target *target = context;
    return target->io.fence(target->io.context);
}

/* Data-end retirement inferred only on a later EP0 delivery. Require an
 * explicit platform decision before applying this to a coalesced setup. */
static uint32_t status(void *context, bool *success)
{
    struct spv_target *target = context;
    uint32_t ticket = target->armed_ticket;
    if (!ticket || target->index ||
        (target->csr0 & (EP_DATA_PENDING | EP_SENT_STALL | EP_SETUP_END | 2u)) ||
        ((target->csr0 & EP_READY) && !target->binding.ordered_dataend))
        return 0;
    if ((target->csr0 & EP_READY) && target->binding.experiment)
        ++target->binding.experiment->coalesced;
    target->armed_ticket = 0;
    *success = true;
    return ticket;
}

/* Write zero to both SENDSTALL and SENTSTALL. Writing SENTSTALL back as one
 * left it set on the Melody, and the first refused request, from an
 * iPhone, ended the connection. The shared handler checks the next CSR
 * sample, including any retained RX-ready. */
static bool recover_stall(void *context)
{
    struct spv_target *target = context;
    target->armed_ticket = 0;
    return !target->index && spv_command(&target->usb, TX_GROUP, target->csr0 & ~(0x20u | EP_SENT_STALL));
}

#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool empty_endpoints(struct spv_usb *usb, bool audio_only)
{
    uint32_t saved, tx, rx;
    if (!rd(usb, USB_INDEX, BYTE, &saved))
        return false;
    /* A HID report does not depend on the audio format. It may wait. The
     * change flushed EP7, so a packet there now belongs to the new stream. */
    bool clear = audio_only ||
                 (spv_select(usb, 6) && rd(usb, USB_TX_CSR, HALF, &tx) && !(tx & 11) &&
                  spv_select(usb, 5) && rd(usb, USB_RX_CSR, HALF, &rx) && !(rx & 17));
    if (clear && usb->playback) {
        clear = (app_adaptive(&usb->app) ||
                 (spv_select(usb, 3) && rd(usb, USB_TX_CSR, HALF, &tx) && !(tx & 11))) &&
                (audio_only ||
                 (spv_select(usb, 7) && rd(usb, USB_RX_CSR, HALF, &rx) && !(rx & 17)));
    }
    return spv_select(usb, saved) && clear;
}

/* Require an observed
 * empty boundary. The owner immediately rescans OUT after this check. */
static bool retire(void *context, uint32_t old, uint32_t next)
{
    struct spv_target *target = context;
    return old < UINT32_MAX && next == old + 1 && empty_endpoints(&target->usb, true);
}

static __attribute__((noinline)) bool bits(struct spv_usb *usb, uint32_t address, uint32_t mask, uint32_t expected)
{
    uint32_t value;
    return rd(usb, address, WORD, &value) && (value & mask) == expected;
}

/* The polling owner holds the command mask stable across this survey.
 * All pad comparisons include the mux and drive configuration bits. */
static inline unsigned pad_value(unsigned high, unsigned n)
{
    return (n == 5 ? 0xd0u : 16u) | (((high >> n) & 1u) << 9);
}

/* Keep the generic callback frame out of the native polling path. */
static __attribute__((noinline)) bool survey_io(struct spv_target *t, unsigned high)
{
    for (unsigned i = 0; i < 4; ++i) {
        unsigned n = i == 3 ? 14u : 3u + i;
        if (!bits(&t->usb, PAD0 + 4*n, UINT32_MAX, pad_value(high,n)))
            return false;
    }
    return true;
}

/* During bench playback compare pad words with the last commands.
 * Readback describes configuration, never electrical isolation. */
static bool outputs_expected(struct spv_target *t)
{
    if (!t->pair || !t->pair->bench_audio)
        return spv_boot_controls(&t->io);
    if (!t->usb.gpio_owned && t->pair->phase == PAIR_OFF && !t->pair->high_pads)
        return spv_boot_controls(&t->io);
    unsigned high = t->pair->high_pads;
#ifdef __riscv
    if (t->usb.bus.native_reads)
        return stream_word(PAD0+12) == pad_value(high,3) &&
               stream_next_word(PAD0+16) == pad_value(high,4) &&
               stream_next_word(PAD0+20) == pad_value(high,5) &&
               stream_next_word(PAD0+56) == pad_value(high,14);
#endif
    return survey_io(t,high);
}
static inline bool output_ready(struct spv_target *target)
{
    /* Consume the poller's pad sample once, before service reads
     * the event maps. A reasserted source gets a fresh check. */
    if (target->pads_checked) {
        target->pads_checked = false;
        return true;
    }
    if (target->pair && target->pair->bench_audio && target->pair->fault)
        return true; /* USB diagnostics only. DMA quarantined by fault owner. */
    return target->binding.experiment ? outputs_expected(target) : target->binding.isolated;
}

static inline bool timing_ready(const struct spv_binding *policy)
{
    /* No watchdog claim in the bounded experimental poller. */
    return policy->watchdog_margin ||
           (policy->experiment && policy->delivery == SOURCE_MASKED_POLL);
}

static __attribute__((noinline)) bool phy_ready(struct spv_target *target)
{
    struct spv_usb *usb = &target->usb;
    const struct spv_binding *policy = &target->binding;
#ifdef __riscv
    if (usb->bus.native_reads)
        return policy->tolerate_phy_inference && (stream_word(PHY) & 15u)==14u &&
               (stream_next_word(PHY_AUX) & PHY_AUX_ENABLE)==PHY_AUX_ENABLE;
#endif
    return policy->tolerate_phy_inference && bits(usb, PHY, 15, 14) &&
           bits(usb, PHY_AUX, PHY_AUX_ENABLE, PHY_AUX_ENABLE);
}

/* Same order and short circuit as the generic delivery guard. A source
 * reassertion always consumes a fresh check before another event read. */
static bool poll_ready(void *context)
{
    struct spv_target *target = context;
    return target->binding.core_accessible && output_ready(target) &&
           phy_ready(target) && timing_ready(&target->binding);
}

static bool evidence(void *context, enum spv_fact fact)
{
    struct spv_target *target = context;
    struct spv_usb *usb = &target->usb;
    const struct spv_binding *policy = &target->binding;
    uint32_t power;
    switch (fact) {
    case OUTPUT_POLICY_OK:
        return output_ready(target);
    case CORE_ACCESS:
    case DETACH_SAFE:
        return policy->core_accessible;
    case TIMER_SCALE:
        return policy->ticks_per_us != 0;
    case WATCHDOG_MARGIN:
        return timing_ready(policy);
    case SERVICE_MARGIN:
    case INHERITED_CLOCKS:
        return policy->inherited_clocks;
    case IRQ_CONTEXT:
        return policy->delivery == SOURCE_MASKED_POLL ||
               (policy->delivery == EXTERNAL_VECTOR_34 && policy->external_vector_installed);
    case FIFO_LAYOUT:
        return policy->fifo_bytes >= FIFO_RESERVATION;
    case RESET_COMPLETE:
        return bits(usb, RESET, USB_GATE_BIT, USB_GATE_BIT) &&
               bits(usb, GATE, USB_GATE_BIT, USB_GATE_BIT) && bits(usb, USB_SELECT, UINT32_MAX, 5);
    case PHY_STABLE:
        return phy_ready(target);
    case HIGH_SPEED:
        return rd(usb, CORE + 1, BYTE, &power) && (power & 16);
    case FLUSH_COMPLETE:
        return empty_endpoints(usb, usb->state == USB_ONLINE);
    case EVENTS_DRAINED:
        return sync_io(target);
    case EVENT_RULES:
    case GROUPED_WRITES:
    case RESET_DELIVERY:
        /* Explicit experimental controller model.
         * No pending read or generic PLIC claim is justified here. */
        return true;
    }
    return false;
}

static bool next_delivery(void *context)
{
    (void)context;
    /* A new poll or vector, never a second destructive diagnostic read. */
    return false;
}

static bool stable_control(struct spv_usb *d, uint32_t reg, uint32_t *value);

/* Post-recovery only. Explicitly owned input pads never share clock,
 * rail or serial duties. A partial configuration grants no gestures. */
SPV_SETUP
static bool button_inputs(struct spv_usb *u)
{
    uint32_t a, b;
    return known(u, OUTPUT_POLICY_OK) && known(u, WATCHDOG_MARGIN) &&
           wr(u, BUTTON_UP_PAD, WORD, 0xe0) && wr(u, BUTTON_DOWN_PAD, WORD, 0xe0) &&
           rd(u, BUTTON_UP_PAD, WORD, &a) && a == 0xe0 && rd(u, BUTTON_DOWN_PAD, WORD, &b) &&
           b == 0xe0;
}
/* Volume + alone while the DAC starts. It then ignores saved settings. Both
 * buttons and volume - alone belong to the ROM rescue, which ran before. */
SPV_SETUP
static bool held_up(struct spv_usb *u)
{
    uint32_t lo, hi;
    if (!button_inputs(u)) return false;
    for (unsigned i = 0; i < 3; ++i)
        if (!rd(u, BUTTON_LOW, WORD, &lo) || !rd(u, BUTTON_HIGH, WORD, &hi) || lo == UINT32_MAX ||
            hi == UINT32_MAX || (lo & 256) || !(hi & 4))
            return false;
    return true;
}
#ifdef __riscv
__attribute__((noinline,section(".text.poll_buttons")))
#endif
static bool poll_buttons(struct spv_target *t, uint32_t now)
{
    struct spv_usb *u = &t->usb;
    struct timbre_editor *ed = u->app.usb.service.editor;
    struct spv_button_state *s = &t->keys;
    if (!t->buttons_ready || !ed)
        return true;
    if (!usb_active(&u->app.usb, HID_IN) ||
        t->download || !u->app.usb.clocks || s->local != ed->local_keys) {
        *s = (struct spv_button_state){.generation = u->app.usb.generation, .last = now};
        s->local = ed->local_keys;
        t->inline_keys = (struct headset_keys){0};
        t->inline_action = 0;
        return true;
    }
    /* A hold goes on while the host opens a stream or changes its rate.
     * Scans pause while the clocks switch. */
    enum { SCAN_GAP = 100 };
    if (s->generation != u->app.usb.generation) {
        s->generation = u->app.usb.generation;
        /* A finished press that was waiting for EP6 is not sent late. */
        if (s->extended) {
            s->extended = s->armed = false;
            s->single = 0;
        }
        t->inline_keys = (struct headset_keys){0};
        t->inline_action = 0;
    }
    uint32_t gap = now - s->last;
    if (gap < 10)
        return true;
    s->last = now;
    uint32_t lo, hi, lo2, hi2;
    bool valid = gap <= SCAN_GAP && rd(u, BUTTON_LOW, WORD, &lo) && rd(u, BUTTON_HIGH, WORD, &hi) &&
                 rd(u, BUTTON_LOW, WORD, &lo2) && rd(u, BUTTON_HIGH, WORD, &hi2) && lo == lo2 &&
                 hi == hi2 && lo != UINT32_MAX && hi != UINT32_MAX && (lo || hi);
    bool up = valid && !(lo & 256), down = valid && !(hi & 4);
    ++t->button_log.scans;
    /* Reuse the two matching input reads. Never poll extra pins or
     * carry evidence across a missed scan or a scanner reset. */
    if (!valid) {
        ++t->button_log.invalid;
        t->button_log.stable=0;
    } else {
        if (!s->contacts || lo!=t->button_log.low || hi!=t->button_log.high)
            t->button_log.stable=0;
        t->button_log.low=lo;
        t->button_log.high=hi;
        if (t->button_log.stable!=UINT32_MAX) ++t->button_log.stable;
    }
    s->contacts = valid ? (uint8_t)(1u + up + 2u*down) : 5;
    unsigned action = MEDIA_NONE, chord = 0;
    /* EP6 is shared with controller replies. We can extend debounce by
     * one scan only BEFORE creating a ticket. A fresh matching contact
     * sample is mandatory. Never retry a submitted or uncertain press. */
    bool extended = s->extended;
    s->extended = false;
    bool controller_busy = (u->tx_owned || u->queued) && !u->key_ticket &&
                           !u->app.usb.keys.inflight && !u->app.usb.keys.release;
    if (extended) {
        bool same = s->released ? (!up && !down) :
                    s->single == MEDIA_UP ? (up && !down) : (down && !up);
        if (!valid || gap > 15 || !same || controller_busy) {
            ++u->app.lost_keys;
            s->single = 0;
            s->armed = false;
        }
    }
    /* Debounce loss of the chord separately from final release of
     * both keys. Freeze the duration at the first open contact so the
     * debounce interval cannot promote a short chord to a longer one. */
    if (valid && s->held) {
        uint32_t elapsed = now - s->since_press;
        if (!s->pending && !(up && down)) {
            s->duration = gap > 25 ? elapsed - gap : elapsed; /* the time seen closed */
            s->pending = true;
        } else if (s->pending) {
            if (elapsed - s->duration >= 30) {
                s->held = false;
                s->pending = s->duration >= 60;
            } else if (up && down) {
                s->pending = false;
            }
        }
    }
    /* Wait for release before emitting volume. A long hold or a second
     * button may claim the gesture first. A zero high bank is valid. */
    if (!valid || (up && down)) {
        s->single = 0;
    } else if (s->armed && (up || down)) {
        unsigned key = up ? MEDIA_UP : MEDIA_DOWN;
        if (!s->single) {
            s->single = (uint8_t)key;
            s->single_since = now;
        } else if (s->single != key || (s->released && now-s->since_release>=30)) {
            s->armed = false;
            s->single = 0;
        } else if (now-s->single_since >= 650) {
            /* This closed sample ends any brief release bounce before
             * the early return. The extension must still require a hold. */
            s->released = false;
            if (controller_busy) {
                s->extended = true;
                return true;
            }
            action = up ? MEDIA_NEXT : MEDIA_PREVIOUS;
            s->armed = false;
            s->single = 0;
        }
    }
    if (!valid) {
        s->armed = s->held = s->pending = s->released = false;
    } else if (!up && !down) {
        if (!s->released) {
            s->released = true;
            s->since_release = now;
        }
        if (now - s->since_release >= 30) {
            if (s->single && s->armed && s->since_release-s->single_since>=30) {
                if (!s->local && controller_busy) {
                    s->extended = true;
                    return true;
                }
                action = s->single;
            }
            s->single = 0;
            if (s->pending) {
                if (s->duration >= 600 && ed->selected && ed->selected <= TIMBRE_SLOTS) {
                    chord = s->duration < 1500 ? 32 : 64;
                    /* Commit once on release. Keep the current EQ, trim and
                     * strength. A longer hold cycles Dry/30°/3D. */
                    if (timbre_step_mode(ed, ed->selected,
                                         s->duration < 1500 ? STEP_DRY : STEP_NEXT) ||
                        !timbre_slot_current(&u->app.runtime, ed->selected))
                        ed->refresh = true;
                } else
                {
                    chord = 16;
                    ed->selected = (uint8_t)(ed->selected % 3 + 1);
                    ed->bypass = ed->genre = 0;
                    ed->refresh = true;
                }
            }
            s->pending = s->held = false;
            s->armed = true;
        }
    } else {
        s->released = false;
        if (up && down) {
            if (s->armed) {
                s->held = true;
                s->armed = false;
                s->since_press = now;
            }
        }
    }
    /* Headset buttons share the one report path. They wait briefly for a
     * controller reply or an earlier press and are never repeated. */
    if (t->binding.microphone) {
        unsigned key = headset_key(&t->inline_keys, &u->app.usb.mic.sense, now);
        if (key) {
            if (t->inline_action) ++u->app.lost_keys;
            t->inline_action = (uint8_t)key;
            t->inline_ms = now;
        }
        bool local = s->local && (t->inline_action == MEDIA_UP || t->inline_action == MEDIA_DOWN);
        if (t->inline_action && !action && !chord &&
            (local || (!controller_busy && !u->key_ticket && !u->app.usb.keys.inflight &&
                       !u->app.usb.keys.release))) {
            action = t->inline_action;
            t->inline_action = 0;
        } else if (t->inline_action && now - t->inline_ms >= 100) {
            ++u->app.lost_keys;
            t->inline_action = 0;
        }
    }
    if (action || chord) {
        ++t->button_log.gestures;
        t->button_log.action = (uint8_t)(action == MEDIA_PLAY ? 128 : action ? action : chord);
        t->button_log.slot = ed->selected;
        t->button_log.last_ms = now;
    }
    /* A held key must never repeat a skip. Continue servicing the
     * acknowledgement and neutral report even while the player is idle. */
    bool follow = false;
    if (action == MEDIA_UP || action == MEDIA_DOWN)
        ed->range_held = 0; /* the listener takes over */
    else if (ed->range_held) {
        bool ready = !action && !chord && ed->converter_running && !u->app.usb.live.mute &&
                     usb_active(&u->app.usb, PLAY_OUT) && !u->key_ticket &&
                     !u->app.usb.keys.inflight && !u->app.usb.keys.release;
        unsigned key = timbre_range_key(ed, u->app.usb.live.loss, ready, now);
        if (key) {
            action = key;
            follow = true;
        }
    }
    if (!action && !u->app.usb.keys.release && !u->app.usb.keys.inflight)
        return true;
    struct input_event *e = &u->app.input;
    e->generation = s->generation;
    e->event = PORT_KEYS;
    e->length = follow ? 2 : 1;
    e->ms = now;
    e->bytes[0] = (uint8_t)action;
    return spv_audio_event(u, e);
}

/* The reader was stopped after a parked session, with both converters held
 * in reset. A new start resumes from here like a change of rate family. */
SPV_SETUP
bool spv_retired(const struct spv_target *t)
{
    const struct spv_pair *p = t->pair;
    return p && t->ring && t->reclocked && t->ring->digital.dma == DMA_FREE &&
           p->phase == STOPPED && !p->fault && !p->released && !p->high_pads && p->stop.cause == 0xff &&
           (p->shutdown == SHUT_COMPLETE || p->stop.terminal == SERIAL_PARKED);
}

SPV_SETUP
static bool usb_quiet(struct spv_usb *d)
{
    struct usb_device *u = &d->app.usb;
    return !d->waiting_ticket && !d->pending_setup && u->stage == IDLE_EP && !d->queued &&
           !d->tx_owned && !d->rx_wait && !d->key_ticket && !u->keys.inflight &&
           !u->keys.release && !d->capture.armed &&
           d->capture.produced == d->capture.consumed && empty_endpoints(d, false);
}

/* Nothing plays, records or talks. A parked reader may still turn. */
SPV_SETUP
bool spv_idle(struct spv_target *t)
{
    struct spv_usb *d = &t->usb;
    const struct application *a = &d->app;
    const struct usb_device *u = &a->usb;
    if (d->state != USB_ONLINE || d->io_fault || !u->live.configuration ||
        u->suspended || u->service.session.pages || !u->service.editor ||
        t->recovery || t->reset_attempted || !t->ring || !t->pair || a->runtime.state != IDLE ||
        a->runtime.mic || a->health.reason || a->epoch || a->owned || a->draining || u->live.alt)
        return false;
    if (d->change.phase != CLASS_IDLE)
        return false;
    if (u->live.record.alt || u->mic.armed || u->mic.busy ||
        (t->binding.microphone && t->binding.microphone->phase != ADC_WAIT))
        return false;
    const struct spv_pair *p = t->pair;
    const struct spv_ring *r = t->ring;
    if (t->switching || t->exit_step || t->exit_failed || t->download || p->fault || p->released ||
        p->high_pads || p->pending || p->active)
        return false;
    bool parked = p->phase == STOPPED && p->stop.cause == 0xff && r->digital.dma == DMA_ACTIVE &&
                  (p->shutdown == SHUT_COMPLETE || p->stop.terminal == SERIAL_PARKED) &&
                  spv_silence_confirmed(r);
    return (parked || spv_retired(t) || (p->phase == PAIR_OFF && r->digital.dma == DMA_FREE)) &&
           usb_quiet(d);
}

#include <string.h>

/* A parked silent reader keeps consuming its original ring while USB is
 * disconnected. */
SPV_SETUP
static bool output_parked(const struct spv_target *t)
{
    const struct spv_pair *p = t->pair;
    const struct spv_ring *r = t->ring;
    if (!p || !r || t->usb.app.health.reason || t->usb.app.draining || t->switching ||
        t->exit_step || t->exit_failed || t->download || p->fault || p->released ||
        p->high_pads || p->pending || p->active)
        return false;
    return (p->phase == PAIR_OFF && r->digital.dma == DMA_FREE) || spv_retired(t) ||
           (p->phase == STOPPED && p->stop.cause == 0xff &&
            (p->shutdown == SHUT_COMPLETE || p->stop.terminal == SERIAL_PARKED) &&
            r->digital.dma == DMA_ACTIVE && spv_silence_confirmed(r));
}

/* Never force a playback stop to satisfy an interface change. */
SPV_SETUP
static bool class_idle(const struct spv_target *t)
{
    const struct application *a = &t->usb.app;
    /* Class 1 cannot carry a live Class 2 capture descriptor. */
    if (a->usb.descriptors.config[4]==4) return false;
    return !a->epoch && !a->owned && !a->usb.live.alt && output_parked(t);
}

SPV_SETUP
static bool request_class(void *context, unsigned wanted, const uint8_t token[8])
{
    struct spv_target *t = context;
    struct spv_usb *d = &t->usb;
    if ((wanted == UAC2 && d->full_speed_only) ||
        d->change.phase != CLASS_IDLE || d->state != USB_ONLINE ||
        d->app.usb.generation > UINT32_MAX-3 || !class_idle(t))
        return false;
    d->change.generation = d->app.usb.generation;
    d->change.wanted = (uint8_t)wanted;
    d->change.since = d->ms;
    memcpy(d->change.token, token, 8);
    d->change.phase = CLASS_PENDING;
    return true;
}

SPV_SETUP
static bool usb_leave(struct spv_usb *d, uint32_t ms)
{
    uint32_t power;
    if (!known(d, DETACH_SAFE) || !spv_update(d, CORE, USB_POWER_CONNECT, 0) ||
        !d->bus.fence(d->bus.ctx) || !rd(d, CORE+1, BYTE, &power) || (power & 0x40))
        return false;
    d->exposed = false;
    /* The observation itself does not survive the disconnected interval. */
    const struct headset *h = &d->app.usb.mic.sense;
    d->headset_raw = h->valid && h->detected && !h->checking ? h->raw : 0;
    usb_reset(&d->app.usb, true);
    d->change.since = ms;
    d->change.phase = CLASS_DETACHED;
    return true;
}

/* A headset arrived after a playback-only attachment. The host learns of
 * the microphone only from new descriptors. Reattach once per power cycle,
 * and only after three seconds without a stream, so that a gap between
 * tracks is safe. False only when the disconnect itself failed. */
SPV_SETUP
static bool headset_join(struct spv_target *t, uint32_t ms)
{
    struct spv_usb *d = &t->usb;
    struct usb_device *u = &d->app.usb;
    const struct mic_source *m = &u->mic;
    bool ready = d->state == USB_ONLINE && !u->suspended && u->live.configuration &&
                 !d->full_speed_only && t->binding.microphone->phase == ADC_WAIT &&
                 m->sense.valid && !m->sense.checking && headset_candidate(m->sense.raw) &&
                 u->generation <= UINT32_MAX-3 && class_idle(t);
    if (!ready || !t->join_timing) {
        t->join_timing = ready;
        t->join_ms = ms;
        return true;
    }
    if (ms - t->join_ms < 3000 || !usb_quiet(d))
        return true;
    t->joined = true;
    d->change.wanted = UAC2;
    memcpy(d->change.token, d->change.binding.previous, 8);
    return usb_leave(d, ms);
}

/* A page asked to read the settings, and only a microphone can carry the
 * answer. Stop the converters as for a new sample rate, even while the
 * host plays, and reattach once until power off. A request during other
 * work is dropped. False only when the disconnect itself failed. */
SPV_SETUP
static bool answer_join(struct spv_target *t, uint32_t ms)
{
    struct spv_usb *d = &t->usb;
    struct usb_device *u = &d->app.usb;
    struct mic_source *m = &u->mic;
    const struct timbre_service *s = &u->service;
    bool ready = usb_headset_waiting(u) && u->runtime->board.mic_bound && !m->declined &&
                 !m->exhausted && !d->app.health.reason && d->state == USB_ONLINE &&
                 !u->suspended && u->live.configuration && !d->full_speed_only &&
                 d->change.phase == CLASS_IDLE && u->generation <= UINT32_MAX-3 &&
                 t->binding.microphone && t->binding.microphone->phase == ADC_WAIT &&
                 !t->download && !t->switching && !t->exit_step && t->ring &&
                 t->ring->digital.dma == DMA_ACTIVE && !(s->editor && s->editor->coax) &&
                 !(s->session.pages && ms - s->last_ms < OMEL_IDLE_MS);
    if (m->offer == MIC_ASKED) {
        m->offer = ready ? MIC_STOPPING : MIC_NOT_ASKED;
        t->join_ms = ms;
        /* A fresh queue at zero gain, in case the music starts again here. */
        return !ready || app_usb_commit(&d->app, &d->audio, true);
    }
    if (!ready || ms - t->join_ms >= 1500) {
        m->offer = MIC_OFFERED; /* give up and let the music start again */
        return true;
    }
    if (!output_parked(t) || !usb_quiet(d))
        return true;
    m->offer = MIC_OFFERED;
    t->joined = true;
    d->change.wanted = UAC2;
    memcpy(d->change.token, d->change.binding.previous, 8);
    return usb_leave(d, ms) && spv_sync(d, true);
}

SPV_SETUP
static bool advance_class(struct spv_target *t, uint32_t ms)
{
    struct spv_usb *d = &t->usb;
    struct usb_device *u = &d->app.usb;
    uint32_t age = ms - d->change.since;
    if (d->change.phase == CLASS_DETACHED) {
        if (!class_idle(t)) return false;
        if (age < 250) return true;
        if (!spv_reconnect_class(d)) return false;
        t->binding.class_two = d->bus.class_two;
        return true;
    }
    bool same = u->service.cached && !memcmp(u->service.session.token,d->change.token,8);
    if (age >= 1000 || u->generation != d->change.generation || !class_idle(t) || !same) {
        d->change.phase = CLASS_IDLE;
        if (same) timbre_expire(&u->service);
        return true;
    }
    /* Let the host deliver the completed HID transfer before removal. */
    if (d->change.phase != CLASS_ACK || age < 50 || !usb_quiet(d))
        return true;
    t->joined = false;
    return usb_leave(d, ms);
}

SPV_SETUP
bool spv_start(struct spv_target *target, const struct spv_io *io, const struct spv_binding *policy,
               const struct timbre_board *board)
{
    return spv_start_serial(target, io, policy, board, NULL, NULL);
}

#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
bool spv_start_serial(struct spv_target *target, const struct spv_io *io,
                      const struct spv_binding *policy, const struct timbre_board *board,
                      struct spv_ring *ring, const struct spv_ring_plan *plan)
{
    if (!target || target->initialized || !io || !io->read || !io->write || !io->fence || !policy ||
        (policy->standalone_buttons && policy->volatile_editor) || !board || !board->qualified ||
        !policy->tolerate_phy_inference || !policy->ticks_per_us || policy->ticks_per_us > 1000)
        return false;
    bool serial = ring && plan && policy->delivery == SOURCE_MASKED_POLL && !ring->digital.owner &&
                  spv_ring_plan_valid(plan);
    target->ring = serial ? ring : NULL;
    target->plan = serial ? plan : NULL;
    if (serial) {
        *ring = (struct spv_ring){0};
        ring->digital.owner = &target->usb;
    }
    target->initialized = true;
    target->io = *io;
    target->binding = *policy;
    struct spv_bus bus = {.ctx = target,
                          .class_two = policy->class_two,
                          .read = load,
                          .write = store,
                          .known = evidence,
                          .fence = sync_io,
                          .status = status,
                          .pending = next_delivery,
                          .ticks_per_us = policy->ticks_per_us,
                          .fifo_bytes = policy->fifo_bytes,
                          .recover_stall = recover_stall,
                          .retire_endpoints = retire,
                          .strict_cutover = true,
                          .reservation_limits = !policy->wire_limits,
                          .polling = policy->delivery == SOURCE_MASKED_POLL};
    if (bus.polling)
        bus.poll_ready = poll_ready;
#ifdef __riscv
    if (io->read == spv_mmio().read) {
        bus.pcm_packet = pcm_packet;
        bus.native_reads = bus.polling;
        if (bus.polling) {
            bus.pcm_expand = pcm_expand;
            if (io->write == spv_mmio().write)
                bus.native_index = &target->index;
        }
    }
#endif
    bus.cycle_clock = policy->cycle_clock;
    if (policy->experiment)
        bus.trace_io = &target->io;
    /* Cold polling owner, before USB attachment, playback or DMA start. */
    if (serial && policy->journal && policy->banks && policy->volatile_editor) {
        uint32_t gate, reset;
        target->usb.bus = bus;
        /* Do not assume that an inherited, enabled DMA engine is idle. */
        bool ready = spv_boot_controls(io) && stable_control(&target->usb, GATE, &gate) &&
                     stable_control(&target->usb, RESET, &reset) && !(gate & reset & DMA_GATE);
        bus.saved = spv_journal_load(policy->journal, policy->banks, ready, held_up(&target->usb));
    }
    if (bus.class_two && spv_saved_class_one(bus.saved))
        target->binding.class_two = bus.class_two = false;
    if (target->ring && !plan->inherited_audio_clock) {
        target->usb.bus = bus;
        if (!policy->core_accessible || !policy->inherited_clocks ||
            !spv_audio_pll(&target->usb, &plan->clock, &ring->trim)) {
            target->ring = NULL;
            target->plan = NULL;
        }
    }
    if (target->ring && policy->experiment) {
        target->usb.bus = bus;
        policy->experiment->pll = (uint8_t)ring->trim.selected;
        bool probed = spv_probe_muted(target);
        /* Snapshot configuration before exposure, never during streaming.
         * A failed optional read invalidates the entire diagnostic page. */
        struct timbre_hardware *hw = policy->experiment;
        hw->clock_tree_valid = false;
        if (probed && !plan->inherited_audio_clock) {
            static const uint32_t config[] = {
                GATE,       RESET,      OSC_CONTROL,    DOMAIN_CONTROL + 4,
                0x20002070, 0x20002074, DOMAIN_CONTROL, AUDIO_PLL};
            unsigned i = 0;
            for (; i < 8; ++i)
                if (!rd(&target->usb, config[i], WORD, hw->clock_tree + i))
                    break;
            hw->clock_tree_valid = i == 8;
        }

        if (!probed) {
            target->ring = NULL;
            target->plan = NULL;
        }
    }
    if (target->ring) {
        struct port audio = {.board = *board, .serial_block = target->ring->rendered};
        audio.serial_capacity = sizeof target->ring->rendered / sizeof *target->ring->rendered;
        if (bus.polling && policy->volatile_editor && policy->microphone &&
            policy->microphone->phase==ADC_WAIT && adc_storage_valid(policy->microphone)) {
            audio.accessory_valid=policy->accessory_valid;
            audio.accessory_raw=policy->accessory_raw;
            audio.mic_requested=true; /* Request a descriptor, no permission yet. */
            audio.mic_require_grant=!policy->mic_automatic;
            audio.mic_automatic=policy->mic_automatic;
        }
        if (!spv_attach_player(&target->usb, &bus, &audio))
            return false;
        if ((policy->volatile_editor || policy->standalone_buttons) &&
            !spv_editor(&target->usb, NULL, NULL))
            return spv_fail(&target->usb);
        if (target->usb.editor.mic_off) {
            target->usb.app.usb.mic.declined = true;
            usb_capture_request(&target->usb.app.usb, false);
        }
        target->usb.app.usb.live.record.attenuation = target->usb.editor.mic_gain;
        if (policy->volatile_editor && policy->experiment)
            target->buttons_ready = button_inputs(&target->usb);
        if (policy->standalone_buttons) {
            target->usb.app.usb.service.read_only = true;
            struct timbre_editor *ed = &target->usb.editor;
            ed->bank[0] = (struct measured_choice){1, M_DRY, 0, 30, 100, 100, 100};
            ed->bank[1] = (struct measured_choice){1, M_30, 100, 30, 100, 100, 100};
            ed->bank[2] = (struct measured_choice){1, M_3D, 100, 30, 100, 100, 100};
            target->buttons_ready = button_inputs(&target->usb);
        }
    } else if (!spv_attach(&target->usb, &bus, board))
        return false;
    if (policy->experiment)
        spv_trace(io, USB_ATTACHED);
    if (target->ring && policy->volatile_editor && bus.polling && policy->experiment) {
        target->usb.change.binding.owner = target;
        target->usb.change.binding.request = request_class;
        target->usb.app.usb.service.classes = &target->usb.change.binding;
    }
    if (target->ring && policy->volatile_editor)
        spv_coax_bind(target);
    target->usb.app.usb.service.hardware = policy->experiment;
    if (policy->experiment && policy->software_download)
        target->usb.app.usb.service.download = &target->download;
    if (!spv_time(&bus, &target->previous))
        return spv_fail(&target->usb);
    return true;
}

bool spv_milliseconds(struct spv_target *target, uint32_t *ms)
{
    uint64_t now;
    if (!target || !ms || !target->binding.ticks_per_us || target->binding.ticks_per_us > 1000 ||
        !target->usb.bus.read || !spv_time(&target->usb.bus, &now))
        return false;
    uint64_t delta = now - target->previous;
    if (delta > UINT32_MAX - target->fraction)
        return false;
    if (delta)
        target->stagnant = 0;
    else if (++target->stagnant >= 65536)
        return false;
    uint32_t scale = target->binding.ticks_per_us * 1000;
    uint32_t ticks = (uint32_t)delta + target->fraction;
    /* The normal poll interval is shorter than one millisecond. */
    if (ticks >= scale) {
        ticks -= scale;
        ++target->elapsed_ms;
        if (ticks >= scale) {
            uint32_t whole = ticks / scale;
            target->elapsed_ms += whole;
            ticks -= whole * scale;
        }
    }
    target->fraction = ticks;
    uint32_t part;
    /* For ticks < 360000, floor(ticks/360) = floor((ticks>>3)/45).
     * 46604 * 45 = 2^21 + 28. With x < 45000, 28*x < 2^21,
     * so rounding the reciprocal up cannot cross a quotient boundary.
     * The largest product fits uint32_t. Other timer bindings use division. */
    _Static_assert(CYCLE_SCALE == 360, "cycle conversion requires 360 ticks/us");
    if (target->binding.ticks_per_us == CYCLE_SCALE)
        part = ((ticks >> 3) * 46604u) >> 21;
    else
        part = ticks / target->binding.ticks_per_us;
    target->pump_us = target->elapsed_ms * 1000u + part;
    target->previous = now;
    *ms = target->elapsed_ms;
    return true;
}

/* Runtime-only ROM request. Early recovery and its entry points remain
 * independent. Require the domain already enabled by the frozen entry.
 * No blind retries of ambiguous writes, including a returning reset. */
static bool stable_control(struct spv_usb *d, uint32_t reg, uint32_t *value)
{
    uint32_t second;
    return rd(d, reg, WORD, value) && d->bus.fence(d->bus.ctx) && rd(d, reg, WORD, &second) &&
           *value == second;
}

#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static void request_reset(struct spv_target *t, bool rom)
{
    struct spv_usb *d = &t->usb;
    const uint32_t latch = 0x2100801c, reset = RESET + 0x24;
    const uint32_t domain = 1u << 27, request = 1u << 31;
    uint32_t word, control, prior;
    if (!t->pair && !wr(d, PAD0 + 56, WORD, 16))
        return;
    if (!spv_controls_low(&t->io) || !stable_control(d, GATE, &word) || !(word & domain) ||
        !stable_control(d, RESET, &word) || !(word & domain) ||
        !stable_control(d, reset, &control) || (control & 2) || !stable_control(d, latch, &prior) ||
        (prior & request))
        return;
    /* Nothing was written so far, so a refusal above may be repeated. */
    t->reset_attempted = true;
    /* A clear latch starts this firmware again. Only an update sets it. */
    if (rom)
        prior |= request;
    if ((rom && !wr(d, latch, WORD, prior)) || !d->bus.fence(d->bus.ctx) ||
        !stable_control(d, latch, &word) || word != prior ||
        !stable_control(d, reset, &word) || word != control)
        return;
    if (wr(d, reset, WORD, control | 2))
        (void)d->bus.fence(d->bus.ctx);
}

/* Exit an already parked playback session.
 * Hold both converters in hardware reset before removing their clocks.
 * Never repurpose this storage or report PDN_DONE based on these checks. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool finish_parked(struct spv_target *t, uint32_t ms)
{
    struct spv_usb *u = &t->usb;
    struct spv_ring *r = t->ring;
    struct spv_pair *p = t->pair;
    uint32_t v, gate, reset;
    const unsigned ports = ASP_GATE | ASP1_GATE;
    unsigned reason = 1; /* parked state or timeout */
    if (t->exit_failed)
        return false;
    if (!r || !p || p->phase != STOPPED || p->fault || p->released ||
        p->pending || p->active || p->high_pads ||
        (p->rail_step != 2 && !(p->shutdown == SHUT_COMPLETE && !p->supplies && !p->hp)) ||
        (p->shutdown != SHUT_COMPLETE && p->stop.terminal != SERIAL_PARKED) ||
        p->stop.overflow || p->stop.cause != 0xff || u->app.health.reason ||
        (!t->switching && !t->exit_step && usb_active(&u->app.usb, PLAY_OUT)) ||
        !spv_silence_confirmed(r) || !spv_controls_low(&t->io) ||
        ms - (t->switching ? t->switch_ms : t->download_ms) > 500)
        goto error;
    if (!t->exit_step) {
        /* A start cancelled inside its reset pulse, before any supply or
         * amplifier command, leaves both converters held in reset already. */
        const bool held = p->shutdown == SHUT_COMPLETE && !p->supplies && !p->hp && !p->keys;
        if (r->digital.dma != DMA_ACTIVE || r->disable_requested ||
            !stable_control(u, PAD0+140, &v) || (v != 0x210 && !(held && v == 16)) ||
            !spv_pair_pad(t, 35, false))
            goto error;
        t->exit_step = 1;
        t->exit_ms = ms;
    }
    if (!stable_control(u, PAD0+140, &v) || v != 16 ||
        !stable_control(u, GATE, &gate) || !stable_control(u, RESET, &reset) ||
        !(gate & reset & DMA_GATE))
        goto error;
    if (t->exit_step == 1) {
        if (ms - t->exit_ms < 3)
            return false;
        spv_coax_stop(r);
        if ((gate & reset & ports) != ports ||
            !spv_configure(u, ASP_FORMAT, (struct spv_field){1,0}) ||
            !spv_configure(u, ASP1_FORMAT, (struct spv_field){1,0}) ||
            !spv_configure(u, RESET, (struct spv_field){ASP_GATE,0}) ||
            !spv_configure(u, RESET, (struct spv_field){ASP1_GATE,0}) ||
            !spv_configure(u, GATE, (struct spv_field){ASP_GATE,0}) ||
            !spv_configure(u, GATE, (struct spv_field){ASP1_GATE,0}))
            goto error;
        t->exit_step = 2;
        t->exit_ms = ms;
        t->exit_left = 0;
        t->exit_before = t->exit_raw = t->exit_pending = 0;
        return false;
    }
    reason = 2;
    if ((gate | reset) & ports)
        goto error;
    reason = 3;
    if (!rd(u, DMA_PENDING, WORD, &t->exit_pending))
        goto error;
    /* With ASP held in reset, first demonstrate that a valid live reader
     * has stopped advancing. Leave a millisecond for outstanding requests.
     * The silent ring remains exclusively owned by channel 2 throughout. */
    if (t->exit_step == 2) {
        if (ms == t->exit_ms)
            return false;
        reason = 4;
        if (r->digital.dma != DMA_ACTIVE || r->disable_requested ||
            !stable_control(u, DMA_REMAINING, &t->exit_before))
            goto error;
        unsigned left = (t->exit_before & 65535u) +
                        (t->plan->remaining == BYTES_LEFT_MINUS_ONE);
        if (!left || left > RING_BYTES || (left & 3u) ||
            (t->exit_left && left != t->exit_left))
            goto error;
        if (!t->exit_left) {
            t->exit_left = left;
            t->exit_ms = ms;
            return false;
        }
        if (ms - t->exit_ms < 3)
            return false;
        reason = 5;
        spv_ring_quarantine(r);
        if (!r->disable_requested || !rd(u, DMA_PENDING, WORD, &t->exit_pending) ||
            ((t->exit_pending & DMA_CH2) && !wr(u, DMA_PENDING, WORD, DMA_CH2)) ||
            !u->bus.fence(u->bus.ctx))
            goto error;
        t->exit_step = 3;
        t->exit_ms = ms;
        return false;
    }
    reason = 6;
    if (r->digital.dma != DMA_QUARANTINED || !r->disable_requested ||
        (t->exit_pending & DMA_CH2))
        goto error;
    if (t->exit_step == 3 && ms == t->exit_ms)
        return false;
    reason = 7;
    if (!stable_control(u, DMA_REMAINING, &t->exit_raw))
        goto error;
    /* Disabled count is an opaque witness, never a buffer offset. Allow
     * the measured 0xffffffff only at the disable edge. An all-ones
     * pending register would fail the independent channel check above.
     * Require valid stationary live reads first and reject later changes. */
    reason = 8;
    if (t->exit_step == 3) {
        unsigned raw = t->exit_raw & 65535u;
        if (t->exit_raw != UINT32_MAX && raw != (t->exit_before & 65535u))
            goto error;
        t->exit_left = t->exit_raw;
        t->exit_step = 4;
        t->exit_ms = ms;
    } else if (t->exit_raw != t->exit_left) {
        reason = 9;
        goto error;
    }
    /* Observe the first disabled value for six more millisecond ticks. */
    if (ms - t->exit_ms >= 6 && t->exit_step == 7) {
        t->exit_step = 8;
        return true;
    }
    if (t->exit_step < 7 && ms - t->exit_ms > t->exit_step - 4)
        ++t->exit_step;
    return false;
error:
    if (t->exit_step == 2)
        spv_ring_quarantine(r);
    t->exit_reason = (uint8_t)reason;
    t->exit_failed = true;
    return false;
}

/* Same physical allocation and same DMA owner throughout. No CPU writes
 * to the ring between committing silence and restarting the reader.
 * An uncertain stop is terminal for this owner. Never retry a disable. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static void change_family(struct spv_target *t, uint32_t ms)
{
    struct spv_ring *r = t->ring;
    if (!t->switching) {
        t->switching = true;
        t->switch_ms = ms;
    }
    if (!finish_parked(t, ms)) {
        if (t->exit_failed) {
            spv_ring_quarantine(r);
            app_serial_fault(&t->usb.app, AUDIO_SERIAL_DMA);
        }
        return;
    }
    r->digital.serial = DIGITAL_COLD;
    r->digital.dma = DMA_FREE;
    r->position = r->blocks = r->ahead = 0;
    r->disable_requested = false;
    t->exit_step = 0;
    t->switching = false;
    t->reclocked = true;
}

/* Audio stopped on a fault and cannot be trusted to start again. Once the
 * output is confirmed off, hold both converters in reset and start over.
 * Uptime limits the rate without storing anything: a fault soon after
 * startup waits far longer, so a lasting problem cannot loop quickly. */
enum { SETTLED_MS = 60000, RECOVER_MS = 3000, RETRY_MS = 30000, HOLD_MS = 20 };
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static void recover(struct spv_target *t, uint32_t ms)
{
    const struct spv_pair *p = t->pair;
    uint32_t v;
    if (!t->usb.app.usb.service.download || t->download || t->reset_attempted)
        return;
    if (!t->recovery) {
        t->recovery = 1;
        t->fault_ms = ms;
    }
    if (t->recovery == 1) {
        if (ms - t->fault_ms < (t->fault_ms < SETTLED_MS ? RETRY_MS : RECOVER_MS))
            return;
        /* Let microphone DMA finish. One held after its own fault was told
         * to stop before this wait began. */
        if (t->binding.microphone && t->binding.microphone->phase != ADC_WAIT &&
            t->binding.microphone->phase != ADC_HOLD)
            return;
        if (!p || p->shutdown == SHUT_RUNNING || p->released || p->high_pads ||
            !t->ring || t->ring->digital.dma == DMA_ACTIVE || !spv_controls_low(&t->io) ||
            !spv_pair_pad(t, 35, false))
            return;
        t->recovery = 2;
        t->download_ms = ms;
        return;
    }
    if (ms - t->download_ms < HOLD_MS || !stable_control(&t->usb, PAD0+140, &v) || v != 16)
        return;
    spv_journal_restarting(t->journal);
    request_reset(t, false);
}
/* The USB owner gave up and detached, so nothing else runs any more. Finish
 * switching the output off, then restart and connect again as after any
 * other fault. False once that is impossible or already done. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
bool spv_recovering(struct spv_target *t)
{
    uint32_t ms;
    if (!t || !t->initialized || t->usb.busy || t->usb.state != USB_FAILED ||
        t->reset_attempted || !t->pair || !t->ring || !t->usb.app.usb.service.download ||
        !spv_milliseconds(t, &ms))
        return false;
    t->download = 0;
    spv_pair_abort(t, STREAM_LOST);
    spv_ring_quarantine(t->ring);
    if (t->pair->shutdown == SHUT_RUNNING)
        (void)spv_pair_service(t, false, false);
    recover(t, ms);
    return true;
}

/* The host was told yes but the restart cannot happen. Give the buttons and
 * playback back. A session already taken apart restarts like after a fault. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static void abandon_download(struct spv_target *t)
{
    bool intact = !t->exit_step && !t->exit_failed && !t->reset_attempted &&
                  (!t->ring || !t->ring->disable_requested);
    t->download = 0;
    t->draining_download = false;
    if (!intact)
        app_serial_fault(&t->usb.app, AUDIO_SERIAL_DMA);
}

#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static void downloader(struct spv_target *t, uint32_t ms)
{
    enum { ENTER_MS = 1500 };
    const struct spv_pair *p = t->pair;
    /* The host may open a stream after its request was accepted. */
    if ((!t->exit_step && !t->reset_attempted && t->usb.app.epoch &&
         usb_active(&t->usb.app.usb, PLAY_OUT)) ||
        (t->draining_download && ms - t->download_ms >= ENTER_MS)) {
        abandon_download(t);
        return;
    }
    /* An ordinary stop finishes first and parks the converters. */
    if (!t->draining_download && p &&
        (p->shutdown == SHUT_RUNNING ||
         (p->shutdown == SHUT_NONE && p->phase != PAIR_OFF && p->phase != STOPPED)))
        return;
    if (!t->draining_download) {
        t->draining_download = true;
        t->download_ms = ms;
    }
    if (t->usb.queued || t->usb.tx_owned || t->usb.waiting_ticket)
        return;
    if (t->pair && t->ring && t->ring->digital.dma != DMA_FREE &&
        t->pair->phase == STOPPED && t->pair->stop.cause == 0xff &&
        (t->pair->shutdown == SHUT_INCOMPLETE || t->pair->shutdown == SHUT_COMPLETE)) {
        if (!t->reset_attempted && ms - t->download_ms >= 50 &&
            (t->exit_step == 8 || finish_parked(t, ms)))
            request_reset(t, t->download == 1);
        return;
    }
    if (t->pair && t->pair->shutdown != SHUT_COMPLETE && !spv_retired(t))
        return;
    if (t->ring && t->ring->digital.dma != DMA_FREE) {
        if (t->ring->digital.dma == DMA_ACTIVE)
            spv_ring_quarantine(t->ring);
        /* Download raced active playback. Quarantine without resetting. */
        return;
    }
    /* Allow time for the acceptance reply. A failed or incomplete
     * shutdown is never permission to reset. */
    if (t->reset_attempted || ms - t->download_ms < 50 ||
        (t->pair &&
         ((t->pair->shutdown != SHUT_COMPLETE && !spv_retired(t)) || t->pair->high_pads || t->pair->released)) ||
        (t->ring && t->ring->digital.dma != DMA_FREE && !t->ring->disable_requested))
        return;
    request_reset(t, t->download == 1);
}

static bool pump_once(struct spv_target *target)
{
    uint32_t ms;
    if (!target || target->usb.busy || !target->usb.irq_live || target->usb.state == USB_FAILED)
        return false;
    uint64_t prior = target->previous;
    if (!spv_milliseconds(target, &ms)) {
        spv_pair_abort(target, STREAM_LOST);
        spv_ring_quarantine(target->ring);
        (void)spv_fail(&target->usb);
        if (!target->usb.bus.polling)
            (void)spv_irq_complete(&target->usb, USB_SOURCE);
        return false;
    }
    struct application *app = &target->usb.app;
    struct timbre_hardware *hw = target->binding.experiment;
    if (hw && hw->pads && !outputs_expected(target)) {
        spv_pair_abort(target, OUTPUT_FAULT);
        hw->pads = 0;
        hw->probe_error = CONTROLS_CHANGED;
        spv_ring_quarantine(target->ring);
        app_serial_fault(app, AUDIO_SERIAL_CLOCK);
        /* Reassert only the observed low playback gate. Never retry a
         * supply transition. The independent IRQ guard checks all pads. */
        (void)wr(&target->usb, PAD0 + 20, WORD, 0xd0);
    }
    bool changing = app->usb.service.editor && app->usb.service.editor->refresh;
    if (app->epoch && app->runtime.audio.space.measured) {
        const struct measured *m = &app->runtime.audio.space.path[0].binaural;
        changing = changing || m->mode != m->next || m->blend < 1 || app->runtime.audio.fade_left;
    }
    uint32_t blocks = target->ring ? target->ring->blocks : 0;
    uint32_t last_feedback = target->ring ? target->ring->last_feedback_ms : 0;
    bool active = target->ring && target->ring->digital.dma == DMA_ACTIVE;
    unsigned phase = target->pair ? (unsigned)target->pair->phase : 0;
    target->usb.control_serviced = false;
    uint32_t packets = target->rx_stats.packets;
    uint32_t usb_start = load_stamp();
    /* No MMIO writers between the successful sample above and the first
     * USB guard. Never carry this through a retry, IRQ or shutdown. */
    target->pads_checked = hw && hw->pads && active && phase==PLAYING &&
        target->usb.bus.polling && !target->download && !app->health.reason &&
        target->pair->released && !target->pair->fault && target->pair->shutdown==SHUT_NONE;
    bool serviced = target->usb.change.phase == CLASS_DETACHED || spv_usb_irq(&target->usb, ms);
    if (serviced && target->usb.change.phase != CLASS_IDLE && !advance_class(target, ms))
        serviced = spv_fail(&target->usb);
    if (serviced && target->binding.microphone && !target->joined && !target->download &&
        target->usb.change.phase == CLASS_IDLE && app->usb.mic.sense.detected &&
        usb_headset_waiting(&app->usb) && !headset_join(target, ms))
        serviced = spv_fail(&target->usb);
    if (serviced && (app->usb.mic.offer == MIC_ASKED || app->usb.mic.offer == MIC_STOPPING) &&
        !answer_join(target, ms))
        serviced = spv_fail(&target->usb);
    target->pads_checked = false;
    if (!serviced) {
        spv_pair_abort(target, STREAM_LOST);
        spv_ring_quarantine(target->ring);
        return false;
    }
    uint32_t usb_cost = load_stamp() - usb_start;
    struct adc_scheduler *mic=target->binding.microphone;
    if (mic) {
        if (target->download || target->recovery) adc_cancel(mic,&target->usb);
        else adc_service(mic,&target->usb,&target->usb.bus,ms,target->pump_us,adc_clocks(target));
    }
    if (target->switching || (!target->download && target->ring && target->pair &&
            target->pair->phase == STOPPED && target->ring->digital.dma == DMA_ACTIVE &&
            spv_silence_confirmed(target->ring) && app->epoch && usb_active(&app->usb, PLAY_OUT) &&
            spv_restart_wanted(target))
        /* The reader must stop before flash may leave its mapped mode. */
        || (target->journal && ms - target->journal_ms >= JOURNAL_POLL_MS &&
            spv_journal_service(target, ms))
        ) {
        if (!target->exit_failed)
            change_family(target, ms);
        goto snapshot;
    }
    /* A microphone held after a fault was told to stop. It never blocks this. */
    if (target->download)
        downloader(target, ms);
    if (target->ring && !target->usb.app.health.reason &&
        /* Keep the flash-resident scan off the per-packet path. */
        (ms-target->keys.last >= 10 || target->keys.generation != app->usb.generation) &&
        !poll_buttons(target, ms)) {
        spv_pair_abort(target, STREAM_LOST);
        spv_ring_quarantine(target->ring);
        return spv_fail(&target->usb);
    }
    uint32_t ring_start = load_stamp();
    if (target->ring && !target->usb.app.health.reason
        && !target->exit_step
        ) {
        /* The serialized USB owner just checked pads, core and PHY.
         * Share only within this pump, never across a control transfer,
         * a change of generation, or entry to/exit from PLAYING. */
        target->usb.render_checked = phase == PLAYING && active && target->usb.bus.polling &&
            !target->usb.control_serviced && !target->download &&
            target->pair->generation == app->usb.generation;
        /* Unsigned subtraction also covers a low mcycle word wrap.
         * Reuse existing samples including the periodic button scan. */
        (void)spv_ring_service(target, ring_start - usb_start);
        target->usb.render_checked = false;
    }
    uint32_t ring_cost = load_stamp() - ring_start;
    target->rx_stats.previous_usb = usb_cost;
    target->rx_stats.previous_ring = ring_cost;
    if (target->usb.app.health.reason) {
        spv_pair_abort(target, STREAM_LOST);
        spv_ring_quarantine(target->ring);
        if (target->pair && target->pair->shutdown == SHUT_RUNNING)
            (void)spv_pair_service(target, false, false);
        recover(target, ms);
    }
    if (target->binding.measure_service && target->ring &&
        target->ring->digital.dma == DMA_ACTIVE) {
        struct timbre_health *h = &app->health;
        uint64_t finish;
        if (!spv_time(&target->usb.bus, &finish) || finish - target->previous > UINT32_MAX) {
            spv_pair_abort(target, STREAM_LOST);
            spv_ring_quarantine(target->ring);
            return spv_fail(&target->usb);
        }
        uint32_t service = (uint32_t)(finish - target->previous);
        uint32_t gap = (uint32_t)(target->previous - prior);
        if (gap > target->stream.max_gap)
            target->stream.max_gap = gap;
        h->timer_scale = target->binding.ticks_per_us;
        if (hw && hw->bench_audio) {
            /* Gap spans the preceding pass. DMA activation also stamps
             * last_feedback_ms, but does not dispatch a feedback event. */
            uint32_t batch = target->ring->blocks - blocks;
            /* A polling core has no idle instruction. Attribute whole
             * productive passes, and time nested stages separately. */
            struct spv_load *load = &target->load;
            if (phase == PLAYING && target->pair->phase == PLAYING && active) {
                spv_count_pass(&target->pass[target->usb.control_serviced], service,
                               app_interval_us(&target->usb.app) * h->timer_scale);
                bool rx = packets != target->rx_stats.packets;
                if (rx) load->usb += usb_cost;
                if (batch) load->ring += ring_cost;
                if (rx || batch) load->productive += service;
                if (service > load->peak) load->peak = service;
                load->frames += batch * 6;
                load->wall = (uint32_t)finish - target->load_start;
                if (load->wall >= 1000000u * target->binding.ticks_per_us) {
                    target->completed = *load;
                    *load = (struct spv_load){0};
                    target->load_start = (uint32_t)finish;
                }
            } else {
                *load = (struct spv_load){0};
                target->load_start = (uint32_t)finish;
            }
            bool feedback = active && last_feedback != target->ring->last_feedback_ms;
            uint32_t context = phase | ((batch & 255u) << 8) | (feedback ? 1u << 16 : 0) |
                               (target->usb.control_serviced ? 1u << 17 : 0) |
                               (active ? 1u << 18 : 0) | (changing ? 1u << 19 : 0);
            if (service > h->max_service)
                hw->service_context = context;
            if (gap > h->max_gap)
                hw->gap_context = active ? hw->last_context : 0;
            hw->last_context = context;
            if (feedback) {
                if (hw->feedback_passes < UINT32_MAX)
                    ++hw->feedback_passes;
                if (service > hw->feedback_peak)
                    hw->feedback_peak = service;
            } else if (batch == 1 && service > hw->block_peak)
                hw->block_peak = service;
            hw->underruns = app->runtime.audio.underruns;
        }
        if (service > h->max_service)
            h->max_service = service;
        if (gap > h->max_gap)
            h->max_gap = gap;
        if ((changing || app->runtime.audio.fade_left) && service > h->max_transition)
            h->max_transition = service;
        const uint32_t deadline = app_interval_us(&target->usb.app) * h->timer_scale;
        if ((gap > deadline || service > deadline) &&
            h->deadline_misses < UINT32_MAX)
            ++h->deadline_misses;
        if (h->timed_passes < UINT32_MAX)
            ++h->timed_passes;
    }
snapshot:
    if (hw) {
        hw->first_power = target->usb.reset_power;
        hw->setup_seen = target->usb.saw_setup;
        hw->elapsed = ms;
        hw->reason = app->health.reason;
        hw->uncertain = app->health.uncertain_status;
        hw->service = app->health.max_service;
        hw->gap = app->health.max_gap;
        hw->missed = app->health.deadline_misses;
        if (target->ring) {
            hw->dma = (uint8_t)target->ring->digital.dma;
            hw->disabled = target->ring->disable_requested;
            hw->blocks = target->ring->blocks;
            hw->dma_position = target->ring->position;
        }
    }
    return target->usb.state != USB_FAILED;
}

bool spv_pump(struct spv_target *target)
{
    bool ok=pump_once(target);
    if (!ok && target && target->initialized && !target->usb.busy)
        adc_cancel(target->binding.microphone,&target->usb);
    return ok;
}
