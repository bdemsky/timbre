// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_PHONE_H
#define TIMBRE_PHONE_H
#include "timbre/audio_link.h"
#include "timbre/reply.h"
#include "timbre/usb.h"
/* Commands from a web page heard in the playback stream. Any audio could
 * carry them, so only listening choices are here. Never add volume, mute,
 * flash, USB, S/PDIF or firmware operations. Every command names a final
 * state, so repeating one is harmless. PHONE_READ changes no setting. It is
 * answered while the host has the microphone open. If USB offers none, the
 * first request until power off makes the DAC reconnect with one. */
enum { PHONE_MAGIC=0xa1, PHONE_PART_BANDS=4, PHONE_SCENE_PART=27,
       PHONE_FEATURES=2 }; /* In the answer. Zero from firmware that ends at PHONE_READ. */
enum phone_operation { PHONE_SELECT=1, PHONE_EQ_ENABLE=2, PHONE_LISTEN=3, PHONE_EQ=4, PHONE_READ=5,
                       PHONE_EDIT=6, PHONE_EQ_SLOT=7, PHONE_SCENE=8, PHONE_RESET=9, PHONE_MIC=10,
                       PHONE_KEEP=11 };
struct phone {
    struct link link;
    unsigned rate;
    bool open;
    uint8_t eq[68], transfer, slot, have;
    uint32_t accepted, refused;
};
/* Outside struct phone. Packet code reaches the fields after it with short
 * offsets, and its instruction memory is nearly full. */
extern struct reply phone_reply;
bool phone_command(struct phone *, struct timbre_service *, struct timbre_runtime *,
                   const uint8_t *, unsigned);
void phone_answer(struct usb_device *, const struct timbre_runtime *);
/* Call before the renderer consumes the next frames of its input queue. */
void phone_listen(struct phone *, struct usb_device *, struct timbre_runtime *, unsigned frames);
#endif
