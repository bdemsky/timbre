// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_USB_H
#define TIMBRE_USB_H
#include "timbre/audio.h"
#include "timbre/service.h"
#include "timbre/controls.h"

#include "headset.h"
enum { MIC_IN = 0x81, MIC_INTERFACE = 3, MIC_CLOCK = 27, MIC_FEATURE = 14,
       USB_CONFIG_BYTES = 512 };
struct mic_format {
    uint32_t rate;
    uint8_t alt, attenuation; /* steps of 1.5 dB */
};
/* Start at the top of the analog range. Headset speech peaks well below
 * full scale there, and a phone may offer no input level control. */
enum { MIC_START_LOSS=0 };
struct mic_source {
    struct headset sense;
    uint32_t epoch, ticket, overruns;
    unsigned fraction;
    int32_t skew; /* sample count error scaled by intervals per second */
    uint8_t owed; /* samples from missed intervals, repaid by larger packets */
    bool requested, available, armed, busy, exhausted;
    /* Optional policy: record whenever a headset is present and leave
     * application access to the host. An explicit off stays off. */
    bool automatic, blip;
    uint8_t declined; /* 0 or who refused */
    uint8_t offer; /* a page wants the microphone, headset or not */
};
/* MIC_OFFERED stays until power off, so there is only one reconnect. */
enum mic_offer { MIC_NOT_ASKED, MIC_ASKED, MIC_STOPPING, MIC_OFFERED };
enum mic_refusal { MIC_OFF_USB=1, MIC_OFF_SOUND };
enum { PLAY_OUT = 7, FEEDBACK_IN = 0x83, HID_OUT = 5, HID_IN = 0x86 };
enum { USB_COMPACT_DUAL = 2, USB_PCM_MAX = 392 };
struct usb_caps {
    enum timbre_mode mode;
    bool high_speed;
    uint8_t interval, feedback_interval;
    unsigned ppm, budget, slot_bits, max_rate;
    /* 0 full, 1 compact 48 kHz, 2 compact dual-family PCM. */
    uint8_t minimum;
};
struct usb_format {
    unsigned precision, container, packet, ticks, frames, bit_clock;
};
struct usb_descriptors {
    uint8_t device[18], config[USB_CONFIG_BYTES], report[72];
    /* One byte of character count, followed by printable ASCII.
     * The longest USB UTF-16LE string descriptor is 254 bytes. */
    uint8_t strings[3][127];
    size_t length, report_length;
};
bool usb_format(const struct usb_caps *caps, unsigned alt, uint32_t rate, struct usb_format *out);
bool usb_describe(const struct usb_caps *caps, struct usb_descriptors *out);
unsigned usb_rates(const struct usb_caps *caps, uint32_t rates[8]);

enum usb_stage { IDLE_EP, DATA_OUT, DATA_IN, STATUS_EP, STALL_EP };
struct usb_state {
    struct mic_format record;
    uint8_t address, configuration, alt, loss;
    bool mute;
    uint32_t rate;
};
struct usb_device {
    struct mic_source mic;
    struct timbre_service service;
    struct timbre_runtime *runtime;
    struct timbre_consumer keys;
    void (*on_stop)(void *);
    void *sink;
    struct usb_caps caps;
    struct usb_descriptors descriptors;
    struct usb_state live, pending;
    enum usb_stage stage;
    uint8_t setup[8], data[USB_CONFIG_BYTES];
    uint8_t cleared; /* interrupt endpoint whose data toggle the port must reset */
    size_t length;
    uint32_t generation;
    bool hid_only, control_reply, connected, suspended, clocks, buffers, discovery, reconfigure;
};
bool usb_duplex_describe(const struct usb_caps *, struct usb_descriptors *);
bool usb_headset_attach(struct usb_device *, const struct usb_caps *, bool requested,
                        bool valid, uint32_t raw);
bool usb_headset_sample(struct usb_device *, uint32_t ms, bool valid, uint32_t raw);
void usb_capture_request(struct usb_device *, bool enable);
bool usb_capture_change(struct usb_device *, bool gain, unsigned value, enum mic_refusal from);
void usb_capture_restore(struct usb_device *);
bool usb_headset_waiting(const struct usb_device *);
void usb_capture_stop(struct usb_device *);
bool usb_capture_eligible(const struct usb_device *);
bool usb_capture_arm(struct usb_device *, uint32_t epoch, struct mic_format applied);
unsigned usb_capture_due(const struct usb_device *);
/* A due packet and one whole missed interval at high speed. */
enum { MIC_FRAMES = 12 };
/* Samples to add to the next packet for missed intervals. */
unsigned usb_capture_owed(const struct usb_device *);
/* The owner missed whole intervals. The receiver still holds their samples. */
void usb_capture_missed(struct usb_device *, unsigned intervals);
size_t usb_capture_packet(struct usb_device *, uint32_t epoch, const int32_t *mono24,
                          size_t frames, uint8_t *out, size_t capacity, uint32_t *ticket);
void usb_capture_pack(const int32_t *mono24, size_t frames, unsigned width, uint8_t *out);
bool usb_capture_done(struct usb_device *, uint32_t epoch, uint32_t ticket);
bool usb_hid_only(struct usb_device *u);
static inline struct usb_caps usb_playback_caps(bool high)
{
    return high ? (struct usb_caps){UAC2,true,1,4,500,USB_PCM_MAX,32,384000,USB_COMPACT_DUAL} :
                  (struct usb_caps){UAC1,false,1,0,500,600,32,96000,0};
}
size_t usb_other_speed(struct usb_device *u);
bool usb_attach(struct usb_device *u, const struct usb_caps *caps);
bool usb_strings(struct usb_device *u, const char *maker, const char *product, const char *serial);
void usb_reset(struct usb_device *u, bool disconnect);
void usb_suspend(struct usb_device *u);
bool usb_resume(struct usb_device *u, bool clocks, bool buffers);
bool usb_active(const struct usb_device *u, uint8_t endpoint);
bool usb_setup(struct usb_device *u, const uint8_t setup[8]);
bool usb_data(struct usb_device *u, uint8_t *data, size_t length);
bool usb_status_at(struct usb_device *u, bool success, uint32_t ms);
bool usb_status(struct usb_device *u, bool success);
uint32_t usb_key_poll(struct usb_device *u, uint32_t now_ms, bool valid, bool up,
                      bool down, uint8_t report[2]);
bool usb_report(struct usb_device *u, uint32_t generation, uint32_t now,
                const uint8_t *in, size_t n, uint8_t out[64]);
#endif
