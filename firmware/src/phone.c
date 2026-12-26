// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/phone.h"
#include <string.h>
struct reply phone_reply;
#ifdef __riscv
#define PHONE_CODE __attribute__((noinline,section(".text.session_setup")))
#else
#define PHONE_CODE
#endif
/* Header: slot in the low nibble and part in the high one, then a transfer
 * number. Part 0 adds the band count, plus 128 for an EQ that is off, and the
 * preamp. All parts carry up to four six-byte bands, three in part 0. Order
 * and repeats do not matter. */
PHONE_CODE
static bool equalizer(struct phone *p, struct timbre_service *s, struct timbre_runtime *r,
                      const uint8_t *q, unsigned n)
{
    unsigned slot=q[0]&15, part=q[0]>>4;
    if (!slot || slot>TIMBRE_SLOTS || part>2) return false;
    if (!p->have || p->transfer!=q[1] || p->slot!=slot) {
        memset(p->eq,0,sizeof p->eq);
        p->have=0;
        p->transfer=q[1];
        p->slot=(uint8_t)slot;
    }
    q+=2;
    n-=2;
    if (!part) {
        if (n<3 || (n-3)%6 || n>3+18 || (q[0]&127)>TIMBRE_BANDS) return false;
        p->eq[0]=q[0]&127;
        p->eq[1]=!(q[0]&128);
        p->eq[2]=q[1];
        p->eq[3]=q[2];
        memcpy(p->eq+8,q+3,n-3);
    } else {
        if (!n || n%6 || n>6*PHONE_PART_BANDS || (part==2 && n>18)) return false;
        memcpy(p->eq+8+18+24*(part-1),q,n);
    }
    p->have|=(uint8_t)(1u<<part);
    if (!(p->have&1)) return true;
    unsigned need=p->eq[0]<=3 ? 1 : p->eq[0]<=7 ? 3 : 7;
    if (p->have!=need) return p->have<need;
    p->have=0;
    return timbre_replace_eq(s,r,slot,p->eq);
}
/* Stereo flags, crossfeed and scene in one or two parts. Header: slot and part
 * as above, then a CRC-16 of the slot and all data. It names the transfer and
 * proves that both parts belong to it. Shares the EQ buffer. */
PHONE_CODE
static bool scene(struct phone *p, struct timbre_service *s, struct timbre_runtime *r,
                  const uint8_t *q, unsigned n)
{
    enum { WHOLE=128, TAG=64 };
    unsigned slot=q[0]&15, part=q[0]>>4;
    uint8_t name=(uint8_t)(WHOLE|slot);
    if (!slot || slot>TIMBRE_SLOTS || part>1) return false;
    if (!p->have || p->slot!=name || memcmp(p->eq+TAG,q+1,2)) {
        memset(p->eq,0,sizeof p->eq);
        p->have=0;
        p->slot=name;
        memcpy(p->eq+TAG,q+1,2);
    }
    q+=3;
    n-=3;
    if (part ? n!=3+SCENE_BYTES-PHONE_SCENE_PART : n!=3 && n!=PHONE_SCENE_PART) return false;
    memcpy(p->eq+part*PHONE_SCENE_PART,q,n);
    p->have|=(uint8_t)(1u<<part);
    /* Three bytes alone remove the scene. */
    unsigned size=!part && n==3 ? 3 : 3+SCENE_BYTES;
    if (size>3 && p->have!=3) return true;
    p->have=0;
    if (link_crc(p->eq,size,(uint8_t)slot)!=(p->eq[TAG]<<8 | p->eq[TAG+1])) return false;
    return timbre_replace_scene(s,r,slot,p->eq);
}
/* The edits offered over USB, with the same checks. Only listening choices are
 * let through. Name, listening, renderer and personal EQ send their values.
 * Globals and preferences send the field mask and the values of set bits. */
PHONE_CODE
static bool edit(struct timbre_service *s, struct timbre_runtime *r, const uint8_t *q, unsigned n)
{
    uint8_t in[64]={0}, out[64]={0}, *a=in+26;
    unsigned op=q[0];
    in[8]=q[0];
    in[18]=q[1];
    q+=2;
    n-=2;
    if (op==OMEL_GLOBALS || op==OMEL_UPDATE_PREFS) {
        unsigned head=op==OMEL_GLOBALS ? 2 : 1;
        if (in[18]!=1 || n<=head) return false;
        unsigned mask=q[0];
        if (head==2) mask|=(unsigned)q[1]<<8;
        else if (mask&3) return false; /* the host owns volume and mute */
        memcpy(a,q,head);
        q+=head;
        n-=head;
        for (unsigned i=0;i<10;i++) if (mask>>i&1) {
            if (!n--) return false;
            a[head+i]=*q++;
        }
        if (n) return false;
    } else {
        if (op==OMEL_NAME ? n>8 : op==OMEL_PERSONAL ? n>24 || n%4 :
            op==OMEL_MEASURED ? n!=7 : op!=OMEL_LISTEN || n!=6) return false;
        a[0]=1;
        memcpy(a+1,q,n);
    }
    /* Whole dB steps round the volume over USB. Not here. */
    uint8_t *loss=s->editor->loss, before=loss ? *loss : 0;
    bool ok=timbre_edit(s->editor,r,in,out)==PROFILE_OK;
    if (loss) *loss=before;
    return ok;
}
PHONE_CODE
bool phone_command(struct phone *p, struct timbre_service *s, struct timbre_runtime *r,
                   const uint8_t *q, unsigned n)
{
    struct timbre_editor *e=s->editor;
    bool ok=false;
    uint8_t own[LINK_MAX];
    if (!e || n<3 || n>sizeof own || q[0]!=PHONE_MAGIC) goto done;
    /* Slot 0 is the profile that plays. The page cannot know which that is
     * when the buttons on the DAC changed it. */
    unsigned op=q[1], at=op==PHONE_EDIT ? 3 : 2;
    memcpy(own,q,n);
    q=own;
    if ((op==PHONE_LISTEN || op==PHONE_EQ || op==PHONE_EQ_SLOT || op==PHONE_EDIT) && n>at && !(own[at]&15))
        own[at]|=e->selected;
    unsigned slot=q[2];
    if (op==PHONE_SELECT && n==3 && slot && slot<=TIMBRE_SLOTS) {
        ok=timbre_load(e,r,slot);
    } else if (op==PHONE_KEEP && n==3 && slot && slot<=TIMBRE_SLOTS) {
        ok=timbre_store(e,r,slot);
    } else if (op==PHONE_EQ_ENABLE && n==3 && q[2]<=1) {
        if (e->bypass==q[2]) e->refresh=true;
        e->bypass=!q[2];
        if (e->bypass) e->genre=0;
        ok=true;
    } else if (op==PHONE_LISTEN && n==4 && slot && slot<=TIMBRE_SLOTS && q[3]<=2) {
        /* Same three choices as the long two-button gesture on the DAC. */
        if (timbre_step_mode(e,slot,(enum timbre_step)q[3]) && e->selected==slot) e->refresh=true;
        ok=true;
    } else if (op==PHONE_EQ && n>=5)
        ok=equalizer(p,s,r,q+2,n-2);
    else if (op==PHONE_READ && n==3) {
        phone_reply.request=q[2];
        phone_reply.wanted=ok=true;
    } else if (op==PHONE_EDIT && n>=4)
        ok=edit(s,r,q+2,n-2);
    else if (op==PHONE_EQ_SLOT && n==4 && q[3]<=1)
        ok=timbre_switch_eq(s,r,slot,q[3]!=0);
    else if (op==PHONE_SCENE && n>5)
        ok=scene(p,s,r,q+2,n-2);
    else if (op==PHONE_RESET && n==7 && !memcmp(q+2,"RESET",5))
        ok=timbre_reset(s,r);
    else if (op==PHONE_MIC && n==4 && q[2]<=1 && s->capture)
        ok=usb_capture_change(s->capture,q[2]!=0,q[3],MIC_OFF_SOUND);
done:
    if (ok) ++p->accepted;
    else ++p->refused;
    return ok;
}
/* The page sends each request twice. The second copy must not restart an
 * answer that is already running. */
PHONE_CODE
void phone_answer(struct usb_device *u, const struct timbre_runtime *r)
{
    struct reply *a=&phone_reply;
    a->wanted=false;
    if (usb_headset_waiting(u) && !u->mic.offer && !u->mic.declined) u->mic.offer=MIC_ASKED;
    if (!usb_active(u,MIC_IN) || (a->active && a->nonce==a->request && a->epoch==u->mic.epoch)) return;
    const struct timbre_editor *e=u->service.editor;
    uint8_t *q=a->record+REPLY_LIVE;
    (void)timbre_encode_banks(&u->service.session,r);
    settings_snapshot(a->record,&u->service.session,e,r,SETTINGS_LIVE);
    memset(q,0,REPLY_BYTES-REPLY_LIVE);
    q[0]=1;
    q[1]=e->loss ? *e->loss : 255;
    q[2]=e->mute && *e->mute;
    q[3]=e->high_range;
    q[4]=e->converter_running ? (e->live_high_range ? 2 : 1) : 0;
    q[5]=e->genre;
    q[6]=u->live.record.attenuation;
    q[7]=u->caps.mode==UAC2 ? 2 : 1;
    for (unsigned i=0;i<4;i++) q[8+i]=(uint8_t)(r->audio.rate>>(8*i));
    q[12]=(uint8_t)(e->converter_running ? 1+e->live_filter : 0);
    q[13]=(uint8_t)(e->converter_running ? 1+e->live_supply_ab : 0);
    q[14]=e->converter_options;
    q[15]=e->range_mask;
    q[16]=PHONE_FEATURES;
    const struct mic_source *m=&u->mic;
    q[17]=(uint8_t)(m->requested | m->sense.valid<<1 | m->sense.detected<<2 | m->sense.checking<<3 |
                    m->available<<4 | (m->declined==MIC_OFF_USB)<<5);
    q[18]=(uint8_t)(e->converter_running && (e->converter_options&16) ? 1+e->commanded_dre : 0);
    q[19]=timbre_changed(e,r);
    q[20]=VERSION_MAJOR;
    q[21]=VERSION_MINOR;
    q[22]=VERSION_PATCH;
    reply_start(a,a->request,u->mic.epoch);
}
void phone_listen(struct phone *p, struct usb_device *u, struct timbre_runtime *r, unsigned frames)
{
    struct timbre_service *s=&u->service;
    const struct timbre_audio *a=&r->audio;
    if (r->state!=STREAMING) {
        p->rate=0;
        return;
    }
    if (p->rate!=a->rate) {
        /* Checked once per rate. An unusable one stays closed. */
        p->open=link_open(&p->link,a->rate);
        p->rate=a->rate;
        p->have=0;
    }
    if (!p->open) return;
    if (frames>a->used) frames=a->used;
    unsigned head=a->head;
    while (frames) {
        unsigned run=TIMBRE_QUEUE-head<frames ? TIMBRE_QUEUE-head : frames;
        _Static_assert(sizeof(struct timbre_frame)==2*sizeof(int32_t),"interleaved stereo");
        unsigned n=link_feed(&p->link,&a->queue[head].left,run);
        if (n) {
            /* As in usb_report. A phone may never have sent a report. */
            s->capture=r->board.mic_bound && !u->hid_only && u->descriptors.config[4]==4 ? u : NULL;
            if (phone_command(p,s,r,p->link.data,n) && phone_reply.wanted) phone_answer(u,r);
        }
        frames-=run;
        head=0;
    }
}
