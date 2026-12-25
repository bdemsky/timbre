// SPDX-License-Identifier: GPL-3.0-only
#include "report_internal.h"
#include <string.h>

/* Only while connecting. Keep it out of the instruction RAM. */
#ifdef __riscv
__attribute__((noinline,section(".text.session_setup")))
#endif
bool timbre_identity(struct timbre_identity *out, enum timbre_mode mode,
                     const char *manufacturer, const char *product, const char *serial)
{
    if (!out || (mode != UAC1 && mode != UAC2) ||
        !manufacturer || !*manufacturer || !product || !*product)
        return false;
    *out = (struct timbre_identity){ 0x2972, mode == UAC1 ? 0x0127 : 0x0126,
                                     manufacturer, product, serial && *serial ? serial : NULL };
    return true;
}

/* Reflected CRC-32/ISO-HDLC over the first 59 payload bytes. */
void timbre_report_crc(const uint8_t p[59], uint8_t out[4])
{
    /* Each entry advances the index eight times with the reflected
     * polynomial 0xedb88320. XOR the two nibble contributions at build
     * time so the live control path has one dependent load per byte. */
#define ROW(x) \
    (x), (x)^0x77073096u, (x)^0xee0e612cu, (x)^0x990951bau, \
    (x)^0x076dc419u, (x)^0x706af48fu, (x)^0xe963a535u, (x)^0x9e6495a3u, \
    (x)^0x0edb8832u, (x)^0x79dcb8a4u, (x)^0xe0d5e91eu, (x)^0x97d2d988u, \
    (x)^0x09b64c2bu, (x)^0x7eb17cbdu, (x)^0xe7b82d07u, (x)^0x90bf1d91u
    static const uint32_t octet[256] = {
        ROW(0x00000000u), ROW(0x1db71064u), ROW(0x3b6e20c8u), ROW(0x26d930acu),
        ROW(0x76dc4190u), ROW(0x6b6b51f4u), ROW(0x4db26158u), ROW(0x5005713cu),
        ROW(0xedb88320u), ROW(0xf00f9344u), ROW(0xd6d6a3e8u), ROW(0xcb61b38cu),
        ROW(0x9b64c2b0u), ROW(0x86d3d2d4u), ROW(0xa00ae278u), ROW(0xbdbdf21cu),
    };
#undef ROW
    uint32_t crc = UINT32_MAX;
    for (unsigned i = 0; i < 59; ++i)
        crc = (crc >> 8) ^ octet[(crc ^ p[i]) & 255];
    for (unsigned i = 0; i < 4; ++i)
        out[i] = (uint8_t)(~crc >> (8*i));
}

/* Runs once when a control page connects. Leave it in flash. */
#ifdef __riscv
__attribute__((noinline,section(".text.session_setup")))
#endif
bool timbre_hello_fields(const uint8_t *request, size_t length, uint8_t reply[64])
{
    static const uint8_t header[] = {7, 'O','M','E','L', 0,0,1,1};
    if (!request || !reply || length != 64 || memcmp(request, header, sizeof header))
        return false;
    for (unsigned i = 17; i < 60; ++i)
        if (request[i])
            return false;
    uint8_t crc[4];
    timbre_report_crc(request + 1, crc);
    if (memcmp(request + 60, crc, 4))
        return false;
    memmove(reply, request, 64);
    reply[8] = 0x81;
    reply[18] = 1; /* Independent development version 0.1.0, no capabilities. */
    return true;
}

/* Require stable release after boot, invalid input, a chord or a reported edge. */
enum timbre_key timbre_button(struct timbre_keys *k, uint32_t now,
                              bool valid, bool up, bool down)
{
    enum timbre_key raw = !valid || (up && down) ? KEY_CHORD :
                          up ? KEY_UP : down ? KEY_DOWN : KEY_NONE;
    if (raw == KEY_CHORD)
        k->armed = false;
    if (raw != k->candidate) {
        k->candidate = raw;
        k->since = now;
    } else if (now - k->since >= 20) {
        if (raw == KEY_NONE)
            k->armed = true;
        else if (k->armed) {
            k->armed = false;
            return raw;
        }
    }
    return KEY_NONE;
}

void timbre_consumer_cancel(struct timbre_consumer *c, bool disconnected)
{
    c->keys=(struct timbre_keys){.candidate=KEY_CHORD};
    c->release=!disconnected && (c->release || c->inflight);
    c->inflight=false;
}

uint32_t timbre_consumer_poll(struct timbre_consumer *c, uint32_t now,
                              bool valid, bool up, bool down, uint8_t report[2])
{
    if (!c || !report)
        return 0;
    enum timbre_key event=timbre_button(&c->keys,now,valid,up,down);
    return timbre_consumer_send(c,event==KEY_UP ? MEDIA_UP : event==KEY_DOWN ? MEDIA_DOWN : MEDIA_NONE,report);
}

uint32_t timbre_consumer_send(struct timbre_consumer *c, unsigned action, uint8_t report[2])
{
    if (!c || !report || (action && action!=MEDIA_UP && action!=MEDIA_DOWN &&
                          action!=MEDIA_NEXT && action!=MEDIA_PREVIOUS &&
                          action!=MEDIA_PLAY))
        return 0;
    /* Never queue a delayed volume increase or start a press without a
     * remaining release ticket. Release takes priority over new input. */
    if (c->inflight || c->ticket==UINT32_MAX ||
        (!c->release && (action==MEDIA_NONE || c->ticket==UINT32_MAX-1u)))
        return 0;
    report[0]=TIMBRE_CONSUMER_ID;
    report[1]=c->release ? 0 : (uint8_t)action;
    c->inflight=true;
    return ++c->ticket;
}

bool timbre_consumer_complete(struct timbre_consumer *c, uint32_t ticket, bool delivered)
{
    if (!c || !c->inflight || ticket!=c->ticket)
        return false;
    c->inflight=false;
    /* A lost completion may mean that the host saw the press. Never
     * replay a press. Keep sending neutral until delivery is confirmed. */
    c->release=!c->release || !delivered;
    return true;
}
