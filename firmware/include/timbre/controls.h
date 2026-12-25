// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_CONTROLS_H
#define TIMBRE_CONTROLS_H
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

enum timbre_mode { UAC1 = 1, UAC2 = 2 };
struct timbre_identity {
    uint16_t vid, pid;
    const char *manufacturer, *product, *serial;
};
bool timbre_identity(struct timbre_identity *out, enum timbre_mode mode,
                     const char *manufacturer, const char *product, const char *serial);
void timbre_report_crc(const uint8_t payload[59], uint8_t out[4]);

enum timbre_key { KEY_NONE, KEY_UP, KEY_DOWN, KEY_CHORD };
struct timbre_keys {
    enum timbre_key candidate;
    uint32_t since;
    bool armed;
};
enum { TIMBRE_CONSUMER_ID = 1 };
/* One press followed by an acknowledged neutral report. Serialize calls.
 * Keep ticket storage across USB sessions. Zero-initialize before first use. */
struct timbre_consumer {
    struct timbre_keys keys;
    uint32_t ticket;
    bool inflight, release;
};
void timbre_consumer_cancel(struct timbre_consumer *c, bool disconnected);
enum media_action { MEDIA_NONE, MEDIA_UP, MEDIA_DOWN, MEDIA_NEXT=4, MEDIA_PREVIOUS=8, MEDIA_PLAY=16 };
uint32_t timbre_consumer_send(struct timbre_consumer *, unsigned action, uint8_t report[2]);
uint32_t timbre_consumer_poll(struct timbre_consumer *c, uint32_t now_ms,
                              bool valid, bool up, bool down, uint8_t report[2]);
bool timbre_consumer_complete(struct timbre_consumer *c, uint32_t ticket, bool delivered);

enum timbre_key timbre_button(struct timbre_keys *keys, uint32_t now_ms,
                              bool valid, bool up, bool down);
#endif
