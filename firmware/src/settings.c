// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/settings.h"
#include "timbre/service.h"
#include <string.h>

enum { BODY=12+TIMBRE_SLOTS*(4+PROFILE_BYTES), PREFS=332, SLOT=45, CRC_OFFSET=480, SEAL=484 };
_Static_assert(BODY+2==PREFS && PREFS+12+TIMBRE_SLOTS*SLOT+1==CRC_OFFSET && SEAL+4==SETTINGS_BYTES,"settings size");

static uint32_t get(const uint8_t *b)
{
    uint32_t x=0;
    for (unsigned i=0;i<4;++i) x|=(uint32_t)b[i]<<(8*i);
    return x;
}
static void put(uint8_t *b, uint32_t x)
{
    for (unsigned i=0;i<4;++i) b[i]=(uint8_t)(x>>(8*i));
}
static uint32_t crc(const uint8_t *p)
{
    uint32_t x=UINT32_MAX;
    for (unsigned i=0;i<CRC_OFFSET;++i) {
        x^=p[i];
        for (unsigned bit=0;bit<8;++bit)
            x=(x>>1)^((x&1u) ? UINT32_C(0xedb88320) : 0u);
    }
    return ~x;
}

/* OMS2 is the base layout. OMS3 adds a requested nondefault filter in byte
 * 479, never as evidence of applied hardware state. OMS4 adds bytes 10, 11,
 * 330 and 331, zero in both older versions. The writer uses the lowest
 * version that holds every setting, so each content has one encoding.
 *   10  bit 0 High range, 1 S/PDIF, 2 microphone off, 3 Class 1, 4-6 genre
 *   11  microphone attenuation, 0 to 16
 *   330 three remembered strengths in 20% steps, 3 bits each
 *   15, 121, 227  range correction, see range_pack
 * The last three are the top bytes of the slot revisions in older versions.
 * A revision only orders edits, so version 4 keeps 24 bits of it.
 * Personal coefficients use the OMEL little-endian wire representation.
 * Never persist a pointer, live volume, mute state, DSP delay line, meter
 * or transaction token. */
_Static_assert(sizeof(struct measured_choice)==7 && sizeof(struct timbre_listen)==6,
               "preference byte fields");
static void pack(uint8_t *p, const struct timbre_editor *e)
{
    if (!e) return;
    const uint8_t global[12]={KEMAR_VERSION,e->steps,e->balance,e->local_keys,e->speakers,
        e->width,e->feed,e->spatial,e->bypass,e->reference,e->class_ab,e->dre};
    memcpy(p,global,sizeof global);
    p[CRC_OFFSET-PREFS-1]=e->filter;
    for (unsigned i=0;i<TIMBRE_SLOTS;++i) {
        uint8_t *q=p+12+i*SLOT;
        memcpy(q,e->names[i],8);
        memcpy(q+8,e->listen+i,6);
        memcpy(q+14,e->bank+i,7);
        memcpy(q+21,e->tuning[i],24);
    }
}

static void pack_extras(uint8_t *p, const struct timbre_editor *e)
{
    if (!e) return;
    unsigned strengths=0;
    for (unsigned i=0;i<TIMBRE_SLOTS;++i) strengths|=(e->strength[i]/20u)<<(3*i);
    p[10]=(uint8_t)((e->high_range ? 1u : 0u) | (e->coax ? 2u : 0u) | (e->mic_off ? 4u : 0u) |
                    (e->class_one ? 8u : 0u) | (unsigned)e->genre<<4);
    p[11]=e->mic_gain;
    p[BODY]=(uint8_t)strengths;
    p[BODY+1]=(uint8_t)(strengths>>8);
}
/* The level correction left after a change between Low and High: range_trim
 * as two bytes, low first, then range_pivot. */
static const uint16_t range_at[3]={15,15+4+PROFILE_BYTES,15+2*(4+PROFILE_BYTES)};
static void range_pack(uint8_t out[3], const struct timbre_editor *e)
{
    memset(out,0,3);
    if (!e || !e->range_trim) return;
    out[0]=(uint8_t)e->range_trim;
    out[1]=(uint8_t)((uint16_t)e->range_trim>>8);
    out[2]=e->range_pivot;
}
/* A correction this firmware could not have made restores Low, the quieter
 * range, without one. */
static void range_unpack(struct timbre_editor *e, const uint8_t in[3])
{
    int trim=(int)((in[0]|(unsigned)in[1]<<8)^0x8000u)-0x8000;
    if (trim<-24 || trim>24 || in[2]>254) {
        e->high_range=false;
        trim=0;
    }
    e->range_trim=(int16_t)trim;
    e->range_pivot=trim ? in[2] : 0;
    e->range_seen=e->range_from=e->range_presses=0;
    e->range_held=0;
    e->range_aligned=e->high_range;
}
static void range_read(uint8_t out[3], const uint8_t *p)
{
    for (unsigned i=0;i<3;++i) out[i]=p[3]=='4' ? p[range_at[i]] : 0;
}
static uint32_t revision(const uint8_t *p, unsigned slot)
{
    uint32_t n=get(p+12+slot*(4+PROFILE_BYTES));
    return p[3]=='4' ? n&0xffffffu : n;
}
/* After the header. A capped revision still marks the slot as set. */
static void put_revision(uint8_t *p, unsigned slot, uint32_t n)
{
    uint8_t *q=p+12+slot*(4+PROFILE_BYTES), top=q[3];
    if (p[3]=='4' && n>0xffffffu) n=0xffffffu;
    put(q,n);
    if (p[3]=='4') q[3]=top;
}
static bool extras(const uint8_t *p)
{
    return p[10] || p[11] || p[BODY] || p[BODY+1];
}
static unsigned strength(const uint8_t *p, unsigned slot)
{
    return ((p[BODY] | (unsigned)p[BODY+1]<<8)>>(3*slot))&7u;
}
/* Same limits as the commands that set these values. */
static bool extras_valid(const uint8_t *p)
{
    if (!extras(p)) return true;
    for (unsigned i=0;i<TIMBRE_SLOTS;++i) if (strength(p,i)>5) return false;
    /* A genre replaces the active EQ, so it excludes bypass. */
    return !(p[10]&128) && p[11]<=16 && !(p[BODY+1]>>1) && p[PREFS] &&
           !(p[10]>>4 && p[PREFS+8]);
}

static bool preferences_valid(const uint8_t *p)
{
    if (!p[0]) {
        for (unsigned i=1;i<CRC_OFFSET-PREFS;++i) if (p[i]) return false;
        return true;
    }
    if (p[0]!=KEMAR_VERSION || (p[1]!=60 && p[1]!=120) || p[2]>24 ||
        p[3]>1 || p[4]>1 || p[5]>200 || p[6]>3 || p[7]>3 || p[8]>1 ||
        p[9]>2 || p[10]>1 || p[11]>1 || p[CRC_OFFSET-PREFS-1]>4) return false;
    for (unsigned i=0;i<TIMBRE_SLOTS;++i) {
        const uint8_t *q=p+12+i*SLOT;
        if (!q[0]) return false;
        for (unsigned j=0;j<8;++j)
            if (q[j] && ((j && !q[j-1]) || q[j]<32 || q[j]>126 ||
                         (q[j]>='a' && q[j]<='z'))) return false;
        unsigned mode=q[8], strength=q[9];
        if (mode>14 || (mode==4 && i!=2) || strength>100 || strength%20 ||
            ((mode<=1)!=(strength==0)) || (mode>=12 && strength!=100) || q[10]>120)
            return false;
        for (unsigned j=11;j<14;++j) if (q[j]>100 || q[j]%20) return false;
        struct measured_choice m;
        memcpy(&m,q+14,sizeof m);
        if (m.version) {
            if (!measured_valid(m) || (m.mode==M_EXPANSIVE && i!=2)) return false;
        } else {
            for (unsigned j=15;j<21;++j) if (q[j]) return false;
        }
        if (!personal_valid(q+21)) return false;
    }
    return true;
}

static void unpack(struct timbre_editor *e, const uint8_t *record)
{
    if (!e) return;
    timbre_editor_defaults(e);
    e->selected=record[8];
    e->brightness=record[9];
    e->filter=record[CRC_OFFSET-1];
    const uint8_t *p=record+PREFS;
    if (p[0]) {
        e->steps=p[1]; e->balance=p[2]; e->local_keys=p[3]; e->speakers=p[4];
        e->width=p[5]; e->feed=p[6]; e->spatial=p[7]; e->bypass=p[8];
        e->reference=p[9]; e->class_ab=p[10]!=0; e->dre=p[11]!=0;
        for (unsigned i=0;i<TIMBRE_SLOTS;++i) {
            const uint8_t *q=p+12+i*SLOT;
            memcpy(e->names[i],q,8);
            memcpy(e->listen+i,q+8,6);
            memcpy(e->bank+i,q+14,7);
            memcpy(e->tuning[i],q+21,24);
            e->strength[i]=(uint8_t)(20*strength(record,i));
        }
    }
    e->high_range=(record[10]&1)!=0;
    e->coax=(record[10]&2)!=0;
    e->mic_off=(record[10]&4)!=0;
    e->class_one=(record[10]&8)!=0;
    e->genre=(uint8_t)(record[10]>>4);
    e->mic_gain=record[11];
    uint8_t range[3];
    range_read(range,record);
    range_unpack(e,range);
    e->refresh=true;
    if (e->mute) *e->mute=true;
    if (e->loss && *e->loss<timbre_start_loss(e)) *e->loss=timbre_start_loss(e);
}

static bool sealed(const uint8_t *p)
{
    return !memcmp(p,"OMS",3) && get(p+CRC_OFFSET)==crc(p) && !memcmp(p+SEAL,"DONE",4);
}
static uint8_t version(const uint8_t *p, const uint8_t range[3])
{
    return extras(p) || range[0] || range[1] || range[2] ? '4' : p[CRC_OFFSET-1] ? '3' : '2';
}

bool settings_record_valid(const uint8_t *p)
{
    uint8_t range[3];
    if (!p) return false;
    range_read(range,p);
    if (p[3]!=version(p,range) || !get(p+4) || !p[8] || p[8]>TIMBRE_SLOTS || p[9]>100 ||
        !extras_valid(p) || !preferences_valid(p+PREFS) || !sealed(p)) return false;
    for (unsigned i=0;i<TIMBRE_SLOTS;++i) {
        const uint8_t *q=p+12+i*(4+PROFILE_BYTES);
        struct timbre_profile profile;
        if (!timbre_decode(&profile,q+4)) return false;
        if (!revision(p,i))
            for (unsigned k=0;k<PROFILE_BYTES;++k)
                if (q[k+4]) return false;
    }
    return true;
}

static bool erased(const uint8_t *p)
{
    for (unsigned i=0;i<SETTINGS_BYTES;++i) if (p[i]!=255) return false;
    return true;
}

/* Copy the record to restore and name the unit that the next save replaces.
 * That is never the only valid one. An interrupted save leaves its unit
 * without a seal, and the next save repairs it. A sealed record that this
 * version cannot read is kept while another unit can be written. */
static enum settings_result newest(const struct timbre_storage *io, uint8_t *p, unsigned *target)
{
    uint8_t other[SETTINGS_BYTES];
    *target=0;
    if (!io || !io->read || !io->read(io->context,0,p) || !io->read(io->context,1,other))
        return SETTINGS_IO;
    bool a=settings_record_valid(p), b=settings_record_valid(other);
    bool blank=erased(p), blank_other=erased(other);
    /* A reserved physical tail has no backend. Even a syntactically
     * correct record cannot establish that we own its erase unit. */
    if (io->owned && ((!blank && !io->owned(io->context,0)) ||
                      (!blank_other && !io->owned(io->context,1)))) return SETTINGS_INVALID;
    if (a && b && get(p+4)==get(other+4)) return SETTINGS_INVALID;
    if (a || b) {
        bool second=!a || (b && get(other+4)>get(p+4));
        *target=second ? 0 : 1;
        if (second) memcpy(p,other,SETTINGS_BYTES);
        return SETTINGS_OK;
    }
    /* Nothing valid. Retry in the torn unit, so that repeated power loss
     * during the first save cannot spoil both. */
    bool torn=!blank && !sealed(p), torn_other=!blank_other && !sealed(other);
    if ((torn && torn_other) || (sealed(p) && sealed(other))) return SETTINGS_INVALID;
    *target=torn_other || (!torn && !blank);
    return SETTINGS_EMPTY;
}

enum settings_result settings_find(const struct timbre_storage *io, uint8_t record[SETTINGS_BYTES])
{
    unsigned target;
    return newest(io,record,&target);
}

enum settings_result settings_load(const struct timbre_storage *io, struct timbre_settings *settings,
                                   struct timbre_profiles *s, struct timbre_runtime *r)
{
    if (!settings || !s || !r || r->state!=IDLE || s->pages) return SETTINGS_INVALID;
    unsigned target;
    uint8_t p[SETTINGS_BYTES];
    enum settings_result status=newest(io,p,&target);
    if (status!=SETTINGS_OK) return status;
    /* newest validated all entries in this immutable RAM snapshot. */
    for (unsigned i=0;i<TIMBRE_SLOTS;++i) {
        const uint8_t *q=p+12+i*(4+PROFILE_BYTES);
        memcpy(s->stored[i],q+4,PROFILE_BYTES);
        r->bank.user[i].revision=revision(p,i);
        (void)timbre_decode(&r->bank.user[i].profile,q+4);
    }
    unpack(s->editor,p);
    *settings=(struct timbre_settings){get(p+4),p[8],p[9],false};
    return SETTINGS_OK;
}

/* Bound the largest static stack frame even without a storage backend. */
static __attribute__((noinline)) enum settings_result commit_record(
    const struct timbre_storage *io, unsigned bank, const uint8_t *p)
{
    uint8_t check[SETTINGS_BYTES];
    if (!io->owned(io->context,bank) &&
        (!io->claim_blank || !io->claim_blank(io->context,bank) ||
         !io->owned(io->context,bank))) return SETTINGS_INVALID;
    if (!io->erase(io->context,bank) || !io->read(io->context,bank,check)) return SETTINGS_IO;
    for (unsigned i=0;i<sizeof check;++i) if (check[i]!=255) return SETTINGS_IO;
    if (!io->write(io->context,bank,0,p,SEAL) || !io->read(io->context,bank,check) ||
        memcmp(p,check,SEAL) || get(check+SEAL)!=UINT32_MAX ||
        !io->write(io->context,bank,SEAL,p+SEAL,4) || !io->read(io->context,bank,check) ||
        memcmp(p,check,SETTINGS_BYTES)) return SETTINGS_IO;
    return SETTINGS_OK;
}

/* Everything outside the three EQ banks. Revisions are not content. */
static bool same_preferences(const uint8_t *p, const struct timbre_settings *settings,
                             const struct timbre_editor *e)
{
    uint8_t range[3], old[3];
    range_read(old,p);
    range_pack(range,e);
    if (memcmp(range,old,3)) return false;
    uint8_t head[BODY+2]={0}, prefs[CRC_OFFSET-PREFS]={0};
    pack_extras(head,e);
    pack(prefs,e);
    return settings->slot==p[8] && settings->brightness==p[9] &&
           !memcmp(head+10,p+10,2) && !memcmp(head+BODY,p+BODY,2) &&
           !memcmp(p+PREFS,prefs,sizeof prefs);
}

static bool same_banks(const uint8_t *p, const struct timbre_profiles *s,
                       const struct timbre_runtime *r)
{
    for (unsigned i=0;i<TIMBRE_SLOTS;++i) {
        const uint8_t *q=p+12+i*(4+PROFILE_BYTES);
        if (!revision(p,i)!=!r->bank.user[i].revision || memcmp(q+4,s->stored[i],PROFILE_BYTES))
            return false;
    }
    return true;
}

static void pack_body(uint8_t *p,const struct timbre_settings *settings,
                      const struct timbre_profiles *s,const struct timbre_editor *e,const struct timbre_runtime *r)
{
    memset(p,0,SETTINGS_BYTES);
    put(p+4,settings->generation);
    p[8]=settings->slot;
    p[9]=settings->brightness;
    for (unsigned i=0;i<TIMBRE_SLOTS;++i) {
        uint8_t *q=p+12+i*(4+PROFILE_BYTES);
        memcpy(q+4,s->stored[i],PROFILE_BYTES);
    }
    pack(p+PREFS,e);
    pack_extras(p,e);
    uint8_t range[3]={0};
    if (e) range_pack(range,e);
    memcpy(p,"OMS",3);
    p[3]=version(p,range);
    if (p[3]=='4') for (unsigned i=0;i<3;++i) p[range_at[i]]=range[i];
    for (unsigned i=0;i<TIMBRE_SLOTS;++i) put_revision(p,i,r->bank.user[i].revision);
}

void settings_snapshot(uint8_t record[SETTINGS_BYTES], const struct timbre_profiles *s,
                       const struct timbre_editor *e, const struct timbre_runtime *r)
{
    const struct timbre_settings now={1,e->selected,e->brightness,false};
    pack_body(record,&now,s,e,r);
}

__attribute__((noinline))
bool settings_page(struct timbre_profiles *s, const struct timbre_runtime *r, unsigned page, uint8_t out[34])
{
    uint8_t p[SETTINGS_BYTES];
    if (!s->editor || page>=SETTINGS_PAGES || !timbre_encode_banks(s,r)) return false;
    settings_snapshot(p,s,s->editor,r);
    put(p+SEAL-4,crc(p));
    memcpy(p+SEAL,"DONE",4);
    unsigned at=34*page, n=SETTINGS_BYTES-at;
    memset(out,0,34);
    memcpy(out,p+at,n<34 ? n : 34);
    return settings_record_valid(p);
}

uint32_t settings_hash(const struct timbre_profiles *s, const struct timbre_editor *e,
                       const struct timbre_runtime *r)
{
    uint8_t p[SETTINGS_BYTES];
    settings_snapshot(p,s,e,r);
    return crc(p);
}

bool settings_same(uint8_t *record, const struct timbre_profiles *s, const struct timbre_editor *e,
                   const struct timbre_runtime *r, bool banks)
{
    const struct timbre_settings now={0,e->selected,e->brightness,false};
    if (!same_preferences(record,&now,e)) return false;
    bool edited=false;
    for (unsigned i=0;i<TIMBRE_SLOTS;++i)
        edited=edited || revision(record,i)!=r->bank.user[i].revision;
    if (!edited) return true;
    if (!banks || !same_banks(record,s,r)) return false;
    /* Changed and changed back. Remember that these were compared. */
    for (unsigned i=0;i<TIMBRE_SLOTS;++i)
        put_revision(record,i,r->bank.user[i].revision);
    return true;
}

enum settings_result settings_save(const struct timbre_storage *io, struct timbre_settings *settings,
                                   const struct timbre_profiles *s, const struct timbre_runtime *r)
{
    if (!io || !io->owned || !io->erase || !io->write || !settings || !s || !r ||
        r->state!=IDLE || s->pages || settings->generation==UINT32_MAX) return SETTINGS_INVALID;
    unsigned target;
    uint8_t p[SETTINGS_BYTES];
    enum settings_result status=newest(io,p,&target);
    bool replace=settings->replace && status==SETTINGS_INVALID;
    if (status!=SETTINGS_OK && status!=SETTINGS_EMPTY && !replace) return status;
    uint32_t found=status==SETTINGS_OK ? get(p+4) : 0;
    if (!settings->replace && settings->generation!=found) return SETTINGS_STALE;
    if (status==SETTINGS_OK && same_preferences(p,settings,s->editor) && same_banks(p,s,r))
        return SETTINGS_OK;
    /* Two records claiming one generation. Exceed both. */
    if (replace && settings_record_valid(p)) found=get(p+4);
    if (found==UINT32_MAX) return SETTINGS_INVALID;
    struct timbre_settings next=*settings;
    next.generation=found+1;
    pack_body(p,&next,s,s->editor,r);
    put(p+CRC_OFFSET,crc(p));
    memcpy(p+SEAL,"DONE",4);
    if (!settings_record_valid(p)) return SETTINGS_INVALID;
    enum settings_result saved=commit_record(io,target,p);
    if (saved!=SETTINGS_OK) return saved;
    settings->generation=next.generation;
    settings->replace=false;
    return SETTINGS_OK;
}
