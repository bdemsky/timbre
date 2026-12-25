// SPDX-License-Identifier: GPL-3.0-only
#ifndef SPV5048_APPLICATION_H
#define SPV5048_APPLICATION_H
#include "timbre/usb.h"
#include "timbre/stream.h"
#include "adaptive.h"
enum { APP_PACKET_MAX=600 };
#include "timbre/phone.h"

/* Serialized event port. STOP is a fatal port shutdown. Stream stop uses
 * SET_INTERFACE alt 0. TIMER is local and generation independent. DONE
 * and KEY_DONE echo the generation and ticket captured on submission.
 * Supply monotonic wrapping milliseconds even during suspend. */
enum port_event {
    PORT_STOP,
    PORT_SETUP,
    PORT_DATA_IN,
    PORT_DATA_OUT,
    PORT_STATUS,
    PORT_RESET,
    PORT_SUSPEND,
    PORT_RESUME,
    PORT_KEYS,
    PORT_HID,
    PORT_PCM,
    PORT_RENDER,
    PORT_DONE,
    PORT_TIMER,
    PORT_KEY_DONE,
    PORT_DAC_DONE,
    PORT_FEEDBACK
};
struct input_event {
    enum port_event event;
    uint64_t ticket;
    uint32_t generation, ms;
    unsigned length, observed_frames;
    unsigned queued_frames; /* DMA occupancy, separate from clock measurements */
    /* PCM events represent a received packet, including an actual ZLP.
     * Set truncated on incomplete reception even if length is zero. */
    bool success, idle, truncated;
    /* EP7 uses a fixed FIFO address. A misaligned destination forces
     * every FIFO access down the byte path, including 384-byte packets. */
    _Alignas(4) uint8_t bytes[APP_PACKET_MAX];
    struct timbre_ready ready;
};
enum requirement {
    ISOLATION,
    WATCHDOG,
    CLOCK_48,
    USB_PHY,
    I2C_ACK,
    RAILS,
    I2S_FRAME,
    DMA_IDLE,
    TIMEBASE,
    REQUIREMENTS
};
struct port {
    bool (*verified)(enum requirement);
    bool (*receive)(struct input_event *);
    bool (*stall_ep0)(void);
    /* Single nonblocking attempt. Copy before return. A nonzero key
     * ticket requires a separate PORT_KEY_DONE with original generation. */
    bool (*respond)(void *context, uint32_t generation, uint8_t endpoint, const uint8_t *,
                    unsigned length, uint32_t key_ticket);
    bool (*submit)(uint32_t generation, uint64_t ticket, const struct timbre_frame *,
                   unsigned frames);
    /* One nonblocking attempt. True certifies retirement of this exact
     * submission. DMA_IDLE must independently confirm quiescence. */
    bool (*cancel)(uint32_t generation, uint64_t ticket);
    /* Enqueue only. Run app_converter_work on a separate serialized
     * worker and deliver its complete event by value. */
    bool (*prepare)(uint32_t generation, uint32_t job);
    struct timbre_board board;
    bool mic_requested, mic_require_grant, mic_automatic, accessory_valid;
    uint32_t accessory_raw;
    struct timbre_dac_bus bus;
    struct timbre_dac_revision approved[2];
    void *output;
    /* Optional isolated renderer. Owner checks USB and isolation at the
     * register boundary, copies this block synchronously and never gives
     * its address to DMA. Mutually exclusive with converter preparation. */
    struct timbre_frame *serial_block;
    unsigned serial_capacity;
    bool class_two; /* Cold attachment only. Zero retains adaptive mode. */
};
enum audio_fault {
    AUDIO_OK,
    AUDIO_GATE,
    AUDIO_QUEUE,
    AUDIO_CONVERTER,
    AUDIO_TIMEOUT,
    AUDIO_SUBMISSION,
    AUDIO_ENGINE,
    AUDIO_RETIREMENT,
    AUDIO_SERIAL_CLOCK,
    AUDIO_SERIAL_DMA,
    AUDIO_SERIAL_PROGRESS,
    AUDIO_SERIAL_DEADLINE,
    AUDIO_PAIR
};
enum audio_phase {
    AUDIO_COLD,
    AUDIO_CONTROL,
    AUDIO_WAIT,
    AUDIO_DIGITAL,
    AUDIO_DRAIN,
    AUDIO_INHIBITED
};
struct application {
    struct phone phone;
    struct timbre_health health;
    struct timbre_runtime runtime;
    struct usb_device usb;
    struct timbre_pipe pipe;
    struct adaptive_pcm adaptive;
    struct timbre_frame block[6], alternate[6];
    struct input_event input;
    uint64_t ticket;
    uint32_t epoch, generation, drain_ms;
    uint32_t key_ms, preparing, prepare_ms, submit_ms, job;
    uint32_t missed, lost_keys, feedback_busy, feedback_invalid;
    unsigned ticks, frame_sum, cursor;
    unsigned nominal_feedback;
    uint32_t dsp_cycles;
    uint8_t history[32];
    bool independent_usb, pair_quiet, key_late;
    unsigned converter_loss;
    bool retired, staged, second, timed_out;
    bool owned, stopped, draining, cancel_attempted;
};
static inline bool app_adaptive(const struct application *a)
{
    return a->usb.caps.mode == UAC1;
}

static inline unsigned app_interval_us(const struct application *a)
{
    return app_adaptive(a) ? 1000u : 125u;
}

/* Worker only. Return the exact job and generation even on converter failure.
 * The immutable port and output event must remain valid through the call. */
void app_converter_work(const struct port *port, uint32_t generation, uint32_t job,
                        struct input_event *result);
/* Start the all-qualified event fixture from cold storage. Failure stops it. */
bool app_prepare(struct application *app, const struct port *port);
/* Update the read-only OMEL snapshot under the transport lock. */
/* A serial sink fault latches audio inhibition without resetting USB. */
void app_serial_fault(struct application *, enum audio_fault);
void app_snapshot(struct application *);
/* Cold start for an independently isolated USB owner. Requires USB safety
 * facts only. Audio qualification is deferred to stream activation. */
bool app_direct_prepare(struct application *, const struct port *);
/* Consume app.input under exclusive ownership. False stops the session. */
bool app_dispatch(struct application *, const struct port *);
/* The caller owns PCM bytes until return. All metadata and other event
 * payloads still come from app.input. No borrowed pointer survives. */
bool app_dispatch_from(struct application *, const struct port *,
                       const uint8_t pcm[static APP_PACKET_MAX]);
/* Synchronize gain and generation after successful USB status or reset.
 * False prohibits further transfers. No in-flight DMA block is modified. */
bool app_usb_commit(struct application *, const struct port *, bool reconfigure);
/* Fetch and dispatch one serialized fixture event. False stops the port. */
void spv5048_application(void);
#endif
