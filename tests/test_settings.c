// SPDX-License-Identifier: GPL-3.0-only
/* Settings records: round trips, limits, power loss and damage. The flash
 * is simulated and can stop after any number of bytes. */
#include "timbre/settings.h"
#include "timbre/service.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"settings %d: %s\n",__LINE__,#x); \
    exit(EXIT_FAILURE); } } while (0)

static struct timbre_profiles s;
static struct timbre_runtime r;

struct settings_flash {
    uint8_t bytes[2][SETTINGS_BYTES];
    unsigned budget, reads, fail_read;
    bool drop, owned[2];
};

static bool read_bank(void *ctx, unsigned bank, uint8_t *p)
{
    struct settings_flash *f=ctx;
    if (bank>1 || ++f->reads==f->fail_read) return false;
    memcpy(p,f->bytes[bank],SETTINGS_BYTES);
    return true;
}
static bool owned(void *ctx, unsigned bank)
{
    struct settings_flash *f=ctx;
    return bank<2 && f->owned[bank];
}
/* Only this dedicated synthetic reservation may acquire a blank unit.
 * Provenance lives outside the simulated erase range and survives cuts. */
static bool claim_blank(void *ctx, unsigned bank)
{
    struct settings_flash *f=ctx;
    if (bank>1) return false;
    for (unsigned i=0;i<SETTINGS_BYTES;++i)
        if (f->bytes[bank][i]!=255) return false;
    f->owned[bank]=true;
    return true;
}
static bool erase(void *ctx, unsigned bank)
{
    struct settings_flash *f=ctx;
    if (!owned(ctx,bank)) return false;
    for (unsigned i=0;i<SETTINGS_BYTES;++i) {
        if (!f->budget) return false;
        --f->budget;
        f->bytes[bank][i]=255;
    }
    return true;
}
static bool program(void *ctx, unsigned bank, unsigned off, const uint8_t *p, unsigned n)
{
    struct settings_flash *f=ctx;
    if (bank>1 || !f->owned[bank] || off>SETTINGS_BYTES || n>SETTINGS_BYTES-off) return false;
    for (unsigned i=0;i<n;++i) {
        if (!f->budget || (p[i]&f->bytes[bank][off+i])!=p[i]) return false;
        --f->budget;
        if (!f->drop) f->bytes[bank][off+i]=p[i];
    }
    return true;
}
static struct timbre_storage settings_fixture(struct settings_flash *f)
{
    memset(f,0,sizeof *f);
    memset(f->bytes,255,sizeof f->bytes);
    f->budget=UINT32_MAX;
    return (struct timbre_storage){f,read_bank,owned,claim_blank,erase,program};
}

static void storage(void)
{
    static struct settings_flash f;
    static struct timbre_storage io;
    static struct timbre_settings m={0,1,50,false};
    io=settings_fixture(&f);
    CHECK(settings_load(&io,&m,&s,&r)==SETTINGS_EMPTY);
    struct timbre_storage unreserved=io;
    unreserved.claim_blank=NULL;
    CHECK(settings_save(&unreserved,&m,&s,&r)==SETTINGS_INVALID && f.budget==UINT32_MAX);
    /* The simulated unit was never acquired, so its bytes are not ours. */
    for (unsigned k=0;k<2;++k) for (unsigned i=0;i<SETTINGS_BYTES;++i) {
        f.bytes[k][i]=0;
        CHECK(settings_load(&io,&m,&s,&r)==SETTINGS_INVALID);
        CHECK(settings_save(&io,&m,&s,&r)==SETTINGS_INVALID);
        CHECK(!f.owned[0] && !f.owned[1] && f.bytes[k][i]==0 && f.budget==UINT32_MAX);
        f.bytes[k][i]=255;
    }
    for (unsigned i=0;i<SETTINGS_BYTES*2;++i) {
        io=settings_fixture(&f);
        f.budget=i;
        struct timbre_settings first=m;
        CHECK(settings_save(&io,&first,&s,&r)==SETTINGS_IO);
        CHECK(settings_load(&io,&first,&s,&r)==SETTINGS_EMPTY);
        CHECK(!first.generation);
        struct settings_flash cut=f;
        for (unsigned j=0;j<SETTINGS_BYTES*2;++j) {
            f=cut;
            f.budget=j;
            CHECK(settings_save(&io,&first,&s,&r)==SETTINGS_IO);
            CHECK(settings_load(&io,&first,&s,&r)==SETTINGS_EMPTY);
            CHECK(!first.generation);
            /* Retry the newly reachable cases with partially erased
             * header or body. Other prefixes match a single torn save. */
            if ((i>SETTINGS_BYTES && j<SETTINGS_BYTES) || j==SETTINGS_BYTES*2-1) {
                struct timbre_settings retry=first;
                f.budget=UINT32_MAX;
                CHECK(settings_save(&io,&retry,&s,&r)==SETTINGS_OK);
                CHECK(settings_load(&io,&retry,&s,&r)==SETTINGS_OK && retry.generation==1);
            }
        }
    }
    io=settings_fixture(&f);
    m.brightness=42;
    CHECK(settings_save(&io,&m,&s,&r)==SETTINGS_OK && m.generation==1);
    m.slot=2;
    m.brightness=26;
    CHECK(settings_save(&io,&m,&s,&r)==SETTINGS_OK && m.generation==2);
    f.budget=0;
    CHECK(settings_save(&io,&m,&s,&r)==SETTINGS_OK && m.generation==2);
    f.budget=UINT32_MAX;
    m.brightness=27; /* subsequent fault injections require a real change */
    struct settings_flash previous=f;
    struct timbre_settings loaded={0};
    for (unsigned i=0;i<=SETTINGS_BYTES*2;++i) {
        f=previous;
        f.budget=i;
        struct timbre_settings pending={2,3,55,false};
        bool done=i==2*SETTINGS_BYTES;
        CHECK(settings_save(&io,&pending,&s,&r)==(done ? SETTINGS_OK : SETTINGS_IO));
        memset(&r.bank,0,sizeof r.bank);
        memset(s.stored,0,sizeof s.stored);
        CHECK(settings_load(&io,&loaded,&s,&r)==SETTINGS_OK);
        CHECK(loaded.generation==(done ? 3u : 2u) && loaded.slot==loaded.generation);
        CHECK(r.bank.user[0].profile.scene.width_high==165 && r.bank.user[1].profile.eq);
        CHECK(!r.bank.user[2].revision);
    }
    for (unsigned i=0;i<SETTINGS_BYTES;++i) {
        f=previous;
        f.bytes[1][i]^=1;
        CHECK(settings_load(&io,&loaded,&s,&r)==SETTINGS_OK && loaded.generation==1);
        f.bytes[0][i]^=1;
        CHECK(settings_load(&io,&loaded,&s,&r)==SETTINGS_INVALID);
    }
    for (unsigned i=1;i<=5;++i) {
        f=previous; f.reads=0; f.fail_read=i;
        CHECK(settings_save(&io,&m,&s,&r)==SETTINGS_IO && m.generation==2);
        CHECK(settings_load(&io,&loaded,&s,&r)==SETTINGS_OK);
        CHECK(loaded.generation==(i==5 ? 3u : 2u));
    }
    CHECK(settings_save(&io,&m,&s,&r)==SETTINGS_STALE);
    f=previous; f.drop=true;
    CHECK(settings_save(&io,&m,&s,&r)==SETTINGS_IO);
    r.state=STREAMING;
    CHECK(settings_load(&io,&m,&s,&r)==SETTINGS_INVALID);
    CHECK(settings_save(&io,&m,&s,&r)==SETTINGS_INVALID);
    r.state=IDLE;
    printf("PASS: %d paired first-save interruptions, %d journal boundaries, %d corruption positions and readback failures\n",
           4*SETTINGS_BYTES*SETTINGS_BYTES,2*SETTINGS_BYTES+1,SETTINGS_BYTES);
}

static void extended_preferences(void)
{
    struct settings_flash f;
    struct timbre_storage io=settings_fixture(&f);
    struct timbre_settings saved={0,2,17,false};
    uint8_t loss=21;
    bool mute=false;
    struct timbre_editor ed={.loss=&loss,.mute=&mute};
    timbre_editor_defaults(&ed);
    struct timbre_profiles session=s;
    session.editor=&ed;
    ed.class_ab=true;
    ed.dre=false;
    ed.steps=60;
    ed.bank[0]=(struct measured_choice){1,M_DRY,0,30,100,100,100};
    ed.bank[1]=(struct measured_choice){1,M_30,100,30,100,100,100};
    ed.bank[2]=(struct measured_choice){1,M_3D,100,30,100,100,100};
    CHECK(settings_save(&io,&saved,&session,&r)==SETTINGS_OK);
    struct settings_flash before=f;
    for (unsigned cut=0;cut<=2*SETTINGS_BYTES;++cut) {
        f=before;
        f.budget=cut;
        struct timbre_settings pending={1,3,75,false};
        ed.bank[1].mode=M_75;
        ed.balance=8;
        ed.filter=4;
        ed.dre=true;
        bool complete=cut==2*SETTINGS_BYTES;
        CHECK(settings_save(&io,&pending,&session,&r)==(complete ? SETTINGS_OK : SETTINGS_IO));
        loss=cut%2 ? 123 : 21;
        mute=false;
        timbre_editor_defaults(&ed);
        CHECK(settings_load(&io,&pending,&session,&r)==SETTINGS_OK);
        CHECK(mute && loss==(cut%2 ? 123 : 80) && ed.steps==60 && ed.class_ab);
        CHECK(ed.selected==(complete ? 3 : 2) && ed.brightness==(complete ? 75 : 17));
        CHECK(ed.balance==(complete ? 8 : 12) && ed.dre==complete);
        CHECK(ed.filter==(complete ? 4 : 0));
        CHECK(ed.bank[1].mode==(complete ? M_75 : M_30));
        CHECK(ed.bank[0].mode==M_DRY && ed.bank[2].mode==M_3D);
    }
    f=before;
    /* A filter alone advances the journal, repeating it does not. */
    CHECK(settings_load(&io,&saved,&session,&r)==SETTINGS_OK);
    CHECK(ed.filter==0 && !memcmp(f.bytes[0],"OMS2",4));
    for (unsigned i=1;i<=5;++i) {
        ed.filter=(uint8_t)(i%5);
        CHECK(settings_save(&io,&saved,&session,&r)==SETTINGS_OK && saved.generation==1+i);
        CHECK(!memcmp(f.bytes[i%2],ed.filter ? "OMS3" : "OMS2",4));
        f.budget=0;
        CHECK(settings_save(&io,&saved,&session,&r)==SETTINGS_OK && saved.generation==1+i);
        f.budget=UINT32_MAX;
        ed.filter=99;
        CHECK(settings_load(&io,&saved,&session,&r)==SETTINGS_OK && ed.filter==i%5);
    }
    before=f;
    ed.filter=5;
    CHECK(settings_save(&io,&saved,&session,&r)==SETTINGS_INVALID);
    CHECK(!memcmp(f.bytes,before.bytes,sizeof f.bytes));
    ed.filter=0;
    ed.bank[2].version=99;
    CHECK(settings_save(&io,&saved,&session,&r)==SETTINGS_INVALID);
    CHECK(!memcmp(f.bytes,before.bytes,sizeof f.bytes));
    puts("PASS: three listening slots, conservative gain and atomic preference restoration");
}

static uint8_t *seal(uint8_t *p)
{
    uint32_t x=UINT32_MAX;
    for (unsigned i=0;i<480;++i) {
        x^=p[i];
        for (unsigned k=0;k<8;++k) x=(x>>1)^((x&1) ? 0xedb88320u : 0);
    }
    for (unsigned i=0;i<4;++i) p[480+i]=(uint8_t)(~x>>(8*i));
    memcpy(p+484,"DONE",4);
    return p;
}

/* Settings beyond the first two record versions. */
static void full_record(void)
{
    static struct settings_flash f;
    struct timbre_storage io=settings_fixture(&f);
    struct timbre_settings saved={0,1,25,false};
    uint8_t loss=21, record[SETTINGS_BYTES], base[SETTINGS_BYTES];
    bool mute=false;
    static struct timbre_editor ed;
    ed=(struct timbre_editor){.loss=&loss,.mute=&mute,.range_mask=3};
    static struct timbre_profiles session;
    session=(struct timbre_profiles){.editor=&ed};
    static struct timbre_runtime run;
    run=(struct timbre_runtime){.state=IDLE};
    static const uint8_t strengths[]={0,20,40,60,80,100};
    for (unsigned i=0;i<4096;++i) {
        timbre_editor_defaults(&ed);
        ed.selected=(uint8_t)(1+i%3);
        ed.brightness=(uint8_t)(i%101);
        ed.high_range=i&1; ed.coax=i&2; ed.mic_off=i&4; ed.class_one=i&8;
        ed.genre=(uint8_t)(i>>4&7);
        ed.bypass=!ed.genre && (i&128);
        ed.mic_gain=(uint8_t)(i%17);
        for (unsigned k=0;k<3;++k) ed.strength[k]=strengths[(i/(1+5*k))%6];
        ed.filter=(uint8_t)(i%5); ed.dre=i&256; ed.class_ab=i&512;
        ed.steps=i&1024 ? 60 : 120; ed.balance=(uint8_t)(i%25);
        ed.local_keys=i&1; ed.speakers=(i&2)!=0; ed.width=(uint8_t)(i%201);
        ed.feed=(uint8_t)(i%4); ed.spatial=(uint8_t)(i/4%4); ed.reference=(uint8_t)(i%3);
        ed.names[i%3][0]='Q'; ed.listen[0].trim_tenths=(uint8_t)(i%121);
        ed.bank[1]=(struct measured_choice){1,M_30,100,(uint8_t)(i%121),100,60,40};
        ed.tuning[2][0]=100; ed.tuning[2][2]=50; ed.tuning[2][3]=(uint8_t)-20;
        ed.range_aligned=ed.high_range;
        ed.range_trim=(int16_t)(i%7 ? 0 : (int)(i%49)-24);
        ed.range_pivot=(uint8_t)(ed.range_trim ? i%255 : 0);
        struct timbre_editor want=ed;
        timbre_keep(&ed,&run);
        saved.slot=ed.selected; saved.brightness=ed.brightness;
        CHECK(settings_save(&io,&saved,&session,&run)==SETTINGS_OK);
        settings_snapshot(record,&session,&ed,&run,SETTINGS_FLASH);
        CHECK(settings_same(record,&session,&ed,&run,true));
        bool extra=ed.high_range || ed.coax || ed.mic_off || ed.class_one || ed.genre ||
                   ed.mic_gain || ed.range_trim || ed.strength[0] || ed.strength[1] || ed.strength[2];
        CHECK(record[3]==(extra ? '4' : ed.filter ? '3' : '2'));
        loss=(uint8_t)(i%2 ? 21 : 200); mute=false;
        timbre_editor_defaults(&ed);
        CHECK(settings_load(&io,&saved,&session,&run)==SETTINGS_OK && mute);
        /* High starts 6 dB lower, a quieter level is kept. */
        CHECK(loss==(i%2 ? 92+(want.range_trim<0 ? -want.range_trim : 0) : 200));
        want.refresh=true;
        CHECK(!memcmp(&ed,&want,sizeof ed));
        CHECK(!(i%2) || timbre_loss(&ed,loss)>=80);
    }
    /* Every setting counts as a change, and nothing else does. */
    CHECK(settings_find(&io,base)==SETTINGS_OK);
    static struct timbre_editor original;
    original=ed;
#define EDIT(change) do { ed=original; change; timbre_keep(&ed,&run); memcpy(record,base,sizeof record); \
        CHECK(!settings_same(record,&session,&ed,&run,true)); } while (0)
    ed.genre=0;
    EDIT(ed.selected=(uint8_t)(ed.selected%3+1)); EDIT(++ed.brightness); EDIT(ed.steps^=60^120);
    EDIT(ed.balance^=1); EDIT(ed.local_keys^=1); EDIT(ed.speakers^=1); EDIT(ed.width^=1);
    EDIT(ed.feed^=1); EDIT(ed.spatial^=1); EDIT(ed.bypass^=1); EDIT(ed.reference^=1);
    EDIT(ed.class_ab^=1); EDIT(ed.dre^=1); EDIT(ed.filter^=1); EDIT(ed.high_range^=1);
    EDIT(ed.range_trim^=1); EDIT(ed.range_trim=5; ed.range_pivot^=1);
    EDIT(ed.genre^=1); EDIT(ed.mic_gain^=1); EDIT(ed.mic_off^=1); EDIT(ed.class_one^=1); EDIT(ed.coax^=1);
    for (unsigned i=0;i<3;++i) {
        EDIT(ed.strength[i]=ed.strength[i] ? 0 : 20); EDIT(ed.names[i][0]^=1); EDIT(ed.listen[i].trim_tenths^=1);
        EDIT(ed.bank[i].version^=1); EDIT(ed.tuning[i][5]^=1);
        ++run.bank.user[i].revision;
        session.stored[i][6]^=1;
        EDIT((void)0);
        session.stored[i][6]^=1;
        --run.bank.user[i].revision;
    }
    ed=original; timbre_keep(&ed,&run); memcpy(record,base,sizeof record);
    loss=3; mute=!mute;
    CHECK(settings_same(record,&session,&ed,&run,false));
    /* An EQ edit and its reversal leave another revision behind. */
    run.bank.user[1].revision=7;
    CHECK(settings_save(&io,&saved,&session,&run)==SETTINGS_OK && settings_find(&io,record)==SETTINGS_OK);
    run.bank.user[1].revision=9;
    CHECK(!settings_same(record,&session,&ed,&run,false) && settings_same(record,&session,&ed,&run,true));
    CHECK(settings_same(record,&session,&ed,&run,false));
    uint32_t generation=saved.generation;
    f.budget=0;
    CHECK(settings_save(&io,&saved,&session,&run)==SETTINGS_OK && saved.generation==generation);
    f.budget=UINT32_MAX;
    /* A revision that no longer fits still marks the slot as set. */
    run.bank.user[0].revision=0xff000000u;
    ed.high_range=true;
    ed.range_trim=0;
    settings_snapshot(record,&session,&ed,&run,SETTINGS_FLASH);
    CHECK(record[12]==255 && record[13]==255 && record[14]==255 && !record[15]);
    CHECK(settings_record_valid(seal(record)));

    /* Each field outside its range, with a correct checksum. */
    timbre_editor_defaults(&ed);
    run=(struct timbre_runtime){.state=IDLE};
    memset(session.stored,0,sizeof session.stored);
    timbre_keep(&ed,&run);
    ed.high_range=true;
    settings_snapshot(base,&session,&ed,&run,SETTINGS_FLASH);
    CHECK(settings_record_valid(seal(base)));
    static const struct { uint16_t at; uint8_t value; } bad[]={
        {0,'X'},{3,'1'},{3,'2'},{3,'3'},{3,'5'},{8,0},{8,4},{9,101},{10,128},{11,17},
        {330,6},{330,7},{330,48},{331,2},{331,128},{332,0},{332,2},{333,90},{334,25},{335,2},{336,2},{337,201},
        {338,4},{339,4},{340,2},{341,3},{342,2},{343,2},{344,0},{344,'a'},{352,15},{353,20},{353,30},
        {354,121},{355,101},{355,10},{358,2},{479,5}};
    for (unsigned i=0;i<sizeof bad/sizeof *bad;++i) {
        memcpy(record,base,sizeof record);
        record[bad[i].at]=bad[i].value;
        if (settings_record_valid(seal(record))) fprintf(stderr,"field %u\n",bad[i].at);
        CHECK(!settings_record_valid(record));
    }
    /* A level correction that cannot be ours restores Low without one. */
    static const uint8_t trims[][3]={{25,0,4},{0xe7,0xff,4},{0,1,4},{12,0,255}};
    for (unsigned i=0;i<4;++i) {
        timbre_editor_defaults(&ed);
        io=settings_fixture(&f);
        f.owned[0]=f.owned[1]=true;
        memcpy(f.bytes[1],base,sizeof base);
        f.bytes[1][15]=trims[i][0]; f.bytes[1][121]=trims[i][1]; f.bytes[1][227]=trims[i][2];
        seal(f.bytes[1]);
        CHECK(settings_load(&io,&saved,&session,&run)==SETTINGS_OK);
        CHECK(!ed.high_range && !ed.range_aligned && !ed.range_trim && !ed.range_pivot);
    }
    timbre_editor_defaults(&ed);
    memcpy(record,base,sizeof record);
    record[10]=16; record[340]=1; /* genre with bypass */
    CHECK(!settings_record_valid(seal(record)));
    memset(record+4,0,4);
    record[340]=0;
    CHECK(!settings_record_valid(seal(record)));

    /* Older versions keep their values and get defaults for the rest. */
    timbre_editor_defaults(&ed);
    for (unsigned filter=0;filter<5;++filter) {
        io=settings_fixture(&f);
        f.owned[0]=f.owned[1]=true;
        ed.filter=(uint8_t)filter; ed.balance=9;
        ed.high_range=ed.mic_off=ed.class_one=ed.coax=false; ed.genre=ed.mic_gain=0;
        timbre_keep(&ed,&run);
        settings_snapshot(f.bytes[1],&session,&ed,&run,SETTINGS_FLASH);
        CHECK(f.bytes[1][3]==(filter ? '3' : '2'));
        seal(f.bytes[1]);
        ed.high_range=ed.mic_off=ed.class_one=ed.coax=true; ed.genre=3; ed.mic_gain=9;
        CHECK(settings_load(&io,&saved,&session,&run)==SETTINGS_OK && ed.filter==filter && ed.balance==9);
        CHECK(!ed.high_range && !ed.mic_off && !ed.class_one && !ed.coax && !ed.genre && !ed.mic_gain);
    }
    /* A later version is not understood, nor overwritten while avoidable. */
    f.bytes[1][3]='6';
    seal(f.bytes[1]);
    saved=(struct timbre_settings){0,1,25,false};
    CHECK(settings_load(&io,&saved,&session,&run)==SETTINGS_EMPTY);
    uint8_t later[SETTINGS_BYTES];
    memcpy(later,f.bytes[1],sizeof later);
    CHECK(settings_save(&io,&saved,&session,&run)==SETTINGS_OK);
    CHECK(!memcmp(later,f.bytes[1],sizeof later) && settings_find(&io,record)==SETTINGS_OK);
    memcpy(f.bytes[0],later,sizeof later);
    saved.generation=0;
    CHECK(settings_save(&io,&saved,&session,&run)==SETTINGS_INVALID && !memcmp(later,f.bytes[0],sizeof later));
    saved.replace=true;
    CHECK(settings_save(&io,&saved,&session,&run)==SETTINGS_OK && settings_find(&io,record)==SETTINGS_OK);
    puts("PASS: all settings round trip, 4096 combinations, field limits, older and later versions");
}

/* What plays and what is saved. Unsaved changes survive a power cycle, and
 * loading any profile drops them. */
static void playing(void)
{
    static struct settings_flash f;
    static struct timbre_editor ed;
    static struct timbre_profiles session;
    static struct timbre_runtime run;
    static const uint8_t eq[PROFILE_BYTES]={1,1,0xa8,0xfd,0,0,0,0,0xe8,3,0xe8,3,0x58,2};
    struct timbre_storage io=settings_fixture(&f);
    struct timbre_settings saved={0,1,25,false};
    uint8_t loss=100, record[SETTINGS_BYTES], before[SETTINGS_BYTES];
    bool mute=false;
    struct timbre_kept old, k;
    f.owned[0]=f.owned[1]=true;
    ed.loss=&loss; ed.mute=&mute; ed.selected=1; ed.brightness=25;
    session.editor=&ed;
    run.state=IDLE;
    timbre_editor_defaults(&ed);
    timbre_keep(&ed,&run);
#define SAVE() do { saved.slot=ed.selected; CHECK(timbre_encode_banks(&session,&run) && \
        settings_save(&io,&saved,&session,&run)==SETTINGS_OK && settings_find(&io,record)==SETTINGS_OK); } while (0)
#define POWER_CYCLE() do { memset(&timbre_saved,0xa5,sizeof timbre_saved); memset(&run.bank,0,sizeof run.bank); \
        timbre_editor_defaults(&ed); CHECK(settings_load(&io,&saved,&session,&run)==SETTINGS_OK); } while (0)
    CHECK(!timbre_changed(&ed,&run));
    SAVE();
    CHECK(record[3]=='2');
    timbre_profile_copy(&old,&ed,&run,1);
    for (unsigned mode=0;mode<3;++mode) {
        struct timbre_profile v;
        /* 0 an EQ, 1 a soundstage, 2 only a name. */
        if (mode==0) CHECK(timbre_decode(&v,eq) && timbre_commit(&run.bank,1,run.bank.user[0].revision,&v));
        if (mode==1) ed.bank[0]=(struct measured_choice){1,M_EXPANSIVE,60,5,100,100,100};
        if (mode==2) memcpy(ed.names[0],"NEW\0\0\0\0",8);
        CHECK(timbre_changed(&ed,&run));
        SAVE();
        CHECK(record[3]=='5' && settings_record_valid(record));
        /* Writing the same thing again uses no flash. */
        unsigned generation=saved.generation;
        SAVE();
        CHECK(saved.generation==generation && settings_same(record,&session,&ed,&run,true));
        timbre_profile_copy(&k,&ed,&run,1);
        POWER_CYCLE();
        struct timbre_kept again;
        timbre_profile_copy(&again,&ed,&run,1);
        CHECK(!memcmp(&k,&again,sizeof k) && !memcmp(&old,&timbre_saved,sizeof old) && timbre_changed(&ed,&run));
        /* An updater gets the saved profile, the page what plays. */
        CHECK(timbre_encode_banks(&session,&run));
        settings_snapshot(before,&session,&ed,&run,SETTINGS_SAVED);
        CHECK(before[3]=='2' && !before[16] && settings_record_valid(seal(before)));
        settings_snapshot(before,&session,&ed,&run,SETTINGS_LIVE);
        CHECK(before[3]=='2' && settings_record_valid(seal(before)));
        /* Every damaged byte is noticed even with a good checksum of the rest. */
        for (unsigned i=0;i<SETTINGS_BYTES;++i) {
            record[i]^=1;
            CHECK(!settings_record_valid(record));
            record[i]^=1;
        }
        /* Loading the same profile goes back to the saved one. */
        ed.refresh=false;
        CHECK(timbre_load(&ed,&run,1) && ed.refresh && !timbre_changed(&ed,&run));
        timbre_profile_copy(&again,&ed,&run,1);
        CHECK(!memcmp(&old,&again,sizeof old));
        SAVE();
        CHECK(record[3]=='2');
    }
    /* Save as another profile. It keeps its own name and plays on. The one
     * it came from is as it was. */
    struct timbre_profile v;
    CHECK(timbre_decode(&v,eq) && timbre_commit(&run.bank,1,run.bank.user[0].revision,&v));
    ed.bank[0]=(struct measured_choice){1,M_30,100,8,100,100,100};
    memcpy(ed.names[2],"THIRD\0\0",8);
    CHECK(timbre_store(&ed,&run,3) && ed.selected==3 && ed.refresh && !timbre_changed(&ed,&run));
    CHECK(!memcmp(ed.names[2],"THIRD\0\0",8) && ed.bank[2].mode==M_30 && run.bank.user[2].profile.count==1);
    timbre_profile_copy(&k,&ed,&run,1);
    CHECK(!memcmp(&k,&old,sizeof k));
    SAVE();
    CHECK(record[3]=='2' && record[8]==3);
    /* Changes to another profile are not what plays. */
    ed.bank[1]=(struct measured_choice){1,M_3D,100,0,100,100,100};
    CHECK(!timbre_changed(&ed,&run));
    /* Leaving a changed profile for another one drops the changes. */
    ed.bank[2].mode=M_15;
    ed.bypass=1;
    CHECK(timbre_changed(&ed,&run) && timbre_load(&ed,&run,2) && ed.selected==2 && !ed.bypass);
    CHECK(ed.bank[2].mode==M_30 && !timbre_changed(&ed,&run) && timbre_load(&ed,&run,3));
    /* Save over the playing profile. */
    ed.bank[2].mode=M_15;
    CHECK(timbre_store(&ed,&run,3) && !timbre_changed(&ed,&run) && timbre_load(&ed,&run,3) && ed.bank[2].mode==M_15);
    /* A custom scene leaves no room for both, so the saved profile stays. */
    uint8_t wire[PROFILE_BYTES];
    CHECK(timbre_encode(&run.bank.user[0].profile,wire));
    wire[6]=1;
    memcpy(wire+68,&timbre_presets[3],34);
    CHECK(timbre_decode(&v,wire) && timbre_commit(&run.bank,1,run.bank.user[0].revision,&v));
    ed.bank[2].mode=M_3D;
    SAVE();
    CHECK(record[3]=='2' && settings_same(record,&session,&ed,&run,true));
    POWER_CYCLE();
    CHECK(ed.selected==3 && ed.bank[2].mode==M_15 && !timbre_changed(&ed,&run));
    CHECK(run.bank.user[0].profile.scene.enabled);
    puts("PASS: what plays, load, save, unsaved changes over a power cycle");
#undef SAVE
#undef POWER_CYCLE
}

int main(void)
{
    r.state=IDLE;
    /* USER1 plays a custom scene, USER2 has the EQ on, USER3 is unset. */
    s.stored[0][6]=1;
    memcpy(s.stored[0]+68,&timbre_presets[3],34);
    s.stored[1][0]=s.stored[1][1]=1;
    s.stored[1][8]=20;
    s.stored[1][10]=100;
    for (unsigned i=0;i<2;++i) {
        CHECK(timbre_decode(&r.bank.user[i].profile,s.stored[i]));
        r.bank.user[i].revision=1;
    }
    storage();
    extended_preferences();
    full_record();
    playing();
    return 0;
}
