// SPDX-License-Identifier: GPL-3.0-only
/* Settings in two flash banks. One cold read before USB starts, then a save
 * only while nothing else runs. No ROM operation
 * is available before an authorized board owner supplies its binding. */
#include "first.h"
#include "journal.h"
#include <string.h>

#ifdef __riscv
#define JOURNAL_CODE __attribute__((noinline,section(".text.converter_setup")))
#else
#define JOURNAL_CODE
#endif
enum { RESTARTS=0x54a30000 };

/* The reader is gone and both converters are off or held in reset. */
JOURNAL_CODE
static bool quiet(const struct spv_target *t)
{
    const struct application *a=&t->usb.app;
    const struct spv_pair *p=t->pair;
    return t->initialized && !t->download && !t->draining_download && !t->switching &&
        !t->exit_step && !t->exit_failed && !t->recovery && t->ring &&
        t->ring->digital.dma==DMA_FREE && !t->ring->disable_requested &&
        p && !p->active && !p->pending && !p->fault && !p->high_pads && !p->released &&
        (p->phase==PAIR_OFF || spv_retired(t)) &&
        !a->epoch && !a->owned && !a->draining && !a->usb.live.alt && !a->usb.suspended &&
        !a->health.reason && !a->runtime.mic && a->runtime.state==IDLE &&
        (t->usb.gpio_owned ? spv_controls_low(&t->io) : spv_boot_controls(&t->io));
}

JOURNAL_CODE
static bool enter(struct spv_journal *j)
{
    if (j->busy) return false;
    j->busy=true;
    if (j->binding.acquire(j->binding.policy.context)) return true;
    j->busy=false;
    return false;
}
JOURNAL_CODE
static void leave(struct spv_journal *j)
{
    j->binding.release(j->binding.policy.context);
    j->busy=false;
}

JOURNAL_CODE
const uint8_t *spv_journal_load(struct spv_journal *j, const struct spv_journal_binding *b, bool ready,
                                bool skip)
{
    if (!j || j->binding.acquire || !b || !b->acquire || !b->release || !b->policy.idle ||
        !b->policy.direct_read || b->policy.layout_version!=1 || b->policy.owned_mask!=3 ||
        b->mode<JOURNAL_READS || b->mode>JOURNAL_AUTOMATIC) return NULL;
    j->binding=*b;
    if (b->restarts) {
        uint32_t word=*b->restarts;
        if ((word&0xffff0000u)==RESTARTS && (word&0xffffu)<=255) j->faults=(uint8_t)word;
        *b->restarts=0;
    }
    /* Two faults in a row after restoring settings. Try without them. */
    j->skipped=skip || j->faults>=2;
    j->found=SETTINGS_EMPTY;
    if (j->skipped) return NULL;
    j->found=SETTINGS_IO;
    if (ready && enter(j)) {
        j->found=spv_profile_find(&j->rom,&j->binding.policy,j->record);
        leave(j);
    }
    return j->found==SETTINGS_OK ? j->record : NULL;
}

/* An upload in progress keeps the session. Otherwise lend it the editor. */
JOURNAL_CODE
static bool same(struct spv_journal *j, bool banks)
{
    struct application *a=&j->target->usb.app;
    struct timbre_service *s=&a->usb.service;
    if (!j->known) return false;
    if (banks && !timbre_encode_banks(&s->session,&a->runtime)) return false;
    return settings_same(j->record,&s->session,s->editor,&a->runtime,banks);
}

JOURNAL_CODE
static void update(void *context)
{
    struct spv_journal *j=context;
    struct timbre_journal *c=&j->control;
    struct application *a=&j->target->usb.app;
    bool closed=j->binding.mode==JOURNAL_READS || (j->binding.mode==JOURNAL_ONE_SAVE && j->saved);
    if (closed) c->request=false;
    if (same(j,a->runtime.state==IDLE && !a->usb.service.session.pages)) {
        c->request=false;
        c->state=JOURNAL_SAVED;
        c->reason=closed ? JOURNAL_READ_ONLY : JOURNAL_NONE;
    } else if (c->request) {
        c->state=JOURNAL_PENDING;
        c->reason=JOURNAL_WAITING;
    } else if (j->failed) {
        c->state=JOURNAL_FAILED;
        c->reason=closed ? JOURNAL_READ_ONLY : JOURNAL_FLASH;
    } else if (closed) {
        c->state=JOURNAL_HELD;
        c->reason=JOURNAL_READ_ONLY;
    } else if (j->skipped || j->found!=SETTINGS_OK) {
        c->state=JOURNAL_HELD;
        c->reason=j->skipped ? JOURNAL_SKIPPED : j->found==SETTINGS_IO ? JOURNAL_FLASH : JOURNAL_FOREIGN;
    } else {
        c->state=j->binding.mode==JOURNAL_AUTOMATIC ? JOURNAL_PENDING : JOURNAL_HELD;
        c->reason=JOURNAL_WAITING;
    }
}

/* Remember what is now in effect as the content of flash. */
JOURNAL_CODE
static bool remember(struct spv_journal *j)
{
    struct application *a=&j->target->usb.app;
    struct timbre_service *s=&a->usb.service;
    if (!timbre_encode_banks(&s->session,&a->runtime)) return false;
    settings_snapshot(j->record,&s->session,s->editor,&a->runtime,SETTINGS_FLASH);
    j->settings.slot=s->editor->selected;
    j->settings.brightness=s->editor->brightness;
    return true;
}

JOURNAL_CODE
bool spv_journal_attach(struct spv_target *t, struct spv_journal *j)
{
    if (!t || !j || j->attached || !j->binding.acquire) return false;
    struct timbre_service *s=&t->usb.app.usb.service;
    struct timbre_editor *e=s->editor;
    if (!e || s->read_only || s->journal || s->session.next || e->storage || e->settings) return false;
    j->target=t;
    if (j->found==SETTINGS_OK)
        for (unsigned i=0;i<4;++i) j->settings.generation|=(uint32_t)j->record[4+i]<<(8*i);
    /* Blank banks. What runs now is what the next power-up gives. */
    if (j->found==SETTINGS_EMPTY && !j->skipped) j->found=SETTINGS_OK;
    j->known=remember(j) && j->found==SETTINGS_OK && !j->skipped;
    j->control=(struct timbre_journal){.owner=j,.head=&j->settings,.update=update};
    s->journal=&j->control;
    t->journal=j;
    j->attached=true;
    update(j);
    return true;
}

JOURNAL_CODE
static void save(struct spv_journal *j, uint32_t ms)
{
    struct application *a=&j->target->usb.app;
    struct timbre_profiles *s=&a->usb.service.session;
    struct timbre_editor *lent=s->editor;
    struct timbre_settings next=j->settings;
    next.slot=a->usb.service.editor->selected;
    next.brightness=a->usb.service.editor->brightness;
    next.replace=j->control.request;
    if (!timbre_encode_banks(s,&a->runtime) || !enter(j)) return;
    s->editor=a->usb.service.editor;
    enum settings_result result=spv_profile_run(&j->rom,&j->binding.policy,true,&next,s,&a->runtime);
    s->editor=lent;
    leave(j);
    /* Never repeat a failed save by itself. The other bank is intact. */
    j->control.request=j->timing=false;
    j->saved=true;
    j->saved_ms=ms;
    j->failed=result!=SETTINGS_OK || !remember(j);
    if (!j->failed) {
        j->settings.generation=next.generation;
        j->known=true;
        j->skipped=false;
        j->found=SETTINGS_OK;
    } else if (result==SETTINGS_INVALID || result==SETTINGS_STALE)
        j->found=SETTINGS_INVALID;
    update(j);
}

JOURNAL_CODE
bool spv_journal_service(struct spv_target *t, uint32_t ms)
{
    struct spv_journal *j=t->journal;
    t->journal_ms=ms;
    if (!spv_idle(t)) {
        j->timing=false;
        return false;
    }
    update(j);
    struct timbre_journal *c=&j->control;
    if (c->state!=JOURNAL_PENDING) {
        j->timing=false;
        return false;
    }
    if (!c->request) {
        uint32_t hash=settings_hash(&t->usb.app.usb.service.session,t->usb.app.usb.service.editor,
                                    &t->usb.app.runtime);
        if (!j->timing || hash!=j->hash) {
            j->timing=true;
            j->hash=hash;
            j->since=ms;
        }
        if (ms-j->since<JOURNAL_QUIET_MS || (j->saved && ms-j->saved_ms<JOURNAL_GAP_MS)) return false;
    }
    if (t->ring->digital.dma==DMA_ACTIVE) return true;
    if (quiet(t)) save(j,ms);
    return false;
}

JOURNAL_CODE
void spv_journal_restarting(struct spv_journal *j)
{
    /* A fault long after power-up says nothing about the settings. */
    if (j && j->binding.restarts)
        *j->binding.restarts=RESTARTS|(j->target->fault_ms<60000 && j->faults<255 ? j->faults+1u : 1u);
}
