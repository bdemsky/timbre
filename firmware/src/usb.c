// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/usb.h"
#include <string.h>

static uint32_t get(const uint8_t *p, unsigned n)
{
    uint32_t v = 0;
    for (unsigned i=0; i<n; ++i)
        v |= (uint32_t)p[i] << (8*i);
    return v;
}

static void put(uint8_t *p, uint32_t v, unsigned n)
{
    for (unsigned i=0; i<n; ++i)
        p[i] = (uint8_t)(v >> (8*i));
}

static bool stall(struct usb_device *u)
{
    u->stage = STALL_EP;
    return false;
}

static void invalidate(struct usb_device *u, bool audio_only)
{
    /* A stream opening, closing or changing its rate leaves HID configured.
     * Keep the controller session, staged pages and the cached reply. A
     * repeated request then shows whether the last write was applied. */
    if (!audio_only)
        timbre_expire(&u->service);
    if (u->on_stop)
        u->on_stop(u->sink);
    u->stage = IDLE_EP;
    timbre_consumer_cancel(&u->keys,false);
    u->discovery = false;
    if (u->generation == UINT32_MAX)
        u->connected = false;
    else
        ++u->generation;
}

/* A setting made with the Timbre controls. The host may still change it. */
static uint8_t start_gain(const struct usb_device *u)
{
    const struct timbre_editor *e=u->service.editor;
    return e ? e->mic_gain : MIC_START_LOSS;
}

void usb_reset(struct usb_device *u, bool disconnect)
{
    usb_capture_stop(u);
    /* A terminal detach can remove the host's only way to revoke a
     * temporary grant. Drop it before disconnecting the controller. */
    if (disconnect) u->mic.requested=false;
    invalidate(u, false);
    if (disconnect) {
        timbre_consumer_cancel(&u->keys,true);
        u->connected = false;
    }
    u->suspended = u->clocks = u->buffers = false;
    uint32_t rates[8];
    unsigned n = usb_rates(&u->caps,rates);
    u->live = (struct usb_state){ .mute=true, .loss=timbre_start_loss(u->service.editor), .rate=n ? (u->caps.minimum==USB_COMPACT_DUAL ? 48000 : rates[0]) : 0 };
    u->live.record=(struct mic_format){48000,0,start_gain(u)};
}

/* Descriptor construction and dual-class control dispatch run in flash.
 * Reserve instruction RAM for steady packet handling. */
#ifdef __riscv
#define USB_BUILD __attribute__((noinline,section(".text.session_setup")))
#else
#define USB_BUILD
#endif
USB_BUILD
bool usb_attach(struct usb_device *u, const struct usb_caps *c)
{
    if (!u || !c || u->connected || !usb_describe(c,&u->descriptors))
        return false;
    u->mic.available=u->mic.requested=false;
    u->caps = *c;
    u->connected = true;
    usb_reset(u,false);
    return u->connected;
}

/* Validate all three strings before publishing any descriptor index. */
USB_BUILD
bool usb_strings(struct usb_device *u, const char *maker, const char *product, const char *serial)
{
    if (!u->connected || u->live.address || !maker || !*maker || !product || !*product)
        return false;
    const char *values[] = {maker,product,serial};
    uint8_t temp[3][sizeof u->descriptors.strings[0]]={{0}};
    for (unsigned i=0; i<3; ++i) {
        if (!values[i] || !*values[i])
            continue;
        unsigned j=0;
        for (;values[i][j];++j) {
            unsigned char ch=(unsigned char)values[i][j];
            if (j>=sizeof temp[i]-1 || ch<32 || ch>126)
                return false;
            temp[i][1+j]=ch;
        }
        temp[i][0]=(uint8_t)j;
    }
    memcpy(u->descriptors.strings,temp,sizeof temp);
    for (unsigned i=0; i<3; ++i)
        u->descriptors.device[14+i]=temp[i][0] ? (uint8_t)(i+1) : 0;
    return true;
}

void usb_suspend(struct usb_device *u)
{
    usb_capture_stop(u);
    invalidate(u, false);
    /* In Session the independent pair gate inhibits suspend. Keep the
     * requested level through resume, including a quieter or muted host. */
    u->suspended = true;
    u->clocks = u->buffers = false;
}

bool usb_resume(struct usb_device *u, bool clocks, bool buffers)
{
    if (!u->connected)
        return false;
    if (!clocks || !buffers || (u->sink && !u->buffers)) {
        if (!u->suspended)
            usb_suspend(u);
        return false;
    }
    u->suspended = false;
    u->clocks = u->buffers = true;
    return true;
}

bool usb_active(const struct usb_device *u, uint8_t ep)
{
    if (!u->connected || u->suspended)
        return false;
    if (!ep)
        return true;
    if (!u->live.configuration)
        return false;
    if (ep==MIC_IN)
        return u->mic.available && u->live.record.alt && !u->hid_only && u->clocks && u->buffers;
    if (ep == HID_IN || ep == HID_OUT)
        return true;
    return !u->hid_only && u->clocks && u->buffers && u->live.alt &&
           (ep == PLAY_OUT || (ep == FEEDBACK_IN && u->caps.mode == UAC2));
}

static bool response(struct usb_device *u, const uint8_t *data, size_t n)
{
    if (!u->length || !n)
        return stall(u);
    if (n < u->length)
        u->length = n;
    if (data != u->data)
        memcpy(u->data,data,u->length);
    u->stage = DATA_IN;
    return true;
}

static bool audio_control(struct usb_device *u)
{
    const uint8_t *s = u->setup;
    bool v2 = u->caps.mode == UAC2;
    bool in = (s[0]&128) != 0;
    bool cur = s[1] == (in && !v2 ? 0x81 : 1);
    unsigned width = 0;
    if (!u->live.configuration || s[2])
        return stall(u);
    if (u->mic.available && (s[0]&127)==0x21 && s[4]==1 && s[5]==MIC_FEATURE && s[3]==2) {
        width=2;
        if (cur)
            put(u->data,65536u-u->live.record.attenuation*384u,width);
        else if (in) {
            const uint8_t range[]={1,0,0,0xe8,0,0,0x80,1};
            if (v2 && s[1]==2) return response(u,range,sizeof range);
            if (!v2 && s[1]>=0x82 && s[1]<=0x84 && u->length==2)
                return response(u,range+2+2*(s[1]-0x82),2);
        }
    } else if (u->mic.available && v2 && (s[0]&127)==0x21 && s[4]==1 && s[5]==MIC_CLOCK) {
        if (s[3]==2 && in && cur && u->length==1) {
            u->data[0]=u->clocks;
            return response(u,u->data,1);
        }
        if (s[3]!=1) return stall(u);
        if (in && s[1]==2) {
            const uint8_t range[]={2,0,0x44,0xac,0,0,0x44,0xac,0,0,0,0,0,0,
                                        0x80,0xbb,0,0,0x80,0xbb,0,0,0,0,0,0};
            return response(u,range,sizeof range);
        }
        width=4;
        put(u->data,u->live.record.rate,4);
    } else
    if ((s[0]&127) == 0x21 && s[4] == 1 && s[5] == 10 && (s[3]==1 || s[3]==2)) {
        width = s[3];
        if (cur)
            put(u->data, width == 1 ? (unsigned)u->live.mute :
                (65536u - u->live.loss*128u), width);
        else if (in && width == 2) {
            uint8_t range[] = {1,0, 0,129, 0,0, 128,0};
            put(range+4,65536u-u->service.converter_loss*128u,2);
            if (v2 && s[1]==2 && u->length>=2)
                return response(u,range,sizeof range);
            if (!v2 && s[1]>=0x82 && s[1]<=0x84 && u->length==2)
                return response(u,range+2+2*(s[1]-0x82),2);
        }
    } else if (v2 && (s[0]&127)==0x21 && s[4]==1 && s[5]==1) {
        if (s[3]==2 && in && cur && u->length==1) {
            u->data[0] = u->clocks;
            return response(u,u->data,1);
        }
        if (s[3]!=1)
            return stall(u);
        if (in && s[1]==2) {
            uint32_t rates[8];
            unsigned n = usb_rates(&u->caps,rates);
            /* A host may still request the previous 14-byte range, or
             * probe one packet. Session returns a prefix of the full list.
             * response() caps IN data at wLength and rejects zero length. */
            if (u->caps.minimum!=USB_COMPACT_DUAL &&
                u->length != 2 && u->length < 2+12*n)
                return stall(u);
            put(u->data,n,2);
            for (unsigned i=0; i<n; ++i) {
                put(u->data+2+12*i,rates[i],4);
                put(u->data+6+12*i,rates[i],4);
                put(u->data+10+12*i,0,4);
            }
            return response(u,u->data,2+12*n);
        }
        width = 4;
        put(u->data,u->live.rate,4);
    } else if (!v2 && (s[0]&127)==0x22 && s[4]==PLAY_OUT && !s[5] &&
               s[3]==1 && u->live.configuration) {
        width = 3;
        put(u->data,u->live.rate,3);
    }
    if (!cur || !width || u->length!=width)
        return stall(u);
    u->stage = in ? DATA_IN : DATA_OUT;
    return true;
}

USB_BUILD
bool usb_setup(struct usb_device *u, const uint8_t s[8])
{
    u->stage = IDLE_EP;
    if (!usb_active(u,0))
        return false;
    memcpy(u->setup,s,8);
    u->pending = u->live;
    u->control_reply=false;
    u->reconfigure = false;
    u->length = get(s+6,2);
    uint32_t value = get(s+2,2), index = get(s+4,2);
    if (!s[1] && !value && u->length==2) {
        /* Bus powered, no remote wake and no halted endpoints in this port. */
        if ((s[0]==0x80 && !index) ||
            (s[0]==0x81 && index<u->descriptors.config[4] && u->live.configuration) ||
            (s[0]==0x82 && index<=255 && (index==0x80 || usb_active(u,(uint8_t)index)))) {
            u->data[0]=u->data[1]=0;
            return response(u,u->data,2);
        }
    }
    if (!index && u->live.configuration && u->length==64 && u->runtime) {
        if (s[0]==0x21 && s[1]==9 && value==0x0207) {
            u->stage=DATA_OUT;
            return true;
        }
        if (s[0]==0xa1 && s[1]==1 && value==0x0107) {
            if (u->service.cached) return response(u,u->service.reply,64);
            memset(u->data,0,64);
            u->data[0]=7;
            return response(u,u->data,64);
        }
    }
    if (s[0]==0x80 && s[1]==6 && s[3]==3) {
        static const uint8_t language[]={4,3,9,4};
        if (!s[2] && !index)
            return response(u,language,4);
        if (index!=0x409 || !s[2] || s[2]>3)
            return stall(u);
        const uint8_t *str=u->descriptors.strings[s[2]-1];
        /* EP0 already owns a reply buffer. Expand here, retaining bLength
         * even if the host requests only the header or an odd byte count. */
        unsigned count=str[0];
        if (!count || count>=sizeof u->descriptors.strings[0])
            return stall(u);
        _Static_assert(sizeof u->data >= 2*sizeof u->descriptors.strings[0], "USB string reply");
        u->data[0]=(uint8_t)(2+2*count);
        u->data[1]=3;
        for (unsigned i=0; i<count; ++i) {
            u->data[2+2*i]=str[1+i];
            u->data[3+2*i]=0;
        }
        return response(u,u->data,u->data[0]);
    }
    if (s[0]==0x80 && s[1]==6 && !index) {
        if (value==0x600) {
            const uint8_t *device=u->descriptors.device;
            uint8_t qualifier[10]={10,6,device[2],device[3],device[4],device[5],
                                   device[6],device[7],device[17],0};
            return response(u,qualifier,sizeof qualifier);
        }
        if (value==0x700)
            return response(u,u->data,usb_other_speed(u));
        if (value==0x100)
            return response(u,u->descriptors.device,18);
        if (value==0x200)
            return response(u,u->descriptors.config,u->descriptors.length);
    }
    if (s[0]==0x81 && s[1]==6 && !index && u->live.configuration) {
        if (value==0x2200)
            return response(u,u->descriptors.report,u->descriptors.report_length);
        if (value==0x2100)
            return response(u,u->descriptors.config+18,9);
    }
    if (s[0]==0x80 && s[1]==8 && !value && !index && u->length==1)
        return response(u,&u->live.configuration,1);
    if (s[0]==0x81 && s[1]==10 && !value && index<u->descriptors.config[4] && u->length==1 &&
        u->live.configuration) {
        u->data[0] = index==2 ? u->live.alt : 0;
        if (index==MIC_INTERFACE) u->data[0]=u->live.record.alt;
        return response(u,u->data,1);
    }
    /* Error recovery by common HID stacks. No endpoint halts here, but the
     * host restarts its data toggle. Reports are sent only on change. */
    if (!u->length && u->live.configuration && ((s[0]==2 && s[1]==1 && !value && index<=255 &&
            (!(index&127) || usb_active(u,(uint8_t)index))) ||
            (s[0]==0x21 && s[1]==10 && !index))) {
        u->stage=STATUS_EP;
        return true;
    }
    if ((s[0]&0x60)==0x20)
        return u->hid_only ? stall(u) : audio_control(u);
    if (u->length)
        return stall(u);
    if (!s[0] && s[1]==5 && !index && value<=127 && !u->live.configuration)
        u->pending.address = (uint8_t)value;
    else if (!s[0] && s[1]==9 && !index && value<=1 && u->live.address) {
        u->pending.configuration = (uint8_t)value;
        u->pending.alt = 0;
        u->pending.record=(struct mic_format){48000,0,start_gain(u)};
        /* Some hosts never send a volume or mute command. Start quiet,
         * not silent. */
        u->pending.mute = !value;
        u->pending.loss = timbre_start_loss(u->service.editor);
        u->reconfigure = true;
    } else if (s[0]==1 && s[1]==11 && index<u->descriptors.config[4] && u->live.configuration) {
        struct usb_format f;
        if (index==MIC_INTERFACE) {
            /* The interface remains advertised until disconnect. The host
             * must still be able to close it after unplug or quarantine. */
            if (value>2 || (value && (!u->mic.available || !u->buffers || !u->clocks)))
                return stall(u);
            u->pending.record.alt=(uint8_t)value;
            u->stage=STATUS_EP;
            return true;
        }
        if (value && (index!=2 || !u->buffers || !u->clocks ||
                      !usb_format(&u->caps,value,u->live.rate,&f)))
            return stall(u);
        if (index==2) {
            u->pending.alt = (uint8_t)value;
            u->reconfigure = true;
        }
    } else
        return stall(u);
    u->stage = STATUS_EP;
    return true;
}

/* Hosts may request any 1/256 dB volume. Round to the nearest step of loss
 * and limit to the advertised range. 0x8000 means silence, the largest loss. */
static unsigned volume_steps(uint32_t value, unsigned step, unsigned most)
{
    if (value<0x8000) return 0;
    unsigned loss=(65536u-value+step/2)/step;
    return loss>most ? most : loss;
}

bool usb_data(struct usb_device *u, uint8_t *p, size_t n)
{
    if (!p || n != u->length)
        return stall(u);
    if (u->stage==DATA_IN)
        memcpy(p,u->data,n);
    else if (u->stage==DATA_OUT && u->setup[0]==0x21 && u->setup[1]==9 &&
             u->setup[2]==7 && u->setup[3]==2) {
        if (n!=64 || p[0]!=7) return stall(u);
        memcpy(u->data,p,64);
    } else if (u->stage==DATA_OUT) {
        uint32_t value = get(p,(unsigned)n);
        if (u->setup[5]==MIC_FEATURE) {
            if (n!=2) return stall(u);
            u->pending.record.attenuation=(uint8_t)volume_steps(value,384,16);
        } else if (u->setup[5]==MIC_CLOCK) {
            if (n!=4 || (value!=44100 && value!=48000)) return stall(u);
            u->pending.record.rate=value;
        } else
        if (n==1 && value<=1)
            u->pending.mute = value!=0;
        else if (n==2)
            u->pending.loss = (uint8_t)volume_steps(value,128,254);
        else if (n>=3) {
            uint32_t rates[8];
            unsigned count = usb_rates(&u->caps,rates);
            while (count && rates[count-1]!=value)
                --count;
            if (!count)
                return stall(u);
            /* Hosts repeat the current rate at every open. Keep the stream
             * and the control session then. */
            u->pending.rate = value;
            u->reconfigure = value != u->live.rate;
        } else
            return stall(u);
    } else
        return stall(u);
    u->stage = STATUS_EP;
    return true;
}

bool usb_status(struct usb_device *u, bool success)
{
    return usb_status_at(u,success,0);
}

bool usb_status_at(struct usb_device *u, bool success, uint32_t ms)
{
    bool ok = success && u->stage==STATUS_EP && usb_active(u,0);
    u->stage = IDLE_EP;
    if (ok && u->setup[0]==0x21 && u->setup[1]==9 && u->setup[2]==7 && u->setup[3]==2) {
        uint8_t reply[64];
        /* Commit only after status. A malformed OMEL request has no reply. */
        u->control_reply=usb_report(u,u->generation,ms,u->data,64,reply);
        return true;
    }
    if (ok && u->setup[0]==2 && u->setup[1]==1) {
        if (u->setup[4]==HID_IN || u->setup[4]==HID_OUT) u->cleared=u->setup[4];
        return true;
    }
    if (ok && u->setup[0]==0x21 && u->setup[1]==10) return true;
    if (ok) {
        if (u->reconfigure) {
            invalidate(u, u->setup[0] || u->setup[1] != 9);
            if (!u->connected) return false;
        }
        /* An interrupt report or local key can change gain between
         * SETUP and STATUS. Only commit the fields this transfer owns. */
        bool configuration=u->setup[0]==0 && u->setup[1]==9;
        bool audio_write=u->setup[0]==0x21 && u->setup[1]==1 && u->setup[5]==10;
        if (configuration || (u->setup[0]==1 && u->setup[1]==11 && u->setup[4]==MIC_INTERFACE) ||
            u->pending.record.attenuation!=u->live.record.attenuation ||
            u->pending.record.rate!=u->live.record.rate)
            usb_capture_stop(u);
        if (!configuration) {
            if (!audio_write || u->length!=1) u->pending.mute=u->live.mute;
            if (!audio_write || u->length!=2) u->pending.loss=u->live.loss;
        }
        /* Portable paths require a fresh unmute after retuning. Never
         * increase a quieter host setting, including during STATUS. The
         * compact player retains both controls behind its pair gate. */
        bool gated=u->caps.minimum==USB_COMPACT_DUAL;
        /* Session also gates the Class 1 pair across endpoint SET_CUR.
         * Hosts need not send a second unmute after a rate change. */
        gated |= u->caps.mode==UAC1;
        if (!gated && u->pending.rate!=u->live.rate) {
            u->pending.mute=true;
            if (u->pending.loss<TIMBRE_START_LOSS)
                u->pending.loss=TIMBRE_START_LOSS;
        }
        if (u->pending.loss < u->service.converter_loss)
            u->pending.loss = u->service.converter_loss;
        u->live = u->pending;
    }
    return ok;
}

uint32_t usb_key_poll(struct usb_device *u, uint32_t now, bool valid, bool up,
                      bool down, uint8_t report[2])
{
    if (u->hid_only || !usb_active(u,HID_IN) || !u->clocks)
        return 0;
    return timbre_consumer_poll(&u->keys,now,valid,up,down,report);
}

bool usb_report(struct usb_device *u, uint32_t generation, uint32_t now,
                const uint8_t *in, size_t n, uint8_t out[64])
{
    if (!u || generation!=u->generation || !usb_active(u,HID_OUT) ||
        !u->clocks || !u->buffers || !u->runtime) return false;
    u->service.capture = u->runtime->board.mic_bound && !u->hid_only &&
                         u->descriptors.config[4]==4 ? u : NULL;
    if (!timbre_report(&u->service,u->runtime,now,in,n,out)) return false;
    u->discovery=true;
    return true;
}
