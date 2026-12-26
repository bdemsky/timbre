// SPDX-License-Identifier: GPL-3.0-only
#include "application.h"
#include <string.h>

#include "ring.h"
#include "pcm_rate.h"
#include "platform.h"

enum { PREPARE_MS = 100, DMA_DEADLINE_MS = 2, KEY_TIMEOUT_MS = 40, SERIAL_PREFILL = 12 };

void app_snapshot(struct application *a)
{
    a->health.phase = a->stopped         ? AUDIO_COLD
                      : a->health.reason ? AUDIO_INHIBITED
                      : a->draining      ? AUDIO_DRAIN
                      : a->preparing     ? AUDIO_WAIT
                      : a->epoch         ? AUDIO_DIGITAL
                                         : AUDIO_CONTROL;
    a->health.missed = a->missed;
    a->health.generation = a->usb.generation;
    a->health.configuration = a->usb.live.configuration;
    a->health.alternate = a->usb.live.alt;
    a->health.lost_keys = a->lost_keys;
    a->health.feedback_busy = a->feedback_busy;
    a->health.feedback_invalid = a->feedback_invalid;
    a->health.ownership = (uint8_t)((a->owned ? 1 : 0) | (a->staged ? 2 : 0) |
                                    (a->preparing ? 4 : 0) | (a->draining ? 8 : 0));
}

/* Unknown board evidence always withholds admission. No target MMIO. */
static bool qualified(const struct port *p)
{
    if (!p || p->serial_block || !p->verified || !p->respond || !p->submit || !p->prepare)
        return false;
    for (unsigned i = 0; i < REQUIREMENTS; ++i)
        if (!p->verified((enum requirement)i))
            return false;
    return true;
}

/* The independent streaming path uses the pair state machine, never
 * the optional converter worker. Leave both setup APIs and that worker
 * in flash so they cost no streaming instruction memory. */
#ifdef __riscv
#define APP_SETUP __attribute__((noinline, section(".text.session_setup")))
#else
#define APP_SETUP
#endif
APP_SETUP
bool app_direct_prepare(struct application *a, const struct port *p)
{
    /* Cold storage only. Never reinitialize a running or suspect owner. */
    memset(a, 0, sizeof *a);
    a->stopped = true;
    if (!p || !p->respond)
        return false;
    if (p->serial_block) {
        if (p->submit || p->prepare || p->bus.transfer)
            return false;
    } else if (!p->verified || !p->verified(ISOLATION) || !p->verified(WATCHDOG) ||
               !p->verified(USB_PHY) || !p->verified(TIMEBASE))
        return false;
    if (!p->serial_block) return false;
    unsigned budget = 28;
    if (p->serial_block) {
        budget = USB_PCM_MAX;
    }
    struct usb_caps caps = {UAC2, true, 1, 4, 500, budget, 32,
                                  budget == USB_PCM_MAX ? 384000 : 48000,
                                  budget >= 56 ? USB_COMPACT_DUAL : 1};
    if (!p->class_two)
        caps = usb_playback_caps(false);
    if (!timbre_connect(&a->runtime, TIMBRE_NORMAL, &p->board, caps.mode))
        return false;
    a->usb.runtime = &a->runtime;
    if (!usb_headset_attach(&a->usb, &caps, p->mic_requested,
                            p->accessory_valid, p->accessory_raw) ||
        !usb_strings(&a->usb, p->board.manufacturer, p->board.product, p->board.serial) ||
        !usb_resume(&a->usb, true, true))
        return false;
    if (p->mic_require_grant) usb_capture_request(&a->usb,false);
    a->usb.mic.automatic=p->mic_automatic;
    a->independent_usb = true;
    a->stopped = false;
    return true;
}

APP_SETUP
bool app_prepare(struct application *a, const struct port *p)
{
    if (!qualified(p) || !p->receive || !p->stall_ep0) {
        a->stopped = true;
        return false;
    }
    if (!app_direct_prepare(a, p))
        return false;
    a->independent_usb = false;
    return true;
}

/* Only the worker accesses the converter bus. It never reads mutable
 * application state or supplies a pointer to a worker-owned buffer. */
APP_SETUP
void app_converter_work(const struct port *p, uint32_t generation, uint32_t job,
                        struct input_event *result)
{
    *result = (struct input_event){.event = PORT_DAC_DONE, .generation = generation, .ticket = job};
    struct timbre_ready *r = &result->ready;
    r->format = (struct timbre_pcm){48000, 32, 255};
    memcpy(r->approved, p->approved, sizeof r->approved);
    r->status = timbre_dac_prepare(TIMBRE_NORMAL, &p->bus, r->approved, &r->format, &r->report);
}

/* A failed submission may already be visible to DMA. Quarantine both
 * buffers until cold initialization. No cancellation or speculative reuse.
 * Only the independently isolated register port can keep serving USB. */
static bool inhibit(struct application *a, enum audio_fault reason, unsigned detail)
{
    if (!a->independent_usb)
        return false;
    if (!a->health.reason) {
        a->health.reason = (uint8_t)reason;
        a->health.detail = (uint8_t)detail;
        ++a->health.incidents;
        a->staged = false;
        a->epoch = 0;
        timbre_pipe_close(&a->pipe);
        if (a->runtime.state == AUDIO_ERROR)
            a->runtime.state = IDLE;
        timbre_suspend(&a->runtime, false);
    }
    return true;
}

void app_serial_fault(struct application *a, enum audio_fault reason)
{
    if (a->independent_usb && reason >= AUDIO_SERIAL_CLOCK && reason <= AUDIO_PAIR)
        (void)inhibit(a, reason, 0);
}

static bool audio_ready(struct application *a, const struct port *p)
{
    const enum requirement gates[] = {CLOCK_48, I2C_ACK, RAILS, I2S_FRAME};
    for (unsigned i = 0; i < sizeof gates / sizeof gates[0]; ++i) {
        if (!p->verified(gates[i])) {
            (void)inhibit(a, AUDIO_GATE, gates[i]);
            return false;
        }
    }
    return true;
}

/* Caller has verified DMA_IDLE for this transition. */
static bool apply_editor(struct application *a);

static bool configure(struct application *a, const struct port *p)
{
    if (a->owned)
        return false;
    timbre_pipe_close(&a->pipe);
    memset(&a->adaptive,0,sizeof a->adaptive);
    a->epoch = 0;
    a->ticks = 0;
    a->frame_sum = 0;
    a->cursor = 0;
    a->generation = a->usb.generation;
    a->draining = false;
    timbre_suspend(&a->runtime, a->usb.suspended);
    if (a->usb.suspended || !a->usb.live.alt || a->preparing)
        return true;
    if (p->serial_block) {
        struct timbre_editor *editor = a->usb.service.editor;
        unsigned bytes = 1u + a->usb.live.alt;
        unsigned packet = 14u * bytes, prefill = SERIAL_PREFILL, ticks = 8000;
        if (app_adaptive(a)) {
            struct usb_format format;
            if (!usb_format(&a->usb.caps,a->usb.live.alt,a->usb.live.rate,&format))
                return false;
            ticks = format.ticks;
            packet = format.packet;
            prefill = (3u*a->usb.live.rate+999u)/1000u;
        } else
        {
            struct spv_pcm_rate pcm;
            if (!spv_pcm_plan(a->usb.live.rate, 8u * bytes, &pcm))
                return false;
            packet = pcm.packet_bytes;
            /* Two nominal microframes, rounded to a whole six-frame block. */
            prefill = 6u * ((pcm.hz + 23999u) / 24000u);
            a->nominal_feedback = pcm.feedback;
        }
        enum timbre_route route = ISOLATED_SERIAL;
        const struct timbre_format f = {
            a->usb.live.rate, 8u * bytes, ticks, packet, prefill, route, editor ? editor->selected : 1u};
        a->epoch = timbre_pipe_open(&a->pipe, &a->runtime, &f, NULL, NULL);
        if (editor && a->epoch)
            editor->refresh = true;
        /* The first render already has an active DMA reader. Resolve the
         * selected profile here, before any queued PCM or first enable. */
        return (a->epoch && apply_editor(a)) || inhibit(a, AUDIO_ENGINE, 0);
    }
    if (!audio_ready(a, p))
        return a->independent_usb;
    if (!p->submit || !p->prepare)
        return inhibit(a, AUDIO_QUEUE, 0);
    a->preparing = a->generation;
    a->prepare_ms = a->input.ms;
    a->timed_out = false;
    if (a->job != UINT32_MAX && p->prepare(a->generation, ++a->job))
        return true;
    a->preparing = 0;
    return inhibit(a, AUDIO_QUEUE, 0);
}

static bool apply_editor(struct application *a)
{
    struct timbre_editor *editor = a->usb.service.editor;
    if (editor && editor->refresh) {
        /* Change the DSP without discarding incoming PCM. No converter reinitialization,
         * no access to an already submitted block. */
        struct timbre_runtime *r = &a->runtime;
        unsigned slot = editor->selected;
        if (!slot || slot > TIMBRE_SLOTS)
            return false;
        /* Decide whether a live spatial transition is possible before
         * preparing the new profile. During a mute bridge this runs on
         * every block, but only the final request needs to be built. */
        struct measured_choice c = timbre_renderer(editor, slot);
        struct measured *m = &r->audio.space.path[0].binaural;
        bool live = r->audio.gain > 0;
        if (live && (!r->audio.space.measured || r->audio.fade_left ||
                     editor->balance != m->balance || editor->width != m->width ||
                     editor->feed != m->feed || editor->listen[slot-1].depth != m->depth ||
                     editor->listen[slot-1].room != m->room ||
                     !measured_changeable(m, c))) {
            r->audio.plan.step = 0; /* Mute instead of waiting for it. */
            return true;
        }
        const struct timbre_slot *s = &r->bank.user[slot - 1];
        struct timbre_profile active = s->profile;
        timbre_effective(editor, slot, &active);
        if (live) {
            if (!timbre_eq_prepare(&r->audio, &active))
                return true;
            measured_change(m, c, editor->speakers != 0);
            if (!timbre_eq_fade(&r->audio, &active))
                return false;
            ++r->audio.space.switches;
            r->slot = slot;
            r->active_revision = s->revision;
            r->effective_preamp_db = active.eq ? active.preamp_db : 0;
            editor->refresh = false;
            return true;
        }
        uint32_t clipped = r->audio.clipped, under = r->audio.underruns, over = r->audio.overruns;
        uint32_t malformed = r->audio.malformed;
        /* Same stream and format. audio_open leaves the raw queue intact. */
        unsigned head = r->audio.head, used = r->audio.used;
        if (!timbre_audio_open(&r->audio, r->audio.rate, r->audio.bytes * 8u, &active))
            return false;
        r->audio.head = head;
        r->audio.used = used;
        if (c.mode) {
            r->audio.space.measured = true;
            measured_open(&r->audio.space.path[0].binaural, r->audio.rate, c, editor->speakers != 0,
                          editor->balance);
            m->width = editor->width;
            m->feed = editor->feed;
            m->depth = editor->listen[slot - 1].depth;
            m->room = editor->listen[slot - 1].room;
            if (c.mode == M_LAB24 && !personal_prepare(m, editor->tuning[slot - 1]))
                return false;
        }
        r->audio.clipped = clipped;
        r->audio.underruns = under;
        r->audio.overruns = over;
        r->audio.malformed = malformed;
        r->slot = slot;
        r->active_revision = s->revision;
        r->effective_preamp_db = active.eq ? active.preamp_db : 0;
        a->staged = false;
        editor->refresh = false;
    }
    return true;
}

static bool converter_done(struct application *a, const struct port *p)
{
    const struct input_event *e = &a->input;
    if (!a->preparing || e->generation != a->preparing || e->ticket != a->job)
        return true;
    a->preparing = 0;
    if (e->generation != a->usb.generation)
        return p->verified(DMA_IDLE) && configure(a, p);
    if (a->timed_out || e->ms - a->prepare_ms >= PREPARE_MS ||
        e->ready.status != DAC_PREPARED_MUTED ||
        memcmp(e->ready.approved, p->approved, sizeof p->approved) || !p->verified(DMA_IDLE)) {
        if (!a->independent_usb)
            return true;
        return inhibit(a, e->ms - a->prepare_ms >= PREPARE_MS ? AUDIO_TIMEOUT : AUDIO_CONVERTER,
                       e->ready.status);
    }
    struct timbre_editor *editor = a->usb.service.editor;
    const struct timbre_format f = {
        48000, 16, 8000, 28, 12, DUAL_MONO, editor ? editor->selected : 1u};
    a->epoch = timbre_pipe_open_prepared(&a->pipe, &a->runtime, &f, &e->ready);
    if (editor && a->epoch)
        editor->refresh = true;
    return (a->epoch != 0 && apply_editor(a)) || inhibit(a, AUDIO_ENGINE, 0);
}

/* USB stores total loss in half-dB steps. The renderer applies only
 * the part not already provided by the converter, even while draining. */
static unsigned pcm_loss(struct application *a)
{
    unsigned loss = timbre_loss(a->usb.service.editor, a->usb.live.loss);
    return loss > a->converter_loss ? loss - a->converter_loss : 0;
}

/* Only USB control transactions change requested gain. Inhibit the
 * renderer independently, including any staged but unsubmitted block. */
static bool transition(struct application *a, const struct port *p)
{
    a->staged = false;
    if (a->epoch && !timbre_volume(&a->runtime.audio, pcm_loss(a), true))
        return false;
    if (!a->owned)
        return (p->serial_block || p->verified(DMA_IDLE)) && configure(a, p);
    if (!a->draining) {
        a->draining = true;
        a->drain_ms = a->input.ms;
        a->cancel_attempted = false;
    }
    return true;
}

bool app_usb_commit(struct application *a, const struct port *p, bool reconfigure)
{
    if (a->stopped)
        return false;
    if (a->health.reason)
        return true;
    if (a->usb.service.editor && a->usb.service.editor->refresh)
        a->staged = false;
    if (a->staged && (a->usb.live.mute || pcm_loss(a) > a->runtime.audio.attenuation))
        memset(a->second ? a->block : a->alternate, 0, sizeof a->block);
    return !reconfigure || transition(a, p) || inhibit(a, AUDIO_RETIREMENT, 0);
}

static bool submit_block(struct application *a, const struct port *p)
{
    if (a->ticket == UINT64_MAX || a->owned)
        return false;
    a->owned = true;
    a->retired = false;
    a->submit_ms = a->input.ms;
    return p->submit(a->generation, ++a->ticket, a->second ? a->alternate : a->block, 6) ||
           inhibit(a, AUDIO_SUBMISSION, 0);
}

/* Retirement and independent quiescence may arrive in either order.
 * Never cache an idle observation from before retirement. */
static bool release(struct application *a, const struct port *p)
{
    if (!a->retired || !p->verified(DMA_IDLE))
        return true;
    a->owned = false;
    a->retired = false;
    if (a->draining)
        return configure(a, p);
    if (!a->staged)
        return true;
    a->staged = false;
    a->second = !a->second;
    return submit_block(a, p);
}

static bool heartbeat(struct application *a, const struct port *p)
{
    uint32_t now = a->input.ms;
    if (a->preparing && now - a->prepare_ms >= PREPARE_MS) {
        a->timed_out = true;
        if (a->independent_usb)
            return inhibit(a, AUDIO_TIMEOUT, 0);
    }
    if (!a->owned)
        return true;
    if (!a->draining && now - a->submit_ms >= DMA_DEADLINE_MS && !transition(a, p))
        return false;
    if (a->draining && !a->retired && !a->cancel_attempted &&
        now - a->drain_ms >= DMA_DEADLINE_MS) {
        a->cancel_attempted = true;
        if (p->cancel)
            a->retired = p->cancel(a->generation, a->ticket);
    }
    return release(a, p);
}

static bool render(struct application *a, const struct port *p)
{
    unsigned frames = 6;
    if (p->serial_block) {
        frames = a->input.length ? a->input.length : BLOCK_FRAMES;
        if (!spv_render_span(frames, p->serial_capacity))
            return false;
    }
    struct timbre_editor *editor = a->usb.service.editor;
    if (p->serial_block && a->pipe.primed) phone_listen(&a->phone, &a->usb, &a->runtime, frames);
    /* Do not enter profile preparation or reserve its stack frame for
     * each steady render. Editor changes run in the same foreground loop. */
    if (editor && editor->refresh && !apply_editor(a))
        return false;
    if (a->staged) {
        /* A second missed deadline invalidates the backlog. Re-prime
         * from new data after an explicit quiet block. */
        ++a->missed;
        timbre_flush(&a->runtime.audio);
        a->pipe.primed = false;
    }
    bool second = a->owned ? !a->second : a->second;
    unsigned loss = pcm_loss(a);
    struct timbre_frame *out = p->serial_block ? p->serial_block :
                               second ? a->alternate : a->block;
    uint32_t begin = load_stamp();
    struct timbre_peaks meter;
    bool was_primed=a->pipe.primed;
    if (!timbre_interval(&a->pipe, a->epoch, out, frames, loss,
                         a->pair_quiet || a->usb.live.mute ||
                             (editor && editor->refresh && !timbre_eq_preparing(&a->runtime.audio)), &meter))
        return false;
    if (app_adaptive(a) && was_primed && !a->pipe.primed) {
        /* Reject a partial tail that still depends on old FIR history. */
        a->runtime.audio.used=0;
        memset(&a->adaptive,0,sizeof a->adaptive);
    }
    if (editor)
        timbre_post_interval(editor, out, frames, a->pipe.primed && a->runtime.audio.gain != 0, &meter);
    a->dsp_cycles = load_stamp() - begin;
    if (p->serial_block)
        return true;
    if (a->owned) {
        a->staged = true;
        return release(a, p);
    }
    return p->verified(DMA_IDLE) && submit_block(a, p);
}

/* One independent eight-microframe measurement per event. A rolling
 * window smooths quantization even while the IN endpoint is busy. */
static bool feedback(struct application *a, const struct port *p)
{
    if (a->usb.caps.mode==UAC1) return true;
    /* A ring cursor indicates bus progress, not sample clock rate. Use
     * nominal feedback with bounded queue correction until LRCLK is known. */
    unsigned frames = a->input.observed_frames;
    if (p->serial_block && frames)
        return false;
    if (!p->serial_block && (frames < 47 || frames > 49)) {
        ++a->feedback_invalid;
        return true;
    }
    uint8_t reply[4];
    if (!p->serial_block) {
        /* Only a measured frame source has history. The serial path
         * always receives zero here and uses DMA occupancy below. */
        if (a->ticks == sizeof a->history)
            a->frame_sum -= a->history[a->cursor];
        else
            ++a->ticks;
        a->history[a->cursor] = (uint8_t)frames;
        a->cursor = (a->cursor + 1u) % sizeof a->history;
        a->frame_sum += frames;
        if (timbre_feedback(&a->runtime, a->frame_sum, 8 * a->ticks, reply) != 4)
            return false;
    }
    /* Steer from queued frames. Bound total correction to
     * roughly 1000 ppm and preserve fractional rate at the host. */
    int rate;
    if (p->serial_block) {
        /* At 384 kHz the guard alone consumes 79 blocks. Begin correcting
         * earlier so ordinary clock drift leaves room for a control pass. */
        const struct spv_pcm_rate pcm = {.feedback = a->nominal_feedback};
        unsigned inset = pcm.feedback > (12u<<16) ? 68 : 16;
        bool fast = pcm.feedback > (24u << 16);
        rate = (int)spv_pcm_feedback(&pcm, a->input.queued_frames,
            (fast ? FAST_LOW : RING_LOW + inset) * BLOCK_FRAMES,
            (fast ? FAST_HIGH : RING_HIGH - inset) * BLOCK_FRAMES);
    } else
    {
        int trim = (64 - (int)a->runtime.audio.used) * 4;
        rate = (int)reply[0] + 256 * (int)reply[1] + 65536 * (int)reply[2] + trim;
        const int nominal = 6 << 16;
        if (rate > nominal + 393)
            rate = nominal + 393;
        if (rate < nominal - 393)
            rate = nominal - 393;
    }
    for (unsigned i = 0; i < 4; ++i)
        reply[i] = (uint8_t)((unsigned)rate >> (8 * i));
    if (!p->respond(p->output, a->generation, FEEDBACK_IN, reply, 4, 0))
        ++a->feedback_busy;
    return true;
}

/* Keep the timer in fast memory. Prevent GCC from merging the control
 * reply buffer into the audio frame even when optimizing for size. */
#ifdef __riscv
__attribute__((noinline))
#endif
static bool service_control(struct application *a, const struct port *p)
{
    struct input_event *e = &a->input;
    struct usb_device *u = &a->usb;
    uint8_t reply[64];
    if (e->event == PORT_STOP)
        return false;
    if (e->event == PORT_DAC_DONE)
        return converter_done(a, p);
    if (e->event == PORT_DONE) {
        if (e->generation != a->generation || e->ticket < a->ticket)
            return true;
        if (e->ticket != a->ticket)
            return false;
        if (!a->owned)
            return true;
        if (!e->success || !e->idle)
            return a->draining || transition(a, p);
        a->retired = true;
        return release(a, p);
    }
    if ((e->event == PORT_TIMER || (e->event == PORT_KEYS && e->generation == u->generation)) &&
        u->keys.inflight && !a->key_late && e->ms - a->key_ms >= KEY_TIMEOUT_MS) {
        ++a->lost_keys;
        /* The serial USB owner still holds the exact EP6 transfer until
         * completion or reconfiguration. A slow host must not generate
         * speculative release tickets or displace the waiting OMEL reply. */
        if (p->serial_block)
            a->key_late = true;
        else if (!timbre_consumer_complete(&u->keys, u->keys.ticket, false))
            return false;
    }
    if (e->event == PORT_TIMER)
        return heartbeat(a, p);
    if (e->generation != u->generation)
        return true;
    if (e->length > sizeof e->bytes)
        return false;
    switch (e->event) {
    case PORT_RESET:
    case PORT_SUSPEND:
        if (e->event == PORT_SUSPEND)
            usb_suspend(u);
        else {
            usb_reset(u, false);
            if (!usb_resume(u, true, true))
                return false;
        }
        return u->connected && transition(a, p);
    case PORT_RESUME:
        return u->suspended && usb_resume(u, true, true) && transition(a, p);
    case PORT_SETUP:
        if (u->service.session.next && e->ms - u->service.last_ms >= OMEL_IDLE_MS)
            timbre_expire(&u->service);
        return (e->length == 8 && usb_setup(u, e->bytes)) || (p->stall_ep0 && p->stall_ep0());
    case PORT_DATA_IN:
        if (u->stage != DATA_IN || !usb_data(u, e->bytes, e->length))
            return p->stall_ep0 && p->stall_ep0();
        if (!p->respond(p->output, u->generation, 0, e->bytes, e->length, 0))
            u->stage = DATA_IN;
        return true;
    case PORT_DATA_OUT:
        return (u->stage == DATA_OUT && usb_data(u, e->bytes, e->length)) ||
               (p->stall_ep0 && p->stall_ep0());
    case PORT_STATUS:
        if (!usb_status_at(u, e->success, e->ms))
            return !e->success && u->connected;
        if (u->setup[0] == 0x21 && u->setup[1] == 9 && u->setup[2] == 7 && u->control_reply)
            (void)p->respond(p->output, u->generation, HID_IN, u->service.reply, 64, 0);
        return app_usb_commit(a, p, u->reconfigure);
    case PORT_KEY_DONE:
        if (!u->keys.inflight || e->ticket != u->keys.ticket)
            return true;
        return timbre_consumer_complete(&u->keys, u->keys.ticket, e->success);
    case PORT_KEYS: {
        /* A second byte marks a press that only moves the host's volume. */
        bool follow = e->length == 2 && p->serial_block;
        bool gesture = follow || (e->length == 1 && p->serial_block);
        if (!gesture && (e->length != 3 || e->bytes[0] > 1 || e->bytes[1] > 1 || e->bytes[2] > 1))
            return false;
        struct timbre_editor *ed = u->service.editor;
        /* A debounced local tap is independent of any earlier track
         * command. Raw contact events still use the shared scanner. */
        bool local = gesture ? (e->bytes[0]==MEDIA_UP || e->bytes[0]==MEDIA_DOWN) :
                               (!u->keys.release && !u->keys.inflight);
        if (ed && ed->local_keys && local && !follow) {
            enum timbre_key k = gesture ? (e->bytes[0]==MEDIA_UP ? KEY_UP : KEY_DOWN) :
                timbre_button(&u->keys.keys, e->ms, e->bytes[0] != 0,
                                              e->bytes[1] != 0, e->bytes[2] != 0);
            unsigned loss = u->live.loss;
            /* USB can set half dB levels even in whole dB button mode.
             * Align on the first tap without jumping past the next step. */
            unsigned step = ed->steps == 60 && !(loss & 1) ? 2u : 1u;
            if (k == KEY_UP)
                loss = loss > step ? loss - step : 0;
            if (k == KEY_DOWN && loss < 120)
                loss = loss + step > 120 ? 120 : loss + step;
            if (loss < u->service.converter_loss)
                loss = u->service.converter_loss;
            u->live.loss = (uint8_t)loss;
            return app_usb_commit(a, p, false);
        }
        if (gesture && e->bytes[0] && (u->keys.inflight || u->keys.release))
            ++a->lost_keys; /* never delay a second host action */
        uint32_t ticket = gesture ? timbre_consumer_send(&u->keys,e->bytes[0],reply) :
            usb_key_poll(u, e->ms, e->bytes[0] != 0, e->bytes[1] != 0, e->bytes[2] != 0, reply);
        if (!ticket)
            return true;
        a->key_ms = e->ms;
        a->key_late = false;
        if (p->respond(p->output, u->generation, HID_IN, reply, 2, ticket))
            return true;
        return timbre_consumer_complete(&u->keys, ticket, false);
    }
    case PORT_HID:
        if (!usb_report(u, e->generation, e->ms, e->bytes, e->length, reply))
            return true;
        /* A lost read reply is retried by the host. No DMA ownership
         * changes and no blocking waits on the control endpoint. */
        (void)p->respond(p->output, u->generation, HID_IN, reply, sizeof reply, 0);
        return true;
    default:
        return false;
    }
}

/* Keep the 64-byte control reply and timer/key dispatch out of the
 * per-packet path. Ignore obsolete generations before inspecting lengths. */
static bool service(struct application *a, const struct port *p, const uint8_t *pcm)
{
    struct input_event *e = &a->input;
    if (e->event != PORT_RENDER && e->event != PORT_PCM && e->event != PORT_FEEDBACK)
        return service_control(a, p);
    if (e->generation != a->usb.generation || !a->epoch || a->draining ||
        !usb_active(&a->usb, PLAY_OUT))
        return true;
    if (e->event != PORT_PCM && e->length > sizeof e->bytes)
        return false;
    switch (e->event) {
    case PORT_FEEDBACK:
        return feedback(a, p);
    case PORT_PCM: {
        unsigned stride = 2u * a->runtime.audio.bytes;
        if (!stride || stride > 8u)
            return false;
        bool malformed = e->truncated || e->length > a->pipe.max_packet ||
                         e->length > sizeof e->bytes || e->length % stride;
        if (malformed) {
            ++a->runtime.audio.malformed;
            return true;
        }
        struct timbre_audio *audio = &a->runtime.audio;
        unsigned incoming = e->length / stride;
        /* Leave room for a fractional insertion on nonempty Class 1 packets. */
        bool trim = incoming + (app_adaptive(a) && incoming) > TIMBRE_QUEUE - audio->used;
        if (trim)
            ++audio->overruns;
        /* During inhibited setup, retain only the most recent prefill.
         * Otherwise waiting for clocks repeatedly overflows the USB queue.
         * Once rendering starts, let normal feedback control occupancy. */
        else
            trim = p->serial_block && a->pair_quiet && !a->pipe.primed && incoming;
        /* Skip to the newest prefill. The output keeps running. */
        if (trim) {
            unsigned keep = incoming < a->pipe.prefill ? a->pipe.prefill - incoming : 0;
            if (audio->used > keep) {
                unsigned drop = audio->used - keep;
                audio->head = (audio->head + drop) % TIMBRE_QUEUE;
                audio->used -= drop;
            }
        }
        if (!timbre_receive(&a->pipe,a->epoch,pcm,e->length)) return false;
        if (app_adaptive(a) && e->length) {
            if (!adaptive_packet(&a->adaptive,&a->pipe,e->length/stride)) return false;
            a->runtime.audio.clipped+=a->adaptive.clipped;
            a->adaptive.clipped=0;
        }
        return true;
    }
    case PORT_RENDER:
        return render(a, p);
    default:
        return false;
    }
}

bool app_dispatch(struct application *a, const struct port *p)
{
    return app_dispatch_from(a, p, a->input.bytes);
}

bool app_dispatch_from(struct application *a, const struct port *p,
                       const uint8_t pcm[static APP_PACKET_MAX])
{
    if (a->stopped)
        return false;
    if (p->serial_block) {
        if (!a->independent_usb)
            return false;
        if (a->health.reason)
            return true;
        switch (a->input.event) {
        case PORT_PCM:
        case PORT_RENDER:
        case PORT_FEEDBACK:
        case PORT_TIMER:
        case PORT_KEYS:
            return service(a, p, pcm) || inhibit(a, AUDIO_ENGINE, a->input.event);
        default:
            return false;
        }
    }
    if (p->verified(WATCHDOG) && p->verified(USB_PHY) && p->verified(ISOLATION) &&
        p->verified(TIMEBASE)) {
        enum port_event event = a->input.event;
        bool audio = event == PORT_RENDER || event == PORT_PCM || event == PORT_FEEDBACK ||
                     event == PORT_DONE || event == PORT_DAC_DONE || event == PORT_TIMER;
        if (a->independent_usb && audio && a->health.reason)
            return true;
        if (a->independent_usb && event == PORT_KEYS)
            return service(a, p, pcm);
        if (a->independent_usb && event == PORT_TIMER && !a->epoch && !a->preparing)
            return service(a, p, pcm);
        if (!audio_ready(a, p)) {
            if (a->independent_usb && audio)
                return true;
        } else if (service(a, p, pcm))
            return true;
        else if (audio && inhibit(a, AUDIO_ENGINE, event))
            return true;
    }
    /* Keep a possibly live DMA buffer intact. No analog path exists here. */
    a->stopped = true;
    if (!a->owned)
        timbre_pipe_close(&a->pipe);
    usb_reset(&a->usb, true);
    return false;
}
