// SPDX-License-Identifier: GPL-3.0-only
#include "ring.h"
#include "timbre/service.h"
#include "pcm_rate.h"
#include "first.h"
#include "usb_bus.h"
#include <string.h>

/* Isolated sink only. These software margins are hypotheses, not measured
 * prefetch limits. Six frames take 125 us at 48 kHz. Never busy-wait for progress. */
enum {
    LEAD = RING_LEAD,
    CURSOR_LAG = 4,
    MAX_BATCH = 4,
    MAX_GAP_US = 500,
    BLOCK_BYTES = BLOCK_FRAMES * 8,
    MIN_DISTANCE = (RING_GUARD - MAX_BATCH - 1) * BLOCK_BYTES + 4,
    RING_CONTROL = 0x0c55fc06
};
_Static_assert(LEAD > MAX_BATCH + 1 && LEAD + MAX_BATCH < RING_BLOCKS,
               "publication must be ahead of reader within this revolution");
_Static_assert(RING_GUARD > MAX_BATCH + 1 && RING_GUARD < RING_LOW &&
               RING_LOW < RING_LEAD && RING_LEAD < RING_HIGH && RING_HIGH < RING_CAP &&
               RING_CAP + MAX_BATCH < RING_BLOCKS, "elastic ring geometry");
_Static_assert(RING_BYTES == 19200, "reviewed DMA extent");

/* Round reader progress up to a word. The publication interval includes
 * pauses after the last time check, all stores and the final fence. */
static unsigned exposure(const struct spv_ring_plan *p)
{
    return CURSOR_LAG + p->prefetch_bytes + 4u * ((96u * p->publication_us + 999u) / 1000u);
}

/* Freeze geometry for the life of the DMA owner. Two 32-bit words/frame,
 * round exposure up to a word and time-to-lap down to a microsecond. */
#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
bool spv_ring_timing(const struct spv_ring_plan *p, unsigned rate, struct spv_ring_timing *out)
{
    struct spv_pcm_rate pcm;
    if (!p || !out || !spv_pcm_plan(rate, 32, &pcm) || !p->prefetch_bytes ||
        p->prefetch_bytes > RING_BYTES || p->publication_us < MAX_GAP_US ||
        p->publication_us > 1000)
        return false;
    unsigned scale = 16u / pcm.divider;
    unsigned batch = MAX_BATCH * scale;
    unsigned guard = RING_GUARD + 9u * (scale - 1);
    unsigned minimum = (guard - batch - 1) * BLOCK_BYTES + 4;
    unsigned words = (2u * rate * p->publication_us + 999999u) / 1000000u;
    unsigned exposed = CURSOR_LAG + p->prefetch_bytes + 4u * words;
    if (exposed >= minimum || guard >= RING_LOW || batch + RING_CAP >= RING_BLOCKS)
        return false;
    *out = (struct spv_ring_timing){rate, pcm.turn_us, batch, guard, minimum, exposed};
    return true;
}

SPV_SETUP
bool spv_ring_plan_valid(const struct spv_ring_plan *p)
{
    return p && p->serial.pcm_bits == 32 && p->serial.pads_owned &&
           p->serial.clock_receiver_isolated && spv_serial_rate(p->serial.source_hz, 16, 48000) &&
           p->dma.exclusive_quiescent && p->dma.coherent_local_ram && p->dma.unit == COUNT_BYTES &&
           p->circular_source && p->isolated_sink && p->prefetch_bytes &&
           p->prefetch_bytes <= RING_BYTES && p->publication_us >= MAX_GAP_US &&
           p->publication_us <= 1000 && exposure(p) < MIN_DISTANCE &&
           (p->remaining == BYTES_LEFT || p->remaining == BYTES_LEFT_MINUS_ONE);
}

void spv_ring_quarantine(struct spv_ring *ring)
{
    if (!ring || ring->digital.dma != DMA_ACTIVE)
        return;
    struct spv_usb *owner = ring->digital.owner;
    spv_coax_stop(ring);
    ring->digital.dma = DMA_QUARANTINED;
    ring->disable_requested =
        wr(owner, DMA_ENABLE, WORD, DMA_DISABLE_CH2) && owner->bus.fence(owner->bus.ctx);
}

static bool fail(struct spv_target *target, enum audio_fault fault)
{
    spv_pair_abort_reason(target, STREAM_LOST, fault);
    spv_ring_quarantine(target->ring);
    app_serial_fault(&target->usb.app, fault);
    return false;
}

#ifdef __riscv
__attribute__((noinline, section(".text.converter_setup")))
#endif
static bool start(struct spv_target *target, uint32_t us)
{
    struct spv_ring *ring = target->ring;
    struct spv_usb *owner = &target->usb;
    uint32_t address, pending;
    if (!spv_ring_timing(target->plan, owner->app.usb.live.rate, &ring->timing))
        return fail(target, AUDIO_SERIAL_CLOCK);
    if (!spv_ring_address(ring, &address))
        return fail(target, AUDIO_SERIAL_DMA);
    if (!target->binding.experiment || target->binding.experiment->stage != PROBE_DIGITAL ||
        !spv_ports_held(target))
        return fail(target, AUDIO_SERIAL_CLOCK);
    ring->digital.dma = DMA_QUARANTINED;
    const struct spv_field enable = {DMA_GATE, DMA_GATE};
    /* Reserve the entire ring for this boot. The cold owner zeroes the
     * array before USB exposure. No interrupt shadow or channel 7. */
    if (!spv_configure(owner, RESET, enable) || !spv_configure(owner, GATE, enable) ||
        !rd(owner, DMA_PENDING, WORD, &pending) || (pending & DMA_CH2) ||
        !wr(owner, CHANNEL, WORD, address) || !wr(owner, CHANNEL + 4, WORD, 3) ||
        !wr(owner, CHANNEL + 8, WORD, ASP_FIFO) || !wr(owner, CHANNEL + 12, WORD, 3) ||
        !wr(owner, DMA_CONTROL, WORD, RING_CONTROL) ||
        !wr(owner, CHANNEL + 16, WORD, RING_BYTES - 1) || !owner->bus.fence(owner->bus.ctx))
        return fail(target, AUDIO_SERIAL_DMA);
    unsigned readers = DMA_START_CH2;
    if (!spv_coax_arm(target, address)) {
        spv_coax_stop(ring);
        return fail(target, AUDIO_SERIAL_DMA);
    }
    if (ring->coax.enabled)
        readers |= COAX_START;
    /* USB activation and channel configuration ran with the reader off.
     * Anchor both deadlines just BEFORE enable, including the write itself.
     * Keep the original pump timestamp for full service diagnostics. */
    uint64_t before;
    if (!spv_time(&owner->bus, &before) ||
        before - target->previous > UINT32_MAX - target->fraction)
        return fail(target, AUDIO_SERIAL_DEADLINE);
    uint32_t scale = target->binding.ticks_per_us;
    us += ((uint32_t)(before - target->previous) + target->fraction % scale) / scale;
    ring->digital.dma = DMA_ACTIVE;
    if (!wr(owner, DMA_ENABLE, WORD, readers))
        return fail(target, AUDIO_SERIAL_DMA);
    /* Cold owner zeroed the entire ring. Match the quiet fill target. */
    ring->ahead = owner->app.usb.live.rate > 192000 ? FAST_LEAD : LEAD;
    ring->last_us = us;
    ring->advanced_us = us;
    ring->last_feedback_ms = target->elapsed_ms;
    return true;
}

/* Both offsets belong to the same single revolution. */
static inline unsigned distance(unsigned from, unsigned to)
{
    return to >= from ? to-from : RING_BYTES-from+to;
}

static bool cursor(struct spv_target *target, unsigned *position)
{
    uint32_t remaining;
    unsigned address = DMA_REMAINING;
    if (!stream_read(&target->usb, address, WORD, &remaining))
        return false;
    unsigned bytes = (remaining & 0xffffu) + (target->plan->remaining == BYTES_LEFT_MINUS_ONE);
    if (!bytes || bytes > RING_BYTES || (bytes & 3u))
        return false;
    *position = RING_BYTES - bytes;
    return true;
}

enum publication_result {
    COMMITTED = 1,
    GAP_LIMIT,
    BAD_CURSOR,
    CURSOR_JUMP,
    SHORT_LEAD,
    BAD_CLOCK,
    PRE_LIMIT,
    FENCE_FAILED,
    POST_CLOCK,
    POST_LIMIT,
    INITIAL_CURSOR,
    BATCH_LIMIT,
    STALLED
};
static uint32_t age(uint64_t ticks, uint64_t origin)
{
    return ticks - origin >= UINT32_MAX ? UINT32_MAX : (uint32_t)(ticks - origin);
}

/* Record the first successful block, superseded only by a failure.
 * Capture before quarantine. No additional peripheral reads on a fault. */
static bool record(struct spv_target *t, enum publication_result result, unsigned old,
                   unsigned current, unsigned checked, unsigned destination, uint32_t before,
                   uint32_t after)
{
    struct timbre_hardware *h = t->binding.experiment;
    if (h && h->bench_audio && (!h->publication.result || result != COMMITTED))
        h->publication = (struct timbre_publication){result,      old,    current, checked,
                                                     destination, before, after,   t->ring->blocks};
    if (result == COMMITTED)
        return true;
    /* Capture before abort changes phase or a later SET_CUR changes USB.
     * This is the reader rate, not necessarily the new host request. */
    if (!t->reader_fault.rate) {
        t->reader_fault.rate = t->ring->timing.rate;
        t->reader_fault.generation = t->usb.app.usb.generation;
        t->reader_fault.ahead = t->ring->ahead;
        t->reader_fault.queued = t->usb.app.runtime.audio.used;
        t->reader_fault.bits = (uint8_t)(8u * t->usb.app.runtime.audio.bytes);
        t->reader_fault.phase = t->pair ? (uint8_t)t->pair->phase : 0;
    }
    return fail(t, result == FENCE_FAILED     ? AUDIO_SERIAL_DMA
                   : result >= INITIAL_CURSOR ? AUDIO_SERIAL_PROGRESS
                                              : AUDIO_SERIAL_DEADLINE);
}

/* Serialized owner. Render and feedback have no packet payload. Fill
 * only the fields consumed by service() instead of clearing and copying
 * a maximum-sized USB packet at every dispatch. */
static bool event(struct spv_target *t, enum port_event kind, unsigned frames)
{
    if (t->usb.busy)
        return false;
    struct input_event *e = &t->usb.app.input;
    e->event = kind;
    e->generation = t->usb.app.usb.generation;
    e->ms = t->elapsed_ms;
    e->length = frames;
    e->observed_frames = 0;
    e->queued_frames = t->ring->ahead * BLOCK_FRAMES;
    return spv_audio_event(&t->usb, e) && !t->usb.app.health.reason;
}

bool spv_restart_wanted(const struct spv_target *t)
{
    const struct application *a = &t->usb.app;
    const struct timbre_editor *e = a->usb.service.editor;
    if (a->usb.mic.offer == MIC_STOPPING) return false; /* USB leaves first */
    const struct spv_pair *p = t->pair;
    if (a->usb.live.rate != t->ring->timing.rate)
        return true;
    if (!p)
        return false;
    if (p->dsd != a->pipe.dop)
        return true;
    return e && (
        (!p->dsd && p->coax != e->coax) ||
        (e->range_mask == 3 && e->converter_running && e->high_range != p->binding.boosted));
}

bool spv_ring_service(struct spv_target *target, uint32_t elapsed_ticks)
{
    if (!target || !target->ring || !target->plan || !target->binding.ticks_per_us)
        return false;
    struct spv_ring *ring = target->ring;
    struct spv_usb *owner = &target->usb;
    uint32_t now = target->pump_us;
    bool live = owner->app.epoch && usb_active(&owner->app.usb, PLAY_OUT);
    if (target->draining_download)
        live = false;
    if (owner->app.usb.mic.offer == MIC_STOPPING)
        live = false;
    if (ring->digital.dma == DMA_FREE && target->pair) {
        struct spv_pair *p = target->pair;
        if (!live && p->phase == PAIR_OFF
            && !target->draining_download
            )
            return true;
        if (!spv_pair_service(target, live, false))
            return false;
        if (!live || p->phase != INTERFACE_SETUP || p->shutdown != SHUT_NONE || p->locked != 3)
            return true;
    }
    if (ring->digital.dma == DMA_FREE)
        return !live || start(target, now);
    if (ring->digital.dma != DMA_ACTIVE)
        return false;
    /* Drain the previous clock domain on its own time base. No new
     * PCM enters that reader even if the host already resumed OUT. */
    if (live && spv_restart_wanted(target)) {
        if (!target->pair)
            return fail(target, AUDIO_SERIAL_CLOCK);
        live = false;
    }
    unsigned batch = ring->timing.batch, minimum = ring->timing.minimum;
    unsigned exposed = ring->timing.exposure;
    unsigned old = ring->position;
    /* A sample gap spanning the committed lead can hide reader wrap or
     * replay. The shorter publication budget still applies inside a pass. */
    bool late = !spv_lead_covers(&ring->timing, ring->ahead, now-ring->last_us);
    unsigned turn_us = ring->timing.turn_us, guard = ring->timing.guard;
    if (late) {
        struct timbre_hardware *hw = target->binding.experiment;
        if (hw && !hw->fault_gap_us)
            hw->fault_gap_us = now - ring->last_us;
        return record(target, GAP_LIMIT, old, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
                      UINT32_MAX);
    }
    ring->last_us = now;
    uint32_t pending;
    unsigned bit = DMA_CH2;
    if (!stream_read(owner, DMA_PENDING, WORD, &pending) ||
        ((pending & bit) &&
         (!wr(owner, DMA_PENDING, WORD, bit) || !owner->bus.fence(owner->bus.ctx))))
        return fail(target, AUDIO_SERIAL_DMA);
    unsigned current;
    if (!cursor(target, &current))
        return record(target, INITIAL_CURSOR, old, UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX,
                      UINT32_MAX);
    /* Count block boundaries, including a backward movement within
     * the same block as a full lap. Both positions are range checked. */
    unsigned reader = spv_whole_blocks(current >> 3);
    unsigned count = reader + (current < old ? RING_BLOCKS : 0u) - spv_whole_blocks(old >> 3);
    unsigned offset = current - reader * BLOCK_BYTES;
    /* Empty or unsafe to replenish. Distinguish a frozen reader from a
     * late USB packet. No modulo subtraction can credit a lapped producer. */
    unsigned service_gap = now - ring->advanced_us;
    if (count >= ring->ahead || now - ring->advanced_us >= turn_us)
        return record(target, count >= ring->ahead ? SHORT_LEAD : STALLED, old, current,
                      UINT32_MAX, UINT32_MAX, UINT32_MAX, UINT32_MAX);
    ring->ahead -= count;
    if (target->pair && target->pair->shutdown != SHUT_NONE) {
        unsigned n = ring->quiet_consumed + count;
        ring->quiet_consumed = n > RING_BLOCKS ? RING_BLOCKS : n;
    }
    if (count)
        ring->advanced_us = now;
    ring->position = current;
    if (target->pair && !spv_pair_service(target, live, count != 0))
        return false;
    if (ring->digital.dma != DMA_ACTIVE)
        return !live;
    /* The write frontier advances with real PCM, independently of the
     * reader. Restore silence before the safety reserve can be consumed.
     * During setup/teardown keep flushing the ring with muted blocks. */
    bool playing = live && !owner->app.pair_quiet;
    unsigned available = spv_whole_blocks(owner->app.runtime.audio.used);
    if (!owner->app.pipe.primed && owner->app.runtime.audio.used < owner->app.pipe.prefill)
        available = 0;
    if (playing) {
        if (ring->ahead < target->stream.low)
            target->stream.low = ring->ahead;
        if (ring->ahead > target->stream.high)
            target->stream.high = ring->ahead;
    }
    /* Make the DMA reader the clock for the ASRC queue. Publishing
     * queued frames ahead of demand would hide the actual fill error. */
    if (app_adaptive(&owner->app)) {
        count = ring->ahead < LEAD ? LEAD - ring->ahead : 0;
    } else {
        unsigned floor = playing ? guard : LEAD;
        if (!playing && ring->timing.rate > 192000)
            floor = FAST_LEAD;
        unsigned needed = ring->ahead < floor ? floor - ring->ahead : 0;
        count = playing && available > needed ? available : needed;
    }
    if (count > RING_CAP - ring->ahead)
        count = RING_CAP - ring->ahead;
    if (count > batch)
        count = batch;
    /* Pair two nominal microframes through 96 kHz. At 176.4/192
     * kHz only pair plain volume playback. This uses the same 48-frame
     * maximum as a single 384 kHz packet without doubling EQ work.
     * Never wait beyond two empty microframes, or delay a control
     * transition or short lead. */
    const struct timbre_audio *pcm = &owner->app.runtime.audio;
    struct timbre_editor *edit = owner->app.usb.service.editor;
    unsigned paired = ring->timing.rate <= 48000 ? 2u :
                      ring->timing.rate <= 96000 ? 4u : 8u;
    bool combine = !app_adaptive(&owner->app) && ring->timing.rate <= 192000 && playing && count &&
        (paired < 8 || (!pcm->count && pcm->preamp == 1 &&
            (!edit || (edit->balance == 12 &&
                edit->selected && edit->selected <= TIMBRE_SLOTS &&
                !edit->listen[edit->selected - 1].trim_tenths)))) &&
        elapsed_ticks < 40u * target->binding.ticks_per_us &&
        ring->ahead >= guard + batch && target->pair && target->pair->phase == PLAYING &&
        target->pair->shutdown == SHUT_NONE && !target->download &&
        owner->app.pipe.primed && !owner->control_serviced && !owner->app.usb.live.mute &&
        pcm->attenuation + owner->app.converter_loss ==
            timbre_loss(edit, owner->app.usb.live.loss) &&
        !pcm->muted && !pcm->ramp && !pcm->fade_left && !pcm->space.measured &&
        !pcm->space.remaining && !pcm->space.path[pcm->space.active].scene.enabled &&
        pcm->crossfeed == 0 && !(edit && edit->refresh);
    if (combine && now-target->stream.last_pcm < 250u) {
        /* Fractional-rate packets can leave a block beyond the pair.
         * Retain that block for the next span, but allow catch-up if
         * a previous delay accumulated two full groups. */
        if (available < paired)
            count = 0;
        else if (count > paired && count < 2u * paired)
            count = paired;
    }
    /* Yield once after control traffic or when less than about 85 us
     * remains for high-rate rendering in a 125 us slot. Keep PCM queued
     * and service feedback. A short DMA lead or high queue occupancy
     * takes priority over polling USB again. */
    bool slow = ring->timing.rate > 96000 && elapsed_ticks >= 40u * target->binding.ticks_per_us;
    bool defer = playing && count && (owner->control_serviced || slow) &&
        target->pair && target->pair->phase==PLAYING &&
        target->pair->shutdown==SHUT_NONE && !target->download &&
        owner->app.runtime.audio.used <= TIMBRE_QUEUE/2;
    bool yield = defer && !target->rx_stats.yielded && ring->ahead >= guard + batch;
    target->rx_stats.yielded = yield;
    /* Matching a Class 1 packet to the converter clock fills most of its
     * pass. Render in the next one while the committed lead is ample. */
    if (app_adaptive(&owner->app) && elapsed_ticks >= 40u * target->binding.ticks_per_us &&
        ring->ahead >= guard + batch)
        yield = true;
    /* The microphone needs a packet in every microframe. Keep its work and
     * rendering in separate passes, and never render far ahead of the host.
     * Rebuilding a profile when a stream reopens can use up the publication
     * budget before anything is rendered. The lead covers both. */
    if (ring->ahead >= guard + batch) {
        bool recording = usb_active(&owner->app.usb, MIC_IN);
        unsigned limit_us = recording && playing ? 40u : 150u;
        if (elapsed_ticks >= limit_us * target->binding.ticks_per_us &&
            owner->app.runtime.audio.used <= TIMBRE_QUEUE/2)
            yield = true;
        else if (recording && playing && count > paired)
            count = paired;
    }
    if (yield)
        count = 0;
    else if (defer && ring->timing.rate > 96000 && ring->ahead >= guard + batch/2)
        /* One short publication rather than an entire EQ pass after a
         * second costly pass, or with only two microframes beyond the
         * guard. Below this reserve, service DMA without deferral. */
        count = 1;
    unsigned group = 1;
    for (unsigned i = 1; i <= count; ++i) {
        unsigned block = reader + ring->ahead + 1;
        if (block >= RING_BLOCKS) block -= RING_BLOCKS;
        /* While the gate is closed the ring needs silence, not PCM.
         * Preserve a partial packet until enough data arrives. A fresh
         * prefill is still mandatory before unmute. */
        unsigned under = owner->app.runtime.audio.underruns;
        struct timbre_audio *a = &owner->app.runtime.audio;
        group = 1;
        unsigned max = ring->timing.batch / MAX_BATCH;
        if (combine) max = paired;
        if (max > 1) {
            /* Keep a group intact in staging across the physical ring end.
             * The producer cap bounds the entire group in reader order. */
            unsigned n = count-i+1;
            if (n > max) n = max;
            if (live) {
                /* Profile refresh preserves the raw queue and priming.
                 * Keep the normal group through its gain ramp. */
                if (!owner->app.pipe.primed) n = 1;
                unsigned queued = spv_whole_blocks(a->used);
                if (n > queued) n = queued;
            }
            if (n) group = n;
        }
        if (live && (owner->app.pair_quiet || owner->app.usb.live.mute) &&
            a->used < BLOCK_FRAMES && !owner->app.pipe.dop_ready) {
            ++target->stream.muted;
            if (owner->app.pipe.primed) {
                unsigned head = a->head, used = a->used;
                timbre_flush(a);
                a->head = head;
                a->used = used;
                owner->app.pipe.primed = false;
            }
            memset(ring->rendered, 0, BLOCK_BYTES);
        } else
        if (live) {
            /* The final ramp or crossfade step may clear all three
             * counters inside this render. It still costs transition work. */
            bool transitioning = a->ramp || a->fade_left || a->space.remaining ||
                                 (edit && edit->refresh);
            uint32_t start_render = load_stamp();
            if (!event(target, PORT_RENDER, group*BLOCK_FRAMES))
                return fail(target, AUDIO_SERIAL_DMA);
            target->load.render += load_stamp() - start_render;
            target->load.dsp += owner->app.dsp_cycles;
            /* Only credit full, settled dry or ten-band spans. A
             * transition or a shortage disqualifies the whole window. */
            /* Post-processing is inside the DSP timer. Only compare with
             * untrimmed dry and EQ baselines when that stage was neutral.
             * Use the settings actually applied to this span. */
            bool neutral = !edit || !(edit->applied_left || edit->applied_right);
            if (neutral && !transitioning && owner->app.pipe.primed && !a->ramp && a->gain>0 && !a->fade_left &&
                a->crossfeed==0 && !a->space.measured && !a->space.remaining &&
                !a->space.path[a->space.active].scene.enabled) {
                if (a->count==10) target->load.ten += group*BLOCK_FRAMES;
                if (!a->count && !a->eq_bypassed && a->preamp==1)
                    target->load.plain += group*BLOCK_FRAMES;
            }
        } else {
            memset(ring->rendered, 0, group*BLOCK_BYTES);
        }
        if (owner->app.runtime.audio.underruns != under) {
            /* Freeze the first queue exhaustion. The flush preserved head
             * and used. Reuse the current pass clock and accepted PCM time. */
            if (!target->rx_stats.shortage_seen) {
                target->rx_stats.shortage_seen=true;
                target->rx_stats.shortage_packet=target->rx_stats.packets;
                target->rx_stats.shortage_pcm=target->stream.last_pcm;
                target->rx_stats.shortage_age=now-target->stream.last_pcm;
                target->rx_stats.shortage_service=service_gap;
                target->rx_stats.shortage_lead=(uint16_t)ring->ahead;
                target->rx_stats.shortage_queued=(uint16_t)a->used;
                target->rx_stats.shortage_phase=target->pair ? (uint8_t)target->pair->phase : 255;
            }
            if (service_gap > 250)
                ++target->stream.delayed;
            else
                ++target->stream.starvation;
        }
        /* Recheck distance after rendering and before publishing. */
        unsigned check = UINT32_MAX, destination = block * BLOCK_BYTES;
        uint64_t ticks;
        bool valid = cursor(target, &check);
        bool timed = spv_time(&owner->bus, &ticks);
        uint32_t before = timed ? age(ticks, target->previous) : UINT32_MAX;
        if (timed && before > target->stream.max_render)
            target->stream.max_render = before;
        enum publication_result reason = COMMITTED;
        /* A burst may cross more than one block. Require the same minimum
         * separation as the original four-block batch plus one block drift.
         * Each successive destination is one block farther away. Check
         * unwrapped progress too, so passing a destination cannot turn
         * into a large positive distance via modulo arithmetic. */
        unsigned limit = target->pair && target->pair->bench_audio ? batch : 1;
        unsigned drift = valid ? distance(current, check) : 0;
        uint32_t scale = target->binding.ticks_per_us;
        uint64_t anchor = target->previous;
        /* A delayed render has not touched the DMA array yet. Allow
         * one fresh observation only while the ORIGINAL committed lead
         * can still cover elapsed time and the entire safety reserve.
         * This also holds for silence behind a closed gate, parked or
         * restarting. No extension during unmute, an active shutdown
         * or a fault. */
        const struct spv_pair *pair = target->pair;
        bool settled = pair && !pair->fault &&
            (pair->released ? playing && pair->phase == PLAYING && pair->shutdown == SHUT_NONE
                            : pair->shutdown != SHUT_RUNNING &&
                              (pair->phase < UNMUTE || pair->phase == STOPPED));
        if (valid && timed && settled && before > MAX_GAP_US * scale &&
            ring->ahead * BLOCK_BYTES > minimum) {
            unsigned words = (ring->ahead * BLOCK_BYTES - minimum) / 4;
            /* 320 blocks of 12 words times 10^6 fits uint32_t. */
            unsigned budget = words * 1000000u / (2u * ring->timing.rate);
            if (before / scale < budget) {
                unsigned first = drift;
                anchor = ticks; /* include the new cursor read in fence time */
                valid = cursor(target, &check);
                timed = spv_time(&owner->bus, &ticks);
                before = timed ? age(ticks, target->previous) : UINT32_MAX;
                unsigned us = before / scale;
                if (!timed || us >= budget || age(ticks, anchor) > MAX_GAP_US * scale)
                    return record(target, timed ? PRE_LIMIT : BAD_CLOCK, old, current,
                                  check, destination, before, UINT32_MAX);
                drift = valid ? distance(current, check) : 0;
                /* Reject backwards samples and implausibly fast jumps.
                 * Round up to a stereo frame, allowing one block of skew. */
                unsigned max_bytes = (us * ring->timing.rate / 1000000u + 1u) * 8u;
                if (valid && (drift < first || drift > max_bytes + BLOCK_BYTES))
                    return record(target, CURSOR_JUMP, old, current, check, destination,
                                  before, UINT32_MAX);
                limit = (max_bytes + BLOCK_BYTES) / BLOCK_BYTES + 1;
            }
        }
        if (!valid)
            reason = BAD_CURSOR;
        else if (drift > limit * BLOCK_BYTES)
            reason = CURSOR_JUMP;
        else if (offset + drift + minimum > (ring->ahead + 1) * BLOCK_BYTES ||
                 distance(check, destination) < minimum ||
                 distance(check, destination) <= exposed)
            reason = SHORT_LEAD;
        else if (!timed)
            reason = BAD_CLOCK;
        else if (age(ticks, anchor) > MAX_GAP_US * scale)
            reason = PRE_LIMIT;
        if (reason != COMMITTED)
            return record(target, reason, old, current, check, destination, before, UINT32_MAX);
        /* The checked destination is the closest word. The last block
         * is at most RING_CAP ahead, even if its array index is smaller.
         * Keep both spans inside the same publication time and fence.
         * Each fixed-size copy stays within one six-frame subarray. */
        unsigned left = group;
        const struct timbre_frame *src = ring->rendered;
        do {
            unsigned span = RING_BLOCKS - block;
            if (span > left) span = left;
            left -= span;
            do {
                struct timbre_frame *dst = ring->memory[block++];
#if defined(__riscv) && defined(__GNUC__)
#pragma GCC unroll 6
#endif
                for (unsigned k = 0; k < BLOCK_FRAMES; ++k)
                    dst[k] = src[k];
                src += BLOCK_FRAMES;
            } while (--span);
            block = 0;
        } while (left);
        if (!owner->bus.fence(owner->bus.ctx))
            return record(target, FENCE_FAILED, old, current, check, destination, before,
                          UINT32_MAX);
        /* A late fence can be detected but cannot undo a torn fetch. */
        if (!spv_time(&owner->bus, &ticks))
            return record(target, POST_CLOCK, old, current, check, destination, before, UINT32_MAX);
        uint32_t after = age(ticks, target->previous);
        if (age(ticks, anchor) > target->plan->publication_us * scale)
            reason = POST_LIMIT;
        if (!ring->blocks || reason != COMMITTED)
            if (!record(target, reason, old, current, check, destination, before, after))
                return false;
        ring->ahead += group;
        if (target->pair && target->pair->shutdown != SHUT_NONE) {
            unsigned nonzero = 0;
            for (unsigned k = 0; k < group*BLOCK_FRAMES; ++k)
                nonzero |= (unsigned)ring->rendered[k].left | (unsigned)ring->rendered[k].right;
            if (nonzero)
                ring->quiet_consumed = ring->quiet_published = 0;
            else {
                unsigned quiet = ring->quiet_published + group;
                ring->quiet_published = quiet < RING_BLOCKS ? quiet : RING_BLOCKS;
            }
        }
        ring->blocks += group;
        i += group-1;
        /* Return to USB between groups rather than spending an entire
         * publication deadline catching up. Unrendered input stays queued.
         * Never discard a rendered block or defer an unsafe short lead. */
        if (i < count && ring->timing.rate > 48000 && ring->ahead >= guard) {
            /* At high rates two 60 us groups leave just 5 us for
             * feedback and returning to EP7. Count the entire pass
             * through the publication fence, including earlier groups. */
            unsigned limit_us = ring->timing.rate > 96000 ? 60u : 75u;
            if (after >= limit_us * scale) break;
        }
    }
    if (!app_adaptive(&owner->app) && live && target->elapsed_ms != ring->last_feedback_ms) {
        ring->last_feedback_ms = target->elapsed_ms;
        if (!event(target, PORT_FEEDBACK, 0))
            return fail(target, AUDIO_SERIAL_DMA);
    }
    return true;
}
