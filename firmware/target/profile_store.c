// SPDX-License-Identifier: GPL-3.0-only
/* Write contract exercised only through an injected port.
 * No raw offset, operation selector or bank selection is exposed via OMEL. */
#include "profile_store.h"
#include "timbre/runtime.h"
#include <string.h>
enum { BASE_A=0x36000, SECTOR=4096, PAGE=256, SEAL=484 };
enum { SCAN, ERASED, BLANK, BODY_SENT, BODY_CHECKED, SEALED, VERIFIED };
_Static_assert(BASE_A+2*SECTOR==0x38000 && SETTINGS_BYTES==SEAL+4,"profile partition");

static bool owned(void *ctx,unsigned bank)
{
    struct profile_store *s=ctx;
    return s->busy && bank<2 && s->port.layout_version==1 && s->port.owned_mask==3;
}

static bool transfer(struct profile_store *s,enum bank_operation op,unsigned bank,
                     unsigned offset,uint8_t *buffer,unsigned n)
{
    if (!owned(s,bank) || !n || n>SECTOR || offset>SECTOR-n ||
        !s->port.idle(s->port.context)) return false;
    if (op==BANK_ERASE) {
        if (offset || n!=SECTOR || buffer) return false;
    } else if (!buffer || n>PAGE-offset%PAGE) return false;
    return s->port.transaction(s->port.context,op,BASE_A+bank*SECTOR+offset,buffer,n);
}

/* While scanning, a page that never reads the same twice or bytes behind the
 * record spoil only this unit. The peer stays usable and a later save may
 * erase the sector. During a save the same findings end the attempt. */
static bool read_bank(void *ctx,unsigned bank,uint8_t out[SETTINGS_BYTES])
{
    struct profile_store *s=ctx;
    bool scan=s->phase==SCAN, bad=false, blank=true;
    if (!scan && bank!=s->target) return false;
    for (unsigned at=0;at<SECTOR;at+=PAGE) {
        bool differ=true;
        for (unsigned tries=0;tries<3 && differ;++tries) {
            memset(s->page,0xa5,PAGE);
            memset(s->verify,0x5a,PAGE);
            if (!transfer(s,BANK_READ,bank,at,s->page,PAGE) ||
                !transfer(s,BANK_READ,bank,at,s->verify,PAGE)) return false;
            differ=memcmp(s->page,s->verify,PAGE)!=0;
        }
        bad=bad || differ;
        for (unsigned i=0;i<PAGE;++i) {
            unsigned index=at+i;
            if (index<SETTINGS_BYTES) out[index]=s->page[i];
            if (s->page[i]==255) continue;
            blank=false;
            bad=bad || index>=SETTINGS_BYTES;
        }
        if (!scan && (bad || (s->phase==ERASED && !blank))) return false;
    }
    if (scan) {
        /* Neither blank nor a record. */
        if (bad) memset(out,0,SETTINGS_BYTES);
        if (bad || (!blank && !settings_record_valid(out))) s->damaged|=(uint8_t)(1u<<bank);
    } else if (s->phase==ERASED) s->phase=BLANK;
    else if (s->phase==BODY_SENT) s->phase=BODY_CHECKED;
    else if (s->phase==SEALED) s->phase=VERIFIED;
    else return false;
    return true;
}

static bool erase_bank(void *ctx,unsigned bank)
{
    struct profile_store *s=ctx;
    if (s->phase!=SCAN || !transfer(s,BANK_ERASE,bank,0,NULL,SECTOR)) return false;
    s->target=bank;
    s->phase=ERASED;
    return true;
}

static bool write_bank(void *ctx,unsigned bank,unsigned offset,const uint8_t *src,unsigned n)
{
    struct profile_store *s=ctx;
    bool seal=offset==SEAL && n==4 && s->phase==BODY_CHECKED;
    if (bank!=s->target || (!seal && (offset || n!=SEAL || s->phase!=BLANK))) return false;
    while (n) {
        unsigned chunk=PAGE-offset%PAGE;
        if (chunk>n) chunk=n;
        memcpy(s->page,src,chunk);
        if (!transfer(s,BANK_PROGRAM,bank,offset,s->page,chunk)) return false;
        offset+=chunk;
        src+=chunk;
        n-=chunk;
    }
    s->phase=seal ? SEALED : BODY_SENT;
    return true;
}

static bool begin(struct profile_store *s)
{
    if (!s || s->busy || !s->port.transaction || !s->port.idle) return false;
    s->busy=true;
    s->phase=SCAN;
    s->damaged=0;
    return true;
}

enum settings_result spv_store_find(struct profile_store *s,uint8_t record[SETTINGS_BYTES])
{
    if (!begin(s)) return SETTINGS_INVALID;
    const struct timbre_storage io={s,read_bank,owned,NULL,NULL,NULL};
    enum settings_result result=settings_find(&io,record);
    s->busy=false;
    return result;
}

enum settings_result spv_store(struct profile_store *s,bool save,struct timbre_settings *settings,
                               struct timbre_profiles *profiles,struct timbre_runtime *runtime)
{
    if (!profiles || !runtime || runtime->state!=IDLE || profiles->pages ||
        (save && (!s || !s->port.preserve_on_update || !s->port.seal_qualified)) || !begin(s))
        return SETTINGS_INVALID;
    const struct timbre_storage io={s,read_bank,owned,NULL,erase_bank,write_bank};
    enum settings_result result=save ? settings_save(&io,settings,profiles,runtime)
                                     : settings_load(&io,settings,profiles,runtime);
    s->busy=false;
    return result;
}
