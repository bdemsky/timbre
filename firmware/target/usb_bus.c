// SPDX-License-Identifier: GPL-3.0-only
#include "usb_bus.h"
#include "trace.h"
#include "digital.h"
#include "timbre/settings.h"
#include <string.h>

/* Grouped reads can consume events even outside the IRQ snapshot.
 * Retain those bits for serialized dispatch. Never invent a W1C. */
bool spv_update(struct spv_usb *d, uint32_t addr, uint32_t mask, uint32_t bits)
{
    uint32_t old;
    if (!rd(d, addr, WORD, &old))
        return false;
    if (addr == CORE)
        d->deferred_tx |= old >> 16;
    if (addr == USB_ENABLE)
        d->deferred_bus |= (old >> 16) & 255;
    return wr(d, addr, WORD, (old & ~mask) | (bits & mask));
}

bool spv_command(struct spv_usb *d, unsigned base, unsigned command)
{
    uint32_t limit;
    return rd(d, CORE + base, HALF, &limit) && wr(d, CORE + base, WORD, limit | (command << 16));
}

bool spv_select(struct spv_usb *d, unsigned ep)
{
    uint32_t group;
    return stream_read(d, USB_INDEX_GROUP, WORD, &group) &&
           stream_store(d, USB_INDEX_GROUP, (group & ~0xff0000u) | ((ep & 255u) << 16));
}

#ifdef __riscv
/* The polling owner selected the endpoint and validated the report
 * length. Transfer exactly 16 aligned words at a fixed FIFO address.
 * Keep the native backend's two barriers per access. Endpoint status,
 * commands and ownership remain the responsibility of the caller. */
static __attribute__((noinline)) void receive_report(uint8_t *bytes)
{
    const volatile uint32_t *fifo=(const volatile uint32_t *)(uintptr_t)(USB_FIFO+5*4);
    for (unsigned i=0;i<64;i+=4) {
        stream_fence();
        uint32_t word=*fifo;
        stream_fence();
        __builtin_memcpy(__builtin_assume_aligned(bytes+i,4),&word,4);
    }
}

static __attribute__((noinline)) void send_report(const uint8_t *bytes)
{
    volatile uint32_t *fifo=(volatile uint32_t *)(uintptr_t)(USB_FIFO+6*4);
    for (unsigned i=0;i<64;i+=4) {
        uint32_t word;
        __builtin_memcpy(&word,__builtin_assume_aligned(bytes+i,4),4);
        stream_fence();
        *fifo=word;
        stream_fence();
    }
}
#endif

/* input means device-to-host. Always address the same FIFO port. */
bool spv_fifo(const struct spv_bus *b, unsigned ep, bool input, uint8_t *bytes, unsigned n)
{
    if (ep > 15 || n > (ep == PLAY_OUT && !input ? APP_PACKET_MAX : 64) || (!bytes && n))
        return false;
    uint32_t addr = USB_FIFO + 4 * ep;
    bool aligned = ((uintptr_t)bytes & 3u) == 0;
    if (ep == PLAY_OUT && !input && aligned && n && b->pcm_packet)
        return b->pcm_packet(bytes, n);
#ifdef __riscv
    if (aligned && n==64 && b->native_index && *b->native_index==ep) {
        if (ep==5 && !input) {
            receive_report(bytes);
            return true;
        }
        if (ep==6 && input) {
            send_report(bytes);
            return true;
        }
    }
#endif
    while (n) {
        enum spv_width w = !aligned ? BYTE : n >= 4 ? WORD : n >= 2 ? HALF : BYTE;
        uint32_t v = 0;
        if (input) {
            for (unsigned j = 0; j < (unsigned)w; ++j)
                v |= (uint32_t)bytes[j] << (8 * j);
            if (!b->write(b->ctx, addr, w, v))
                return false;
        } else {
            if (!b->read(b->ctx, addr, w, &v))
                return false;
            for (unsigned j = 0; j < (unsigned)w; ++j)
                bytes[j] = (uint8_t)(v >> (8 * j));
        }
        bytes += w;
        n -= w;
    }
    return true;
}

/* Write static fields explicitly. Never
 * copy TX status into RX or echo a ready bit when installing a mode. */
SPV_SETUP
static bool layout_tx(struct spv_usb *d, unsigned ep, unsigned code, unsigned start, unsigned limit)
{
    unsigned mode = TX_MODE | (ep == 3 ? ISO_MODE : 0u);
    if (ep == 1) mode |= ISO_MODE;
    uint32_t csr;
    return spv_select(d, ep) && spv_command(d, TX_GROUP, TX_FLUSH_CLEAR | mode) &&
           spv_update(d, USB_FIFO_SIZE, 0xff0000, code << 16) &&
           spv_update(d, USB_FIFO_ADDR, 0xffff, start) &&
           wr(d, USB_TX_LIMIT, WORD, limit | (mode << 16)) && rd(d, USB_TX_CSR, HALF, &csr) &&
           (csr & (TX_MODE | ISO_MODE)) == mode;
}

/* The controller transaction encoding is independent of descriptor and
 * SRAM bounds. Only the enumeration experiment uses the observed split
 * writes. Keep the ordinary Session and HID bindings unchanged. */
static bool rx_setup(struct spv_usb *d, unsigned ep, unsigned limit, unsigned mode)
{
    if (ep == PLAY_OUT && d->audio.serial_block)
        return wr(d, USB_RX_LIMIT, HALF, limit) &&
               wr(d, USB_RX_CSR, HALF, mode) &&
               wr(d, USB_RX_CSR, HALF, mode | RX_FLUSH_CLEAR);
    return wr(d, USB_RX_LIMIT, WORD, limit | (mode << 16)) &&
           spv_command(d, RX_GROUP, mode | RX_FLUSH_CLEAR);
}

SPV_SETUP
static bool layout_rx(struct spv_usb *d, unsigned ep, unsigned code, unsigned start, unsigned limit)
{
    unsigned mode = ep == 7 ? ISO_MODE : HID_RX_MODE;
    uint32_t csr;
    return spv_select(d, ep) && spv_update(d, USB_FIFO_SIZE, 0xff000000, code << 24) &&
           spv_update(d, USB_FIFO_ADDR, 0xffff0000, start << 16) &&
           rx_setup(d, ep, limit, mode) && rd(d, USB_RX_CSR, HALF, &csr) &&
           (csr & mode) == mode;
}

enum { EP7_RXMAXP = 0x13c0 };

static bool setup_ep7(const struct spv_usb *d)
{
    if (d->audio.serial_block && d->state != USB_WAIT_SPEED)
        return false;
    return d->playback;
}

SPV_SETUP
static bool layout(struct spv_usb *d)
{
    if (d->bus.fifo_bytes < FIFO_RESERVATION || !known(d, FIFO_LAYOUT))
        return false;
    uint32_t saved;
    if (!rd(d, USB_INDEX, BYTE, &saved))
        return false;
    unsigned hid = d->bus.reservation_limits ? 128u : 64u;
    unsigned feedback = d->bus.reservation_limits ? 8u : 4u;
    unsigned ep7_limit = d->audio.serial_block ? EP7_RXMAXP : 28u;
    if (app_adaptive(&d->app)) ep7_limit = APP_PACKET_MAX;
    bool ok = spv_select(d, 0) &&
              (!d->playback || app_adaptive(&d->app) || layout_tx(d, 3, 0, 0x28, feedback)) &&
              /* 0x040..0x13f. Two packets of up to
               * 128 bytes, so that a long pass leaves no read of the
               * host empty. Preserve the EP3 boundary. */
              (!(spv_tx_events(d) & 2) ||
               layout_tx(d, 1, 0x14, 0x08, d->bus.reservation_limits ? 128u : 3u*MIC_FRAMES)) &&
              layout_tx(d, 6, 4, 0x68, hid) &&
              (!setup_ep7(d) || layout_rx(d, 7, 9, 0x88, ep7_limit)) &&
              layout_rx(d, 5, 4, 0x48, hid) && known(d, FLUSH_COMPLETE);
    return spv_select(d, d->bus.polling ? 0 : saved) && ok;
}

SPV_SETUP
static bool enable_events(struct spv_usb *d)
{
    uint32_t rx;
    if (!rd(d, USB_RX_EVENT, HALF, &rx))
        return false;
    d->deferred_rx |= rx;
    return wr(d, USB_RX_EVENT, WORD, rx | (spv_tx_events(d) << 16)) &&
           spv_update(d, USB_ENABLE, 0xff00ffff, setup_ep7(d) ? 0x070000a0 : 0x07000020);
}

bool spv_reset(struct spv_usb *d)
{
    (void)usb_mark(d, RESET_SEEN);
    usb_reset(&d->app.usb, false);
    d->capture.consumed = d->capture.produced;
    d->queued = false;
    d->tx_owned = false;
    d->change.reply_owned = false;
    d->rx_wait = false;
    d->offset = 0;
    d->requested = 0;
    d->reset_ms = d->ms;
    d->pending_setup = false;
    d->saw_setup = false;
    d->state = USB_WAIT_SPEED;
    return spv_negotiate(d);
}
/* During first enumeration only. A waiting control transfer provides
 * evidence of host traffic. A clear HSMODE bit alone is inconclusive.
 * Keep the FIFO and its pending SETUP while replacing the software view. */
SPV_SETUP
static bool full_speed_attach(struct spv_usb *d)
{
    struct usb_device *u=&d->app.usb;
    const struct timbre_board *b=&d->app.runtime.board;
    bool hid=u->hid_only;
    if (d->speed_committed || !u->connected || u->live.address || u->live.configuration ||
        d->app.epoch || d->app.owned || d->app.draining || d->change.phase!=CLASS_IDLE ||
        u->generation>=UINT32_MAX-1 || u->stage!=IDLE_EP)
        return false;
    struct usb_caps caps=usb_playback_caps(false);
    u->connected=false;
    u->hid_only=false;
    if (!timbre_identity(&d->app.runtime.identity,UAC1,b->manufacturer,b->product,b->serial) ||
        !usb_attach(u,&caps) || (hid && !usb_hid_only(u)) ||
        !usb_strings(u,b->manufacturer,b->product,b->serial))
        return false;
    d->full_speed_only=true;
    d->audio.class_two=d->bus.class_two=false;
    return true;
}

SPV_SETUP
bool spv_negotiate(struct spv_usb *d)
{
    unsigned reset_power = 0x7100;
    if (app_adaptive(&d->app)) {
        if (!spv_full_speed(d)) return false;
        reset_power = 0x4100;
    } else
    /* A polling owner can defer without blocking USB service. Vector
     * callers have no guaranteed second edge, so remain fail-closed. */
    if (d->bus.polling) {
        uint32_t power;
        if (d->ms - d->reset_ms >= 100 || !rd(d, CORE + 1, BYTE, &power))
            return false;
        if (!d->sampled_power) {
            d->reset_power = (uint8_t)power;
            d->sampled_power = true;
        }
        if (!(power & 16)) {
            if (d->speed_committed || !d->pending_setup || d->ms-d->reset_ms<20 ||
                (power&0x70)!=0x60 || (d->reset_power&0x70)!=0x60)
                return true;
            /* A TX interrupt alone need not be a SETUP. Inspect the
             * unconsumed packet before committing to the other speed. */
            uint32_t csr, count;
            if (!spv_select(d,0) || !rd(d,USB_TX_CSR,BYTE,&csr)) return false;
            if (csr!=EP_READY) return true;
            if (!rd(d,USB_RX_COUNT,BYTE,&count)) return false;
            if (count!=8) return true;
            if (!full_speed_attach(d)) return false;
            reset_power=0x4100;
        }
    } else if (!known(d, HIGH_SPEED))
        return false;
    (void)usb_mark(d, SPEED_READY);
    if (!layout(d) || !usb_mark(d, RESET_LAYOUT) || !spv_update(d, PHY, 128, 0) || !enable_events(d) ||
        !spv_update(d, CORE, 0xffff, reset_power) || !usb_resume(&d->app.usb, true, true))
        return false;
    if (!spv_sync(d, true))
        return false;
    d->speed_committed=true;
    d->state = USB_ONLINE;
    return true;
}

bool spv_fail(struct spv_usb *d)
{
    if (d->app.usb.live.configuration)
        (void)usb_mark(d, LOST_CONNECTION);
    d->state = USB_FAILED;
    d->app.stopped = true;
    d->app.staged = false;
    if (!d->app.owned)
        timbre_pipe_close(&d->app.pipe);
    usb_reset(&d->app.usb, true);
    if (d->irq_live) {
        d->mask_requested = spv_configure(d, IRQ_ENABLE, (struct spv_field){USB_IRQ_BIT, 0});
        d->irq_live = false;
    }
    if (d->exposed && known(d, CORE_ACCESS) && known(d, DETACH_SAFE))
        d->detach_requested = spv_update(d, CORE, USB_POWER_CONNECT, 0);
    return false;
}

#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
static bool attach(struct spv_usb *d, const struct spv_bus *b, const struct timbre_board *board,
                   const struct port *audio)
{
    if (!d || d->state != USB_COLD || !b || !b->read || !b->write || !b->known || !b->fence ||
        !b->status || !b->pending || !b->ticks_per_us || b->fifo_bytes < FIFO_RESERVATION)
        return false;
    if (audio && !audio->serial_block) return false;
    const unsigned connect_power=b->class_two ? 0x6000 : 0x4000;
    d->bus = *b;
    for (unsigned i = 0; i <= GROUPED_WRITES; ++i)
        if (!known(d, (enum spv_fact)i))
            return false;
    if (audio) {
        d->playback = true;
        d->audio = *audio;
        d->audio.class_two = b->class_two;
        d->audio.respond = spv_response;
        d->audio.output = d;
        if (!app_direct_prepare(&d->app, &d->audio))
            return spv_fail(d);
    } else {
        struct usb_caps caps = {UAC2, true, 1, 4, 500, 28, 32, 48000, true};
        if (!b->class_two)
            caps = usb_playback_caps(false);
        if (!timbre_connect(&d->app.runtime, TIMBRE_NORMAL, board, caps.mode))
            return false;
        d->app.runtime.audio.attenuation = TIMBRE_START_LOSS;
        d->app.runtime.audio.muted = true;
        d->app.usb.runtime = &d->app.runtime;
        if (!usb_attach(&d->app.usb, &caps) || !usb_hid_only(&d->app.usb) ||
            !usb_strings(&d->app.usb, board->manufacturer, board->product, board->serial))
            return spv_fail(d);
    }
    (void)usb_mark(d, DESCRIPTORS_READY);
    /* No system PLL, flash, CPU divider, vector CSR or analog programming. */
    if (!spv_configure(d, IRQ_ENABLE, (struct spv_field){USB_IRQ_BIT, 0}) ||
        !wr(d, IRQ_PRIORITY, WORD, 2) || !spv_update(d, CORE, USB_POWER_CONNECT, 0) ||
        !usb_mark(d, CORE_SEEN) || !spv_disconnected(b) || !usb_mark(d, DISCONNECTED) ||
        !spv_clock_start(d) || !usb_mark(d, PHY_READY) || !layout(d) || !usb_mark(d, FIFO_READY) ||
        !known(d, PHY_STABLE) || !known(d, OUTPUT_POLICY_OK) || !enable_events(d) ||
        !known(d, RESET_DELIVERY) || !known(d, WATCHDOG_MARGIN))
        return spv_fail(d);
    d->state = USB_WAIT_RESET;
    d->exposed = true;
    if (!spv_update(d, CORE, 0xff00, connect_power) ||
        !spv_update(d, PHY_AUX, PHY_AUX_ENABLE, PHY_AUX_ENABLE))
        return spv_fail(d);
    (void)usb_mark(d, SOFT_CONNECTED);
    d->irq_live = true;
    if (!b->polling && !spv_configure(d, IRQ_ENABLE, (struct spv_field){USB_IRQ_BIT, USB_IRQ_BIT}))
        return spv_fail(d);
    return true;
}

SPV_SETUP
bool spv_attach(struct spv_usb *d, const struct spv_bus *b, const struct timbre_board *board)
{
    return attach(d, b, board, NULL);
}

SPV_SETUP
bool spv_attach_player(struct spv_usb *d, const struct spv_bus *b, const struct port *audio)
{
    return audio && attach(d, b, &audio->board, audio);
}

#define SAVED_RECORD 1
/* Feed the ordinary decoder one immutable record. These callbacks exist
 * only for the boot read and never become the live editor's SAVE backend. */
static const uint8_t factory_record[] = {
#include <factory.inc>
};
_Static_assert(sizeof factory_record == 16 + 2 * SETTINGS_BYTES, "startup record size");

SPV_SETUP
static bool factory_read(void *context, unsigned bank, uint8_t *out)
{
    if (context) {
        memcpy(out, context, SETTINGS_BYTES);
        if (bank) memset(out, 255, SETTINGS_BYTES);
        return true;
    }
    if (bank == 0) {
        /* The linked payload can change after compilation. Keep these
         * accesses observable even when building with whole-program LTO. */
        const volatile uint8_t *record = factory_record + 16;
        for (unsigned i = 0; i < SETTINGS_BYTES; ++i) {
            out[i] = record[i];
            if ((out[i] ^ record[i + SETTINGS_BYTES]) != 255)
                return false;
        }
    } else
        memset(out, 255, SETTINGS_BYTES);
    return bank < 2;
}

SPV_SETUP
static bool factory_owned(void *context, unsigned bank)
{
    (void)context;
    return bank == 0;
}

SPV_SETUP
bool spv_saved_class_one(const uint8_t *saved)
{
    uint8_t p[SETTINGS_BYTES];
    return factory_read((void *)(uintptr_t)saved, 0, p) && settings_record_valid(p) && (p[10] & 8);
}

/* Explicit opt-in before enumeration. No physical storage is supplied. */
#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
bool spv_editor(struct spv_usb *d, const struct timbre_storage *storage,
                struct timbre_settings *settings)
{
    if (!d || d->state != USB_WAIT_RESET || d->app.usb.service.editor || (!!storage != !!settings))
        return false;
    struct usb_device *u = &d->app.usb;
    d->editor = (struct timbre_editor){.health = &d->app.health,
                                       .serial_descriptor = u->descriptors.strings[2],
                                       .storage = storage,
                                       .settings = settings,
                                       .loss = &u->live.loss,
                                       .mute = &u->live.mute,
                                       .selected = 1,
                                       .brightness = 25,
                                       .dre = true};
    timbre_editor_defaults(&d->editor);
    enum settings_result loaded = SETTINGS_EMPTY;
#ifdef SAVED_RECORD
    const struct timbre_storage defaults = {.context = (void *)(uintptr_t)d->bus.saved,
                                            .read = factory_read, .owned = factory_owned};
    struct timbre_settings initial;
    if (!storage) {
        storage = &defaults;
        settings = &initial;
    }
#endif
    if (storage) {
        u->service.session.editor = &d->editor;
        enum settings_result result =
            settings_load(storage, settings, &u->service.session, &d->app.runtime);
        loaded = result;
        u->service.session.editor = NULL;
        if (result == SETTINGS_OK) {
            d->editor.selected = settings->slot;
            d->editor.brightness = settings->brightness;
        } else if (result == SETTINGS_EMPTY) {
            *settings = (struct timbre_settings){0, 1, 25,false};
        }
#ifdef SAVED_RECORD
        else if (storage == &defaults) {
            /* Decoder validates the full record before applying any entry.
             * Bad startup data must leave USB and neutral profiles usable. */
            d->editor.selected = 1;
        }
#endif
        else
            return false;
    }
    if (loaded != SETTINGS_OK)
        timbre_keep(&d->editor, &d->app.runtime);
    u->service.editor = &d->editor;
    return true;
}

/* Polling owner only, after a measured soft disconnect. The USB block
 * is reset in isolation. Keep the editor, runtime bank, monotonic tickets
 * and retired OMEL tokens in place. Never reset a DMA or converter owner. */
SPV_SETUP
bool spv_reconnect_class(struct spv_usb *d)
{
    struct usb_device *u = &d->app.usb;
    const struct timbre_board *board = &d->audio.board;
    bool high = d->change.wanted == UAC2;
    struct usb_caps caps=usb_playback_caps(high);
    if (d->change.phase != CLASS_DETACHED || u->connected || !d->bus.polling ||
        !timbre_identity(&d->app.runtime.identity, caps.mode,
                         board->manufacturer, board->product, board->serial) ||
        !(high && d->audio.mic_automatic && (d->headset_raw || u->mic.offer==MIC_OFFERED) ?
          usb_headset_attach(u, &caps, true, d->headset_raw != 0, d->headset_raw) :
          usb_attach(u, &caps)) ||
        !usb_strings(u, board->manufacturer, board->product, board->serial))
        return false;
    d->audio.class_two = d->bus.class_two = high;
    d->editor.class_one = !high;
    d->sampled_power = d->pending_setup = false;
    d->offset = d->requested = 0;
    d->deferred_bus = d->deferred_rx = d->deferred_tx = 0;
    u->control_reply = u->reconfigure = false;
    if (!spv_clock_start(d) || !spv_select(d, 0) || !layout(d) ||
        !known(d, PHY_STABLE) || !known(d, OUTPUT_POLICY_OK) ||
        !enable_events(d) || !known(d, RESET_DELIVERY) || !known(d, WATCHDOG_MARGIN))
        return false;
    d->state = USB_WAIT_RESET;
    d->exposed = true;
    if (!spv_update(d, CORE, 0xffff, high ? 0x6000 : 0x4000) ||
        !spv_update(d, PHY_AUX, PHY_AUX_ENABLE, PHY_AUX_ENABLE))
        return false;
    memcpy(d->change.binding.previous, d->change.token, 8);
    d->change.phase = CLASS_IDLE;
    return true;
}
