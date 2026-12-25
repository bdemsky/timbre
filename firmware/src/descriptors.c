// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/usb.h"
#include <string.h>

static const uint32_t rates[] = {44100,48000,88200,96000,176400,192000,352800,384000};

bool usb_format(const struct usb_caps *c, unsigned alt, uint32_t rate, struct usb_format *out)
{
    if (!c || !out || (c->mode != UAC1 && c->mode != UAC2) ||
        !alt || alt > (c->mode == UAC1 ? 2u : 3u) ||
        !c->interval || c->interval > 16 || c->ppm > 1000000 ||
        (c->mode == UAC2 && (!c->feedback_interval || c->feedback_interval > 16)) ||
        rate > c->max_rate || c->slot_bits > 32 || c->slot_bits < 8*(alt+1))
        return false;
    /* The eight-rate interface reserves 49 stereo frames at every width.
     * Its clock starts at 48 kHz like the two-rate interface. */
    bool wide = c->minimum==USB_COMPACT_DUAL && c->max_rate==384000 && c->budget==USB_PCM_MAX;
    if (c->minimum && (c->mode!=UAC2 || !c->high_speed || (alt!=1 && !wide && c->budget!=56) ||
        c->minimum > USB_COMPACT_DUAL ||
        (!wide && rate!=48000 && !(c->minimum==USB_COMPACT_DUAL && rate==44100)) || c->interval!=1)) return false;
    unsigned count = c->mode == UAC1 ? 4u : 8u;
    unsigned i = 0;
    while (i < count && rates[i] != rate)
        ++i;
    if (i == count)
        return false;
    unsigned base = c->high_speed ? 8000u : 1000u;
    unsigned period = 1u << (c->interval-1);
    if (base % period)
        return false;
    unsigned ticks = base / period;
    unsigned packet = c->mode == UAC1 ? (alt == 1 ? 400u : 600u) : 776u;
    if (c->minimum) packet=(wide ? 98u : 14u)*(alt+1u);
    /* Every supported rate is a multiple of 100 Hz. Split the ppm
     * correction before multiplying (largest product < 38.4 million).
     * For integral ticks, ceil(ceil(x)/ticks) equals ceil(x/ticks). */
    unsigned hundreds = rate / 100;
    unsigned drift = hundreds * (c->ppm / 10000) +
                     (hundreds * (c->ppm % 10000) + 9999) / 10000;
    unsigned frames = (rate + drift + ticks - 1) / ticks;
    if (packet > c->budget || frames*2*(alt+1) > packet)
        return false;
    *out = (struct usb_format){8*(alt+1), alt+1, packet, ticks,
                                (unsigned)frames, rate * 2 * c->slot_bits};
    return true;
}

static unsigned alternatives(const struct usb_caps *c)
{
    unsigned max = 0;
    struct usb_format f;
    while (usb_format(c,max+1,c->minimum ? 48000 : rates[0],&f))
        ++max;
    return max;
}

unsigned usb_rates(const struct usb_caps *c, uint32_t dest[8])
{
    /* One common clock domain. Every advertised rate fits every PCM alt. */
    unsigned max = alternatives(c);
    if (!max) return 0;
    unsigned count = 0;
    for (unsigned i = 0; i < 8; ++i) {
        struct usb_format f;
        bool ok = true;
        for (unsigned alt = 1; alt <= max; ++alt)
            ok = ok && usb_format(c, alt, rates[i], &f);
        if (ok)
            dest[count++] = rates[i];
    }
    return count;
}

struct config_writer { uint8_t *config; size_t length; };

static bool append(struct config_writer *d, const uint8_t *p, size_t n)
{
    if (n > USB_CONFIG_BYTES - d->length)
        return false;
    memcpy(d->config+d->length, p, n);
    d->length += n;
    return true;
}

#define PUT(...) do { const uint8_t part[] = {__VA_ARGS__}; \
    if (!append(d, part, sizeof part)) return false; } while (0)

static bool configuration(const struct usb_caps *c, struct config_writer *d, bool mic,
                          size_t report_length)
{
    uint32_t list[8];
    uint8_t count=(uint8_t)usb_rates(c,list);
    if (!count) return false;
    bool v2=c->mode==UAC2;
    uint8_t protocol=v2 ? 0x20 : 0;
    PUT(9,2,0,0,mic ? 4 : 3,1,0,0x80,50);
    PUT(9,4,0,0,2,3,0,0,0);
    PUT(9,0x21,0x11,1,0,1,0x22,(uint8_t)report_length,0);
    PUT(7,5,HID_OUT,3,64,0,1);
    PUT(7,5,HID_IN,3,64,0,1);
    PUT(8,11,1,mic ? 3 : 2,1,0,protocol,0);
    PUT(9,4,1,0,0,1,1,protocol,0);
    size_t ac = d->length;
    if (v2) {
        PUT(9,0x24,1,0,2,8,0,0,0);
        PUT(8,0x24,10,1,3,7,0,0);
        PUT(17,0x24,2,3,1,1,0,1,2,3,0,0,0,0,0,0,0);
        PUT(18,0x24,6,10,3,15,0,0,0,0,0,0,0,0,0,0,0,0);
        PUT(12,0x24,3,4,2,3,0,10,1,0,0,0);
    } else {
        if (mic) {
            PUT(10,0x24,1,0,1,0,0,2,2,MIC_INTERFACE);
        } else
        {
            PUT(9,0x24,1,0,1,0,0,1,2);
        }
        PUT(12,0x24,2,3,1,1,0,2,3,0,0,0);
        PUT(10,0x24,6,10,3,1,3,0,0,0);
        PUT(9,0x24,3,4,2,3,0,10,0);
    }
    /* Microphone terminal 12 -> master gain 14 -> USB terminal 13.
     * The ADC has its own clock. No implicit feedback for playback. */
    if (mic && v2) {
        PUT(8,0x24,10,MIC_CLOCK,3,7,0,0);
        PUT(17,0x24,2,12,1,2,0,MIC_CLOCK,1,0,0,0,0,0,0,0,0);
        PUT(14,0x24,6,MIC_FEATURE,12,12,0,0,0,0,0,0,0,0);
        PUT(12,0x24,3,13,1,1,0,MIC_FEATURE,MIC_CLOCK,0,0,0);
    } else if (mic) {
        PUT(12,0x24,2,12,1,2,0,1,0,0,0,0);
        PUT(9,0x24,6,MIC_FEATURE,12,1,2,0,0);
        PUT(9,0x24,3,13,1,1,0,MIC_FEATURE,0);
    }
    d->config[ac+(v2 ? 6u : 5u)] = (uint8_t)(d->length-ac);
    PUT(9,4,2,0,0,1,2,protocol,0);
    for (uint8_t alt = 1; alt <= alternatives(c); ++alt) {
        struct usb_format f;
        if (!usb_format(c,alt,list[0],&f))
            return false;
        uint8_t lo = (uint8_t)f.packet, hi = (uint8_t)(f.packet >> 8);
        PUT(9,4,2,alt,v2 ? 2 : 1,1,2,protocol,0);
        if (v2) {
            PUT(16,0x24,1,3,0,1,1,0,0,0,2,3,0,0,0,0);
            PUT(6,0x24,2,1,(uint8_t)f.container,(uint8_t)f.precision);
            PUT(7,5,PLAY_OUT,5,lo,hi,c->interval);
            PUT(8,0x25,1,0,0,0,0,0);
            PUT(7,5,FEEDBACK_IN,0x11,4,0,c->feedback_interval);
        } else {
            PUT(7,0x24,1,3,1,1,0);
            PUT((uint8_t)(8+3*count),0x24,2,1,2,(uint8_t)f.container,(uint8_t)f.precision,count);
            for (unsigned i=0; i<count; ++i)
                PUT((uint8_t)list[i],(uint8_t)(list[i]>>8),(uint8_t)(list[i]>>16));
            PUT(9,5,PLAY_OUT,9,lo,hi,c->interval,0,0);
            PUT(7,0x25,1,1,0,0,0);
        }
    }
    if (mic) {
        PUT(9,4,MIC_INTERFACE,0,0,1,2,protocol,0);
        for (uint8_t width=2; width<=3; ++width) {
            uint8_t packet=(uint8_t)((c->high_speed ? MIC_FRAMES : 49)*width);
            PUT(9,4,MIC_INTERFACE,(uint8_t)(width-1),1,1,2,protocol,0);
            if (v2) {
                PUT(16,0x24,1,13,0,1,1,0,0,0,1,0,0,0,0,0);
                PUT(6,0x24,2,1,width,(uint8_t)(8*width));
                PUT(7,5,MIC_IN,5,packet,0,1);
                PUT(8,0x25,1,0,0,0,0,0);
            } else {
                PUT(7,0x24,1,13,1,1,0);
                PUT(11,0x24,2,1,1,width,(uint8_t)(8*width),1,0x80,0xbb,0);
                PUT(9,5,MIC_IN,5,packet,0,1,0,0);
                PUT(7,0x25,1,0,0,0,0);
            }
        }
    }
    d->config[2] = (uint8_t)d->length;
    d->config[3] = (uint8_t)(d->length>>8);
    return true;
}

static bool describe(const struct usb_caps *c, struct usb_descriptors *d, bool mic)
{
    if (!c || !d) return false;
    memset(d,0,sizeof *d);
    bool v2 = c->mode == UAC2;
    const uint8_t device[] = {18,1,0,2,0xef,2,1,64,0x72,0x29,
        v2 ? 0x26 : 0x27,1,0,1,0,0,0,1};
    memcpy(d->device,device,sizeof device);
    /* Vendor-defined report 7, 63 bytes each direction. */
    static const uint8_t hid[] = {
        /* HID Consumer page, Volume +/-, next/previous, play/pause, three pad bits. */
        0x05,0x0c,0x09,1,0xa1,1,0x85,TIMBRE_CONSUMER_ID,
        0x15,0,0x25,1,0x75,1,0x95,5,0x09,0xe9,0x09,0xea,0x09,0xb5,0x09,0xb6,0x09,0xcd,0x81,2,
        0x95,3,0x81,3,0xc0,
        0x06,0,0xff,0x09,1,0xa1,1,0x85,7,0x15,0,
        0x26,0xff,0,0x75,8,0x95,63,0x09,2,0x81,2,0x09,3,0x91,2,0xc0};
    _Static_assert(sizeof hid<=sizeof d->report,"HID descriptor exceeds fixture");
    d->report_length=sizeof hid;
    memcpy(d->report,hid,sizeof hid);
    struct config_writer writer={d->config,0};
    if (!configuration(c,&writer,mic,d->report_length)) return false;
    d->length=writer.length;
    return true;
}

/* USB 2.0 sections 9.6.2 and 9.6.4. Both personalities expose the same
 * vendor and consumer HID reports. Build into EP0 storage, leaving the
 * live descriptors, string indices and endpoint ownership untouched. */
size_t usb_other_speed(struct usb_device *u)
{
    if (u->hid_only) {
        memcpy(u->data,u->descriptors.config,u->descriptors.length);
        u->data[1]=7;
        return u->descriptors.length;
    }
    struct usb_caps other=usb_playback_caps(!u->caps.high_speed);
    struct config_writer writer={u->data,0};
    if (!configuration(&other,&writer,false,u->descriptors.report_length)) return 0;
    u->data[1]=7;
    return writer.length;
}

bool usb_describe(const struct usb_caps *c, struct usb_descriptors *d)
{
    return describe(c,d,false);
}

bool usb_duplex_describe(const struct usb_caps *c, struct usb_descriptors *d)
{
    return describe(c,d,true);
}

/* Dedicated idle personality. Keep the Melody VID/PID and advertise
 * only the vendor collection. No consumer keys or audio. */
bool usb_hid_only(struct usb_device *u)
{
    if (!u || !u->connected || u->live.address ||
        u->live.configuration || u->hid_only) return false;
    struct usb_descriptors *d=&u->descriptors;
    size_t vendor=0;
    while (vendor<d->report_length && d->report[vendor]!=0xc0) ++vendor;
    if (++vendor>=d->report_length || d->length<41) return false;
    d->report_length-=vendor;
    memmove(d->report,d->report+vendor,d->report_length);
    d->device[4]=d->device[5]=d->device[6]=0;
    d->length=41;
    d->config[2]=41;
    d->config[3]=0;
    d->config[4]=1;
    d->config[25]=(uint8_t)d->report_length;
    u->hid_only=true;
    return true;
}
