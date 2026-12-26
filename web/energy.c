// SPDX-License-Identifier: GPL-3.0-only
#include "energy.h"
#include "timbre/service.h"
#include <string.h>

static uint8_t input[ENERGY_CHUNK];
static struct timbre_runtime runtime;
static double sum;
static bool ready;
_Static_assert(ENERGY_CHUNK>=SETTINGS_BYTES && ENERGY_CHUNK/4<=TIMBRE_QUEUE,
               "analysis buffer must fit both record and queue");

uint8_t *energy_input(void) { return input; }

static bool read_bank(void *context, unsigned bank, uint8_t *out)
{
    (void)context;
    if (bank) memset(out,255,SETTINGS_BYTES);
    else memcpy(out,input,SETTINGS_BYTES);
    return bank<2;
}

static bool owned(void *context, unsigned bank)
{
    (void)context;
    return bank==0;
}

/* Analyze the selected slot from the same validated record used at boot.
 * Leave room for the boost of the EQ, as at normal volumes.
 * Classic trim is applied by the caller. Measured trim precedes the limiter. */
int energy_begin(void)
{
    ready=false;
    sum=0;
    struct timbre_runtime *r=&runtime;
    memset(r,0,sizeof *r);
    r->state=IDLE;
    struct timbre_storage io={.read=read_bank,.owned=owned};
    struct timbre_settings settings={0};
    struct timbre_editor e={0};
    struct timbre_profiles profiles={.editor=&e};
    if (settings_load(&io,&settings,&profiles,r)!=SETTINGS_OK) return 1;
    unsigned i=settings.slot-1u;
    e.selected=settings.slot;
    struct timbre_profile active=r->bank.user[i].profile;
    timbre_effective(&e,settings.slot,&active);
    struct timbre_audio *a=&r->audio;
    if (!timbre_audio_open(a,48000,16,&active) || !timbre_volume(a,TIMBRE_MOST_BOOST,false))
        return 2;
    struct measured_choice c=e.bank[i];
    struct measured *m=&a->space.path[0].binaural;
    if (c.mode) {
        a->space.measured=true;
        measured_open(m,48000,c,e.speakers!=0,e.balance);
        if (!m->rate || m->mode!=c.mode) return 3;
        m->width=e.width;
        m->feed=e.feed;
        m->depth=e.listen[i].depth;
        m->room=e.listen[i].room;
        if (c.mode==M_LAB24 && !personal_prepare(m,e.tuning[i])) return 4;
    }
    ready=true;
    return 0;
}

int energy_push(unsigned bytes)
{
    struct timbre_audio *a=&runtime.audio;
    bool valid=ready && bytes && bytes<=sizeof input && !(bytes%4);
    ready=false;
    if (!valid || !timbre_enqueue(a,input,bytes)) return 5;
    while (a->used) {
        struct timbre_frame f=timbre_render(a);
        sum+=(double)f.left*f.left+(double)f.right*f.right;
    }
    if (a->fault || a->clipped || (a->space.measured && a->space.path[0].binaural.attacks))
        return 6;
    ready=true;
    return 0;
}

double energy_total(void) { return ready ? sum : 0; }
