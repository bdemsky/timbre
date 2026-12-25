// SPDX-License-Identifier: GPL-3.0-only
/* Calls to the processor's mask ROM for the two settings sectors. */
#include "profile_rom.h"
#include <stddef.h>
#include <string.h>

_Static_assert(_Alignof(struct spv_profile_session) >= 16 &&
               offsetof(struct spv_profile_session, store.page) % 16 == 0 &&
               offsetof(struct spv_profile_session, store.verify) % 16 == 0 &&
               offsetof(struct spv_profile_session, raw) % 16 == 0,
               "ROM page and result addresses require 16-byte alignment");

extern bool spv_profile_read(unsigned offset, uint8_t *page, uint32_t raw[3]);
extern bool spv_profile_mutate(unsigned bank, unsigned step, const uint8_t *page,
                               uint32_t raw[3]);

/* The full build keeps both routines beside the clock code, copied to local
 * memory at 4096 on startup. Run that copy, never the one in flash. */
extern const uint8_t spv_island[];
#define LOCAL_COPY(f) ((__typeof__(&f))(4096u+((uintptr_t)&f-(uintptr_t)spv_island)))

static bool idle(void *context)
{
    struct spv_profile_session *s=context;
    const struct spv_profile_policy *p=s->policy;
    return s->active && p && p->direct_read && p->layout_version==1 &&
           p->owned_mask==3 && p->idle && p->idle(p->context);
}

static uint32_t stamp(void)
{
    uint32_t now=0;
#ifdef __riscv
    __asm__ volatile("csrr %0, mcycle" : "=r"(now) :: "memory");
#endif
    return now;
}

static bool transaction(void *context, enum bank_operation op, unsigned address,
                        uint8_t *page, unsigned length)
{
    struct spv_profile_session *s=context;
    if (!idle(s) || address<0x36000 || address>=0x38000 ||
        (page && page!=s->store.page && page!=s->store.verify)) return false;
    const struct spv_profile_policy *p=s->policy;
    if (s->saving && (!p->mutation_qualified || !p->preserve_on_update ||
                      !p->seal_qualified)) return false;
    s->last=op;
    /* For the report only. Never carry over a prior result. */
    memset(s->raw,0xff,sizeof s->raw);
    bool returned;
    uint32_t start=stamp();
    if (op==BANK_READ) {
        if (!page || length!=256 || address%256) return false;
        returned=LOCAL_COPY(spv_profile_read)(address,page,s->raw);
    } else {
        if (!s->saving) return false;
        unsigned offset=address%4096, step;
        if (op==BANK_ERASE && !page && !offset && length==4096) step=0;
        else if (op==BANK_PROGRAM && page==s->store.page) {
            if (!offset && length==256) step=1;
            else if (offset==256 && length==228) step=2;
            else if (offset==484 && length==4) step=3;
            else return false;
        } else return false;
        /* The journal requests an erase unit. ROM receives the proposed
         * replacement length of 488, never an inferred 4096-byte range. */
        returned=LOCAL_COPY(spv_profile_mutate)((address-0x36000)/4096,step,s->store.page,
                                    s->raw);
    }
    uint32_t cycles=stamp()-start;
    if (cycles>s->cycles[op]) s->cycles[op]=cycles;
    memcpy(s->seen[op],s->raw,sizeof s->raw);
    if (!returned || !idle(s)) return false;
    ++s->completed;
    return true;
}

static void open(struct spv_profile_session *s, const struct spv_profile_policy *p, bool save)
{
    s->active=true;
    s->saving=save;
    s->completed=0;
    memset(s->raw,0xff,sizeof s->raw);
    s->policy=p;
    s->store.port=(struct bank_port){s,transaction,idle,p->layout_version,p->owned_mask,
                                     p->preserve_on_update,p->seal_qualified};
}
static void close(struct spv_profile_session *s)
{
    s->store.port=(struct bank_port){0};
    s->policy=NULL;
    s->saving=false;
    s->active=false;
}

enum settings_result spv_profile_find(struct spv_profile_session *s,
    const struct spv_profile_policy *p, uint8_t record[SETTINGS_BYTES])
{
    if (!s || !p || !record || s->active || s->store.busy) return SETTINGS_INVALID;
    open(s,p,false);
    enum settings_result result=spv_store_find(&s->store,record);
    close(s);
    return result;
}

enum settings_result spv_profile_run(struct spv_profile_session *s,
    const struct spv_profile_policy *p, bool save, struct timbre_settings *settings,
    struct timbre_profiles *profiles, struct timbre_runtime *runtime)
{
    if (!s || !p || s->active || s->store.busy || !settings || !runtime || !profiles)
        return SETTINGS_INVALID;
    if (save && (!p->mutation_qualified || !p->seal_qualified || !p->preserve_on_update))
        return SETTINGS_INVALID;
    open(s,p,save);
    enum settings_result result=spv_store(&s->store,save,settings,profiles,runtime);
    close(s);
    return result;
}
