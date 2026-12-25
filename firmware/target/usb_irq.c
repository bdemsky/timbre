// SPDX-License-Identifier: GPL-3.0-only
#include "usb_bus.h"
#include "first.h"
#include "trace.h"
#include <string.h>
#include <stddef.h>
_Static_assert(offsetof(struct input_event, bytes) % 4 == 0, "aligned PCM FIFO destination");

static bool capture_health(struct spv_usb *d)
{
    if (!d->app.health.reason || !d->app.usb.mic.armed) return true;
    usb_capture_stop(&d->app.usb);
    return spv_mic_flush(d);
}

/* The register owner commits USB state once. Apply the same state to
 * playback without replaying setup, status or generation changes. */
bool spv_sync(struct spv_usb *d, bool reconfigure)
{
    if (!d->playback)
        return true;
    if (reconfigure) {
        d->key_ticket = 0;
        d->capture.consumed = d->capture.produced;
    }
    d->app.input.ms = d->ms;
    return app_usb_commit(&d->app, &d->audio, reconfigure);
}

bool spv_response(void *ctx, uint32_t generation, uint8_t ep, const uint8_t *bytes, unsigned n,
                  uint32_t key)
{
    struct spv_usb *d = ctx;
    bool keys = ep == HID_IN;
    if (!d->busy || d->io_fault || generation != d->app.usb.generation ||
        !usb_active(&d->app.usb, ep) ||
        (keys ? (!key || n != 2 || d->tx_owned || d->queued)
              : (ep != FEEDBACK_IN || n != 4 || key)))
        return false;
    uint32_t saved, csr;
    if (!rd(d, USB_INDEX, BYTE, &saved)) {
        d->io_fault = true;
        return false;
    }
    unsigned endpoint = ep & 15u;
    bool ok = spv_select(d, endpoint) && rd(d, USB_TX_CSR, HALF, &csr);
    bool accepted = ok && !(csr & EP_READY);
    if (accepted) {
        _Alignas(4) uint8_t payload[4];
        memcpy(payload, bytes, n);
        unsigned mode = keys ? TX_MODE : TX_MODE | ISO_MODE;
        ok = (csr & (TX_MODE | ISO_MODE)) == mode &&
             spv_fifo(&d->bus, endpoint, true, payload, n) &&
             spv_command(d, TX_GROUP, mode | EP_READY);
        if (keys && ok) {
            d->tx_owned = true;
            d->key_ticket = key;
        }
    }
    if (!spv_select(d, saved) || !ok)
        d->io_fault = true;
    return accepted && !d->io_fault;
}

bool spv_audio_event(struct spv_usb *d, const struct input_event *e)
{
    if (!d || !e || d->state != USB_ONLINE || !d->playback || d->busy)
        return false;
    switch (e->event) {
    case PORT_TIMER:
    case PORT_DAC_DONE:
    case PORT_DONE:
    case PORT_RENDER:
    case PORT_FEEDBACK:
    case PORT_KEYS:
        break;
    default:
        return false;
    }
    d->busy = true;
    d->ms = e->ms;
    if (e != &d->app.input)
        d->app.input = *e;
    bool checked = false;
    if (d->render_checked && e->event == PORT_RENDER && d->uart_owner &&
        d->uart_owner->pair && d->uart_owner->pair->phase == PLAYING &&
        d->uart_owner->pair->released && !d->app.pair_quiet)
        checked = true;
    bool ok = checked || (known(d, OUTPUT_POLICY_OK) && known(d, WATCHDOG_MARGIN) &&
                          known(d, CORE_ACCESS) && known(d, PHY_STABLE));
    struct spv_capture *c = &d->capture;
    bool open = checked && c->window && c->produced == c->consumed && !c->failed;
    if (open) {
        c->generation = d->app.usb.generation;
        __atomic_signal_fence(__ATOMIC_RELEASE);
        c->armed = true;
        ok = c->window(d, true);
    }
    ok = ok && app_dispatch(&d->app, &d->audio) && !d->io_fault;
    ok = ok && capture_health(d);
    if (open) {
        bool masked = c->window(d, false);
        c->armed = false;
        __atomic_signal_fence(__ATOMIC_ACQUIRE);
        ok = ok && masked && !c->failed;
    }
    if (!ok)
        (void)spv_fail(d);
    d->busy = false;
    return ok;
}

static bool dispatch_pcm(struct spv_usb *d, unsigned n, uint32_t csr, unsigned direct_frames,
                         const uint8_t pcm[static APP_PACKET_MAX])
{
    (void)csr;
    struct input_event *e = &d->app.input;
    e->event = PORT_PCM;
    e->generation = d->app.usb.generation;
    e->length = n;
    e->ms = d->ms;
    e->truncated = false;
    /* Sample the pre-retirement CSR already read above. MUSB device
     * bit meanings are hypotheses. Count observations, not lost frames.
     * The existing ISO_MODE acknowledgement writes both low bits zero. */
    if (d->uart_owner) {
        struct spv_target *t = d->uart_owner;
        ++t->rx_stats.packets;
        t->rx_stats.bytes += n;
        t->rx_stats.csr |= csr;
        if ((csr & 4u) && ++t->rx_stats.overrun == 1 && !t->rx_stats.first_packet) {
            /* Latch context once, without any extra MMIO or timer reads.
             * The prior pass need not have carried a packet. */
            t->rx_stats.first_packet = t->rx_stats.packets;
            t->rx_stats.first_csr = csr;
            t->rx_stats.first_phase = t->pair ? (unsigned)t->pair->phase : 255u;
            t->rx_stats.first_reg = t->pair ? t->pair->last_reg : 0;
            t->rx_stats.first_usb = t->rx_stats.previous_usb;
            t->rx_stats.first_ring = t->rx_stats.previous_ring;
            if (t->stream.last_pcm && t->binding.ticks_per_us)
                t->rx_stats.first_gap = t->pump_us - t->stream.last_pcm;
        }
        if (csr & 8u) ++t->rx_stats.data_error;
    }
    unsigned stride = 2u * d->app.runtime.audio.bytes;
    /* Direct reservations have already checked whole frames and the
     * active packet limit. Avoid a variable-width remainder on that path. */
    if (d->uart_owner && (direct_frames ||
        (n && stride && n <= d->app.pipe.max_packet && !(n % stride)))) {
        struct spv_target *t = d->uart_owner;
        uint32_t now = t->pump_us;
        uint32_t gap = now - t->stream.last_pcm;
        if (t->stream.last_pcm && gap > t->stream.max_pcm_gap)
            t->stream.max_pcm_gap = gap;
        if (t->stream.last_pcm && gap >= 200) ++t->rx_stats.gaps;
        t->stream.last_pcm = now;
    }
    if (direct_frames) {
        /* No other queue producer or consumer runs inside playback_rx.
         * The interrupt mailbox never writes the audio queue. */
        d->app.runtime.audio.used += direct_frames;
        return true;
    }
    return app_dispatch_from(&d->app, &d->audio, pcm);
}

static bool playback_rx(struct spv_usb *d)
{
    uint32_t csr, n;
    if (!spv_select(d, 7) || !stream_read(d, USB_RX_CSR, HALF, &csr))
        return false;
    if (!(csr & EP_READY))
        return true;
    struct application *a = &d->app;
    if (!(csr & ISO_MODE) || !stream_read(d, USB_RX_COUNT, HALF, &n) ||
        n > sizeof a->input.bytes)
        return false;
    uint8_t *dst = a->input.bytes;
    unsigned remaining = n, direct_frames = 0;
/* Class 1 must pass every packet through the adaptive clock boundary. */
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    /* Only steady polling may borrow unpublished queue space. Keep
     * prefill, malformed and overload handling in the dispatcher.
     * A split stays on EP7. Neither span becomes visible before RX ACK. */
    _Static_assert(sizeof(struct timbre_frame) == 8, "packed stereo S32");
    struct timbre_audio *audio = &a->runtime.audio;
    unsigned frames = 0;
    if (audio->bytes == 4 && !(n & 7)) frames = n / 8;
    else if (d->bus.pcm_expand) {
        if (audio->bytes == 2 && !(n & 3)) frames = n / 4;
        else if (audio->bytes == 3) frames = spv_packed24_frames(n);
    }
    if (!app_adaptive(a) && frames && n <= a->pipe.max_packet && audio->used <= TIMBRE_QUEUE &&
        frames <= TIMBRE_QUEUE - audio->used && a->pipe.primed &&
        a->epoch && a->epoch == a->pipe.epoch && a->pipe.runtime == &a->runtime &&
        a->runtime.state == STREAMING && audio->rate && !audio->fault &&
        d->audio.serial_block && a->independent_usb && !a->stopped &&
        !a->health.reason && !a->draining && usb_active(&a->usb, PLAY_OUT)) {
        unsigned tail = (audio->head + audio->used) % TIMBRE_QUEUE;
        direct_frames = frames;
        if (d->bus.pcm_expand) {
            if (!d->bus.pcm_expand(audio->queue, tail, frames, audio->bytes))
                return false;
            remaining = 0;
        } else {
            unsigned span = (TIMBRE_QUEUE - tail) * 8;
            dst = (uint8_t *)audio->queue + 8 * tail;
            if (n > span) {
                /* The split is a stereo boundary. Both reads are whole
                 * words and preserve the original FIFO access sequence. */
                if (!spv_fifo(&d->bus, 7, false, dst, span))
                    return false;
                remaining -= span;
                dst = (uint8_t *)audio->queue;
            }
        }
    }
#endif
    uint32_t limit;
    return (!remaining || spv_fifo(&d->bus, 7, false, dst, remaining)) &&
           stream_read(d, USB_RX_LIMIT, HALF, &limit) &&
           stream_store(d, USB_RX_LIMIT, limit | (ISO_MODE << 16)) &&
           dispatch_pcm(d, n, csr, direct_frames, a->input.bytes);
}

unsigned spv_packet(unsigned available, unsigned requested, unsigned offset, bool *last)
{
    unsigned total = available < requested ? available : requested;
    unsigned n = offset >= total ? 0 : total - offset;
    if (n > 64)
        n = 64;
    *last = offset + n >= total && (n < 64 || total == requested);
    return n;
}

/* The host cleared a halt and restarts at DATA0. Keep a waiting packet.
 * EP0 stays the selected endpoint. */
#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
static bool restart_toggle(struct spv_usb *d)
{
    unsigned ep = d->app.usb.cleared & 15u;
    bool input = d->app.usb.cleared & 128u;
    uint32_t csr;
    d->app.usb.cleared = 0;
    if (!spv_select(d, ep) || !rd(d, input ? USB_TX_CSR : USB_RX_CSR, HALF, &csr))
        return false;
    bool ok = input ? spv_command(d, TX_GROUP, TX_MODE | 0x40u) :
                      spv_command(d, RX_GROUP, HID_RX_MODE | 0x80u | (csr & 1u));
    return spv_select(d, 0) && ok;
}

static bool stall(struct spv_usb *d)
{
    d->app.usb.stage = STALL_EP;
    return spv_command(d, TX_GROUP, EP_STALL);
}

static bool send_control(struct spv_usb *d)
{
    struct usb_device *u = &d->app.usb;
    bool last;
    unsigned n = spv_packet((unsigned)u->length, d->requested, d->offset, &last);
    if (!spv_fifo(&d->bus, 0, true, u->data + d->offset, n) ||
        !spv_command(d, TX_GROUP, last ? EP_DATA_END : 2))
        return false;
    d->offset += n;
    if (last)
        u->stage = STATUS_EP;
    return true;
}

/* The code is the number of pulses following the EP0 prefix. Record only
 * the innermost failure. Never read another hardware register for tracing. */
#ifdef __riscv
__attribute__((noinline, section(".text.ep0_failure")))
#endif
static bool ep0_failure(struct spv_usb *d, unsigned reason)
{
    if (!d->control_failure)
        d->control_failure = (uint8_t)reason;
    return false;
}

/* Feedback the host never read and a packet in the old format end with
 * their stream. */
#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
static bool retire_playback(struct spv_usb *d)
{
    uint32_t saved, csr;
    unsigned mode = TX_MODE | ISO_MODE;
    if (!rd(d, USB_INDEX, BYTE, &saved))
        return false;
    if (!app_adaptive(&d->app) &&
        (!spv_select(d, 3) || !rd(d, USB_TX_CSR, HALF, &csr) ||
         ((csr & EP_READY) &&
          ((csr & (mode | 8u)) != mode || !spv_command(d, TX_GROUP, mode | TX_FLUSH_CLEAR) ||
           !rd(d, USB_TX_CSR, HALF, &csr) || (csr & (mode | 11u)) != mode))))
        return false;
    return spv_select(d, 7) && rd(d, USB_RX_CSR, HALF, &csr) &&
           (!(csr & EP_READY) ||
            ((csr & ISO_MODE) && spv_command(d, RX_GROUP, ISO_MODE | RX_FLUSH_CLEAR))) &&
           spv_select(d, saved);
}

/* Only a matching, independently ordered completion authorizes commitment.
 * This function cannot read or flush the following setup packet. */
static bool commit_status(struct spv_usb *d, bool success)
{
    struct usb_device *u = &d->app.usb;
    bool address = u->setup[0] == 0 && u->setup[1] == 5;
    bool reconfigure = u->reconfigure;
    bool was_streaming = d->playback && u->live.alt;
    bool handover = d->uart_owner && d->playback && u->setup[0] == 1 && u->setup[1] == 11 &&
                    u->setup[4] == 2 && !u->setup[5];
    app_snapshot(&d->app);
    uint32_t mic_epoch=u->mic.epoch;
    bool mic_exhausted=u->mic.exhausted;
    if (!usb_status_at(u, success, d->ms))
        return !success && u->connected;
    if (u->cleared && !restart_toggle(d))
        return false;
    /* Only a completed OUT alternate owns the pad. Do not re-energize
     * a terminal single-shot observation if the host opens it again. */
    if (handover && success) {
        struct spv_target *t = d->uart_owner;
        bool high = u->live.alt != 0;
        if (!high || (t->pair->phase == PAIR_OFF && !t->pair->fault)) {
            if (high && !(d->gpio_owned ? spv_controls_low(&t->io) : spv_boot_controls(&t->io)))
                return ep0_failure(d, 5);
            if (!spv_pair_pad(t, 14, high))
                return ep0_failure(d, 5);
            d->gpio_owned = true;
        }
    }
    if ((u->mic.epoch!=mic_epoch || u->mic.exhausted!=mic_exhausted) &&
        !spv_mic_flush(d)) return false;
    if (u->control_reply) spv_mic_reply(d,u->service.reply);
    if (address && !spv_update(d, CORE, 255, u->live.address))
        return false;
    if (reconfigure) {
        /* A new playback generation supersedes an unacknowledged
         * change. Retire only that reply. Keep the HID data toggle. */
        if (d->change.reply_owned && d->tx_owned && !d->key_ticket) {
            uint32_t csr;
            if (!spv_select(d, 6) || !rd(d, USB_TX_CSR, HALF, &csr) ||
                (csr & (TX_MODE | ISO_MODE | 8u)) != TX_MODE ||
                ((csr & EP_READY) && !spv_command(d, TX_GROUP, TX_MODE | 8u)) ||
                !spv_select(d, 0))
                return ep0_failure(d, 4);
        }
        /* A waiting reply is still good while its session is. */
        if (!u->service.cached
            || d->change.phase != CLASS_IDLE
            )
            d->queued = false;
        d->tx_owned = false;
        d->change.reply_owned = false;
        d->rx_wait = false;
        /* A committed rate or alternate change can strand old traffic
         * even when the new alternate stays active. Aborted control
         * transfers never reach this point. */
        if (d->playback && (was_streaming || u->live.alt) && !retire_playback(d))
            return ep0_failure(d, 4);
        /* Require confirmed endpoint retirement before accepting new work. */
        if (!known(d, FLUSH_COMPLETE))
            return ep0_failure(d, 4);
    }
    if (!spv_sync(d, reconfigure))
        return ep0_failure(d, 6);
    if (address)
        (void)usb_mark(d, ADDRESS_DONE);
    if (u->setup[0] == 0 && u->setup[1] == 9)
        (void)usb_mark(d, u->live.configuration ? (d->playback ? AUDIO_CONFIGURED : HID_CONFIGURED)
                                                : ADDRESS_DONE);
    if (u->control_reply && !d->queued) {
        memcpy(d->tx, u->service.reply, 64);
        d->queued = true;
    }
    return true;
}

static bool status_expired(const struct spv_usb *d)
{
    return d->bus.strict_cutover && d->waiting_ticket == d->ticket && d->ms - d->waiting_ms >= 100;
}

/* A missing status edge on a device-to-host read cannot authorize a
 * state change. Abandon only its software ticket. No success inference,
 * endpoint flush, or read of the following SETUP. */
static bool abandon_read(struct spv_usb *d)
{
    struct usb_device *u = &d->app.usb;
    if (u->stage != STATUS_EP || !(u->setup[0] & 128) || u->reconfigure ||
        !u->connected)
        return false;
    u->stage = IDLE_EP;
    d->waiting_ticket = 0;
    return true;
}

static bool prior_status(struct spv_usb *d, uint32_t csr)
{
    struct usb_device *u = &d->app.usb;
    if (u->stage != STATUS_EP)
        return true;

    if (status_expired(d)) {
        ++d->app.health.uncertain_status;
        return abandon_read(d);
    }
    /* A finite completion queue may contain an old transfer first. Never
     * borrow its outcome for the current ticket. DATAEND is only a veto. */
    if (!(csr & EP_DATA_PENDING)) {
        for (unsigned attempt = 0; attempt < STATUS_BUDGET; ++attempt) {
            bool success = false;
            uint32_t ticket = d->bus.status(d->bus.ctx, &success);
            if (!ticket)
                break;
            if (ticket == d->ticket)
                return commit_status(d, success);
            if (ticket > d->ticket || attempt + 1 == STATUS_BUDGET)
                return false;
        }
    }
    if (csr & EP_READY) {
        /* Unordered supersession: no evidence of prior success. Report
         * uncertainty and discard pending changes before the new SETUP. */
        ++d->app.health.uncertain_status;
        if (abandon_read(d))
            return true;
        return commit_status(d, false) && !d->bus.strict_cutover;
    }
    return true;
}

static bool control(struct spv_usb *d)
{
    struct usb_device *u = &d->app.usb;
    uint32_t csr, n;
    if (!rd(d, USB_TX_CSR, BYTE, &csr))
        return false;
    if (csr & EP_SENT_STALL) {
        bool had_setup = (csr & EP_READY) != 0;
        if (!d->bus.recover_stall || !d->bus.recover_stall(d->bus.ctx) ||
            !rd(d, USB_TX_CSR, BYTE, &csr) || (csr & EP_SENT_STALL) ||
            (had_setup && !(csr & EP_READY)))
            return ep0_failure(d, 1);
        u->stage = IDLE_EP;
        if (!(csr & (EP_READY | EP_SETUP_END)))
            return true;
    }
    if (csr & EP_SETUP_END) {
        u->stage = IDLE_EP;
        if (!spv_command(d, TX_GROUP, EP_CLEAR_SETUP))
            return false;
        if (!(csr & EP_READY))
            return true;
    }
    if ((csr & 3) == 3)
        return ep0_failure(d, 2); /* unresolved simultaneous ownership */
    if (csr & 2)
        return true;
    if (!prior_status(d, csr))
        return ep0_failure(d, 3);
    if (csr & EP_READY) {
        if (!rd(d, USB_RX_COUNT, BYTE, &n))
            return false;
        if (u->stage == DATA_OUT) {
            if (n != u->length || n > 64 || !n)
                return stall(d);
            if (!spv_fifo(&d->bus, 0, false, d->rx, n))
                return false;
            if (!usb_data(u, d->rx, n))
                return stall(d);
            return spv_command(d, TX_GROUP, 0x48);
        }
        if (n != 8)
            return stall(d);
        if (!spv_fifo(&d->bus, 0, false, d->rx, 8) || d->ticket == UINT32_MAX)
            return false;
        if (!d->saw_setup) {
            (void)usb_mark(d, FIRST_SETUP);
            d->saw_setup = true;
        }
        ++d->ticket;
        d->offset = 0;
        d->requested = d->rx[6] + 256u * d->rx[7];
        if (u->service.session.next && d->ms - u->service.last_ms >= OMEL_IDLE_MS)
            timbre_expire(&u->service);
        if (!usb_setup(u, d->rx))
            return stall(d);
        if (!spv_command(d, TX_GROUP, d->requested ? EP_ACK : EP_FINISH))
            return false;
        return u->stage != DATA_IN || send_control(d);
    }
    if (u->stage == DATA_IN)
        return send_control(d);
    return true;
}

static bool hid_rx(struct spv_usb *d)
{
    uint32_t csr, n;
    if (!rd(d, USB_RX_CSR, HALF, &csr))
        return false;
    if (!(csr & EP_READY))
        return true;
    if (!rd(d, USB_RX_COUNT, HALF, &n) || n > 64 ||
        !spv_fifo(&d->bus, 5, false, d->rx, n) || !spv_command(d, RX_GROUP, csr & 0xfffeu))
        return false;
    if (n == 64) {
        app_snapshot(&d->app);
        uint32_t epoch=d->app.usb.mic.epoch;
        bool exhausted=d->app.usb.mic.exhausted;
        d->queued = usb_report(&d->app.usb, d->app.usb.generation, d->ms, d->rx, n, d->tx);
        /* EP0 does this at status completion. Retire EP1 before the HID
         * reply can acknowledge a permission change on this path too. */
        if ((epoch!=d->app.usb.mic.epoch || exhausted!=d->app.usb.mic.exhausted) &&
            !spv_mic_flush(d)) return false;
        if (d->queued) {
            spv_mic_reply(d,d->tx);
            spv_mic_reply(d,d->app.usb.service.reply);
        }
        if (d->queued && !spv_sync(d, false))
            return false;
    }
    return true;
}

static bool hid_tx(struct spv_usb *d)
{
    uint32_t csr;
    if (!rd(d, USB_TX_CSR, HALF, &csr))
        return false;
    if (csr & EP_READY) {
        d->tx_owned = true;
        return true;
    }
    if (d->change.phase == CLASS_SENT && d->change.reply_owned && d->tx_owned && !d->key_ticket) {
        d->change.phase = CLASS_ACK;
        d->change.since = d->ms;
    }
    d->change.reply_owned = false;
    d->tx_owned = false;
    if (d->key_ticket) {
        struct timbre_consumer *k = &d->app.usb.keys;
        if (k->inflight && k->ticket == d->key_ticket &&
            !timbre_consumer_complete(k, d->key_ticket, true))
            return false;
        d->key_ticket = 0;
        /* EP6 also carries OMEL replies. Complete a media press with
         * neutral before transmitting any waiting controller response.
         * A missing ACK is handled by the existing neutral retry rule. */
        if (k->release && !k->inflight && d->app.usb.service.editor) {
            _Alignas(4) uint8_t neutral[2];
            uint32_t ticket = timbre_consumer_send(k, MEDIA_NONE, neutral);
            if (!ticket || (csr & (TX_MODE | ISO_MODE)) != TX_MODE ||
                !spv_fifo(&d->bus, 6, true, neutral, 2) ||
                !spv_command(d, TX_GROUP, TX_MODE | EP_READY))
                return false;
            d->key_ticket = ticket;
            d->app.key_ms = d->ms;
            d->app.key_late = false;
            d->tx_owned = true;
            return true;
        }
    }
    if (!d->queued)
        return true;
    if ((csr & (TX_MODE | ISO_MODE)) != TX_MODE || !spv_fifo(&d->bus, 6, true, d->tx, 64) ||
        !spv_command(d, TX_GROUP, TX_MODE | EP_READY))
        return false;
    d->change.reply_owned = d->tx[8] == (128 | OMEL_UAC) && !d->tx[25] && d->tx[29];
    if (d->change.phase == CLASS_PENDING && d->change.reply_owned &&
        !memcmp(d->tx+9,d->change.token,8))
        d->change.phase = CLASS_SENT;
    d->tx_owned = true;
    d->queued = false;
    return true;
}

/* Terminal path only. Keep the first specific reason through spv_fail(),
 * which otherwise discards endpoint state during isolation. */
static bool failed(struct spv_usb *d, unsigned path)
{
    if (!d->failed_path)
        d->failed_path = (uint8_t)path;
    return false;
}

static bool endpoints(struct spv_usb *d, uint32_t tx, uint32_t rx)
{
    uint32_t generation = d->app.usb.generation;
    if (tx & 1)
        d->control_serviced = true;
    if ((tx & 1) && (!spv_select(d, 0) || !control(d)))
        return failed(d, 1);
    /* Playback generation changes discard unrelated stale events below.
     * A recording completion belongs to its own epoch. */
    if ((tx & 2) && !spv_mic_complete(d)) return false;
    bool ambiguous = d->bus.strict_cutover && generation != d->app.usb.generation;
    if (generation != d->app.usb.generation) {
        if (!d->bus.retire_endpoints ||
            !d->bus.retire_endpoints(d->bus.ctx, generation, d->app.usb.generation))
            return failed(d, 2);
        /* Old event bits cannot tell us when a packet arrived. After
         * retirement check each enabled OUT ready bit once, even without
         * a second IRQ edge. Never forward the old TX completion. */
        tx = 0;
        rx = 32u | (usb_active(&d->app.usb, PLAY_OUT) ? 128u : 0u);
    }
    if (!usb_active(&d->app.usb, HID_IN))
        return true;
    struct spv_capture *c = &d->capture;
    if (c->produced != c->consumed) {
        __atomic_signal_fence(__ATOMIC_ACQUIRE);
        if (!ambiguous && c->generation == d->app.usb.generation &&
            usb_active(&d->app.usb, PLAY_OUT)) {
            /* The slot is immutable until consumed advances below. Decode
             * in place instead of staging a second packet-sized copy. */
            if (!dispatch_pcm(d, c->length, c->csr, 0, c->bytes))
                return failed(d, 3);
        }
        __atomic_signal_fence(__ATOMIC_RELEASE);
        c->consumed = c->produced;
    }
    if (rx & 128) {
        uint32_t start_rx = load_stamp();
        if (!playback_rx(d))
            return failed(d, 3);
        if (d->uart_owner)
            d->uart_owner->load.packet += load_stamp() - start_rx;
    }
    if (rx & 32)
        d->rx_wait = true;
    if ((tx & 64) && (!spv_select(d, 6) || !hid_tx(d)))
        return failed(d, 4);
    if (d->rx_wait && !d->queued) {
        d->control_serviced = true;
        d->rx_wait = false;
        if (!spv_select(d, 5) || !hid_rx(d))
            return failed(d, 4);
    }
    return !d->queued || d->tx_owned || (spv_select(d, 6) && hid_tx(d)) || failed(d, 4);
}

static bool service(struct spv_usb *d)
{
    uint32_t bus, tx, rx;
    if (!stream_events(d, &bus, &tx, &rx))
        return failed(d, 5);
    bus |= d->deferred_bus;
    tx |= d->deferred_tx;
    rx |= d->deferred_rx;
    d->deferred_bus = 0;
    d->deferred_tx = 0;
    d->deferred_rx = 0;
    if (bus & 4) {
        /* Reset invalidates previously saved work. A coalesced initial
         * RX-ready setup may still be in FIFO zero. */
        bool initial = d->state == USB_WAIT_RESET;
        if (!spv_reset(d))
            return false;
        if (!initial || !(tx & 1))
            return true;
        tx = 1;
        bus = rx = 0;
    } else if (d->state == USB_WAIT_SPEED) {
        if (!spv_negotiate(d))
            return false;
        tx = (tx & 1) | (unsigned)d->pending_setup;
        rx = 0;
    }
    if (d->state == USB_WAIT_SPEED) {
        d->pending_setup = (tx & 1) != 0;
        return true;
    }
    if (d->state != USB_ONLINE)
        return true;
    if ((bus & 3) == 3 || (bus & ~15u) || (tx & ~spv_tx_events(d)) ||
        (rx & ~(d->playback ? 160u : 32u)))
        return failed(d, 5);
    if (bus & 1) {
        if (d->playback && d->app.usb.live.alt && !retire_playback(d)) return false;
        usb_suspend(&d->app.usb);
        if (!spv_mic_flush(d)) return false;
        d->queued = false;
        d->tx_owned = false;
        d->change.reply_owned = false;
        d->rx_wait = false;
        return d->app.usb.connected && spv_sync(d, true);
    }
    if (bus & 2) {
        if (app_adaptive(&d->app) ? !spv_full_speed(d) : !known(d, HIGH_SPEED)) return false;
        if (!known(d, FLUSH_COMPLETE) ||
            !usb_resume(&d->app.usb, true, true) || !spv_sync(d, true))
            return false;
    }
    if (d->capture.produced != d->capture.consumed)
        rx |= 128; /* Drain even if the ready acknowledgement retired the edge. */
    if (d->app.usb.suspended || (!tx && !rx))
        return true;
    /* The polling owner always restores EP0. An IRQ still preserves
     * the interrupted owner's selection. */
    uint32_t saved = 0;
    if (!d->bus.polling && !rd(d, USB_INDEX, BYTE, &saved))
        return false;
    bool ok = endpoints(d, tx, rx);
    ok = ok && capture_health(d);
    return spv_select(d, d->bus.polling ? 0 : saved) && ok;
}

/* Entry represents one delivered hart-zero vectored source 34. A
 * serialized wrapper owns index selection and all FIFO transactions.
 * Reassertion after controller completion requires a fresh delivery. */
bool spv_usb_irq(struct spv_usb *d, uint32_t now_ms)
{
    if (!d || d->busy || !d->irq_live || d->state == USB_FAILED)
        return false;
    d->busy = true;
    d->ms = now_ms;
    bool ok = false;
    for (unsigned pass = 0; pass < IRQ_PASSES; ++pass) {
        bool ready =
            d->bus.poll_ready ? d->bus.poll_ready(d->bus.ctx) :
            known(d, CORE_ACCESS) && known(d, OUTPUT_POLICY_OK) && known(d, PHY_STABLE) &&
            known(d, WATCHDOG_MARGIN);
        if (!ready || !service(d))
            break;
        if (d->deferred_bus || d->deferred_tx || d->deferred_rx || d->bus.pending(d->bus.ctx)) {
            if (pass + 1 == IRQ_PASSES)
                d->stuck_source = true;
            continue;
        }
        ok = known(d, EVENTS_DRAINED);
        break;
    }
    /* Lost status without a second edge cannot be reconstructed by
     * polling unrelated CSR samples. Unresolved writes remain fatal. */
    if (ok && d->bus.strict_cutover) {
        if (d->app.usb.stage != STATUS_EP)
            d->waiting_ticket = 0;
        else if (d->waiting_ticket != d->ticket) {
            d->waiting_ticket = d->ticket;
            d->waiting_ms = now_ms;
        } else if (status_expired(d)) {
            ++d->app.health.uncertain_status;
            ok = abandon_read(d) || failed(d, 6);
        }
    }
    if (!ok)
        (void)spv_fail(d);
    bool completed = d->bus.polling ? d->bus.fence(d->bus.ctx) : spv_irq_complete(d, USB_SOURCE);
    if (!completed && ok)
        (void)spv_fail(d);
    d->busy = false;
    return ok && completed;
}
