// SPDX-License-Identifier: GPL-3.0-only
/* Without arguments, direct command checks. With RATE, s16le mono on stdin
 * plays through the runtime queue and the resulting settings are printed.
 * With "record RATE", they are written as the record that Read returns. */
#include "timbre/phone.h"
#include "timbre/profiles.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"phone line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
static struct timbre_runtime r;
static struct usb_device usb;
#define s usb.service
static struct timbre_editor e;
static struct phone p;
static uint8_t loss;
static bool mute;
static void open(unsigned rate)
{
    static const struct timbre_board board={.qualified=true,.channels_known=true,.first_is_left=true,.manufacturer="T",.product="P"};
    memset(&r,0,sizeof r); memset(&usb,0,sizeof usb); memset(&e,0,sizeof e); memset(&p,0,sizeof p);
    loss=31; mute=false;
    CHECK(timbre_connect(&r,TIMBRE_NORMAL,&board,UAC2));
    e.loss=&loss; e.mute=&mute;
    timbre_editor_defaults(&e);
    timbre_keep(&e,&r);
    s.editor=&e;
    usb.runtime=&r;
    e.range_mask=3;
    r.state=STREAMING; r.slot=1;
    r.audio.rate=rate; r.audio.bytes=2;
}
static bool say(unsigned n, const uint8_t *q)
{
    struct phone was=p;
    e.refresh=false;
    bool ok=phone_command(&p,&s,&r,q,n);
    CHECK(ok ? p.accepted==was.accepted+1 : p.refused==was.refused+1);
    CHECK(loss==31 && !mute);
    return ok;
}
#define SAY(...) say(sizeof (uint8_t[]){__VA_ARGS__},(const uint8_t[]){__VA_ARGS__})
/* The complete state as a startup record, with the checksum and seal that
 * the answer adds. The settings code then checks every field. */
static const uint8_t *record(void)
{
    static uint8_t q[SETTINGS_BYTES];
    settings_snapshot(q,&s.session,&e,&r,SETTINGS_LIVE);
    uint32_t x=UINT32_MAX;
    for (unsigned i=0;i<480;i++) {
        x^=q[i];
        for (unsigned k=0;k<8;k++) x=(x>>1)^(x&1 ? 0xedb88320u : 0);
    }
    for (unsigned i=0;i<4;i++) q[480+i]=(uint8_t)(~x>>(8*i));
    memcpy(q+484,"DONE",4);
    return q;
}
/* A refused command must leave every setting alone. */
static bool refuse(unsigned n, const uint8_t *q)
{
    uint8_t before[SETTINGS_BYTES];
    memcpy(before,record(),sizeof before);
    unsigned genre=e.genre, high=e.high_range;
    return !say(n,q) && !e.refresh && !memcmp(before,record(),sizeof before) && genre==e.genre && high==e.high_range;
}
#define REFUSE(...) refuse(sizeof (uint8_t[]){__VA_ARGS__},(const uint8_t[]){__VA_ARGS__})
static void edits(void)
{
    open(48000);
    /* Renderer: all modes with their own rules. */
    for (unsigned mode=0;mode<=M_VIRTUAL;mode++) for (uint8_t slot=1;slot<=3;slot++) {
        uint8_t strength=mode<=M_DRY ? 0 : mode>=M_STUDIO && mode<M_LAB1 ? 60 : 100;
        const uint8_t q[]={0xa1,6,21,slot,1,(uint8_t)mode,strength,30,90,80,70};
        CHECK(say(sizeof q,q) && !memcmp(&e.bank[slot-1],q+4,7) && say(sizeof q,q) && !e.refresh);
    }
    CHECK(REFUSE(0xa1,6,21,1,1,M_VIRTUAL+1,100,0,100,100,100) && REFUSE(0xa1,6,21,1,1,M_3D,50,0,100,100,100));
    CHECK(REFUSE(0xa1,6,21,1,1,M_3D,100,121,100,100,100) && REFUSE(0xa1,6,21,1,1,M_3D,100,0,101,100,100));
    CHECK(REFUSE(0xa1,6,21,4,1,M_3D,100,0,100,100,100));
    CHECK(REFUSE(0xa1,6,21,1,1,M_3D,100,0,100,100) && REFUSE(0xa1,6,21,1,1,M_3D,100,0,100,100,100,0));
    /* Older listening mode. */
    CHECK(SAY(0xa1,6,19,2,5,60,12,80,20,40) && e.listen[1].mode==5 && e.listen[1].room==40);
    CHECK(REFUSE(0xa1,6,19,2,15,60,0,100,0,0) && REFUSE(0xa1,6,19,2,5,60,0,90,0,0));
    /* Names, also shorter than the field. */
    CHECK(SAY(0xa1,6,15,3,'L','A','T','E') && !memcmp(e.names[2],"LATE\0\0\0\0",8));
    CHECK(REFUSE(0xa1,6,15,3,'l') && REFUSE(0xa1,6,15,3) && REFUSE(0xa1,6,15,3,'1','2','3','4','5','6','7','8','9'));
    /* Personal EQ. Missing bands are off. */
    CHECK(SAY(0xa1,6,23,1,0xe8,3,10,0xec) && e.tuning[0][0]==0xe8 && e.tuning[0][3]==0xec && !e.tuning[0][4]);
    CHECK(REFUSE(0xa1,6,23,1,0xe8,3,10) && REFUSE(0xa1,6,23,1,1,0,10,0) && REFUSE(0xa1,6,23,1,0xe8,3,10,121));
    CHECK(SAY(0xa1,6,23,1) && !e.tuning[0][0]);
    /* Shared settings, one or several at a time. */
    CHECK(SAY(0xa1,6,16,1,2,0,9) && e.balance==9 && SAY(0xa1,6,16,1,0xff,1,60,15,1,0,120,2,3,1,2));
    CHECK(e.steps==60 && e.balance==15 && e.local_keys && !e.speakers && e.width==120 && e.feed==2 && e.spatial==3 && e.bypass && e.reference==2);
    CHECK(SAY(0xa1,6,16,1,0,2,7) && e.genre==7 && !e.bypass && SAY(0xa1,6,16,1,0,2,0) && !e.genre);
    CHECK(REFUSE(0xa1,6,16,1,0,2,8) && REFUSE(0xa1,6,16,1,2,0,25) && REFUSE(0xa1,6,16,1,1,0,61) && REFUSE(0xa1,6,16,1,16,0,201));
    CHECK(REFUSE(0xa1,6,16,2,2,0,9) && REFUSE(0xa1,6,16,1,2,0) && REFUSE(0xa1,6,16,1,2,0,9,0) && REFUSE(0xa1,6,16,1,0,0) && REFUSE(0xa1,6,16,1,0,4,1));
    /* Device preferences. Volume and mute are not on offer. */
    e.converter_options=56;
    CHECK(SAY(0xa1,6,14,1,28,100,1,0) && e.brightness==100 && e.class_ab && !e.dre);
    CHECK(SAY(0xa1,6,14,1,32,4) && e.filter==4 && REFUSE(0xa1,6,14,1,32,5));
    CHECK(SAY(0xa1,6,14,1,64,1) && e.high_range && SAY(0xa1,6,14,1,64,0) && !e.high_range && REFUSE(0xa1,6,14,1,64,2));
    e.range_mask=1;
    CHECK(REFUSE(0xa1,6,14,1,64,1));
    e.range_mask=3;
    CHECK(REFUSE(0xa1,6,14,1,1,10) && REFUSE(0xa1,6,14,1,2,1) && REFUSE(0xa1,6,14,1,2,0) && REFUSE(0xa1,6,14,1,5,10,100));
    CHECK(REFUSE(0xa1,6,14,2,4,100) && REFUSE(0xa1,6,14,1,4,101) && REFUSE(0xa1,6,14,1,4) && REFUSE(0xa1,6,14,1,68,100,1));
    /* No other USB operation passes, whatever its length. */
    for (unsigned op=0;op<256;op++) if (op!=14 && op!=15 && op!=16 && op!=19 && op!=21 && op!=23)
        for (unsigned n=4;n<=32;n++) {
            uint8_t q[32]={0xa1,6,(uint8_t)op,1,'D','E','F','A','U','L','T','S'};
            CHECK(!say(n,q) && !e.refresh);
        }
    CHECK(settings_record_valid(record()));
    /* EQ of one slot off and on, and a stored EQ that is too loud to turn on. */
    CHECK(SAY(0xa1,4,1,1,0x81,0,0,0xe8,3,0xe8,3,0x58,2) && !r.bank.user[0].profile.eq && r.bank.user[0].profile.count==1);
    CHECK(REFUSE(0xa1,7,1,1) && REFUSE(0xa1,7,1,2) && REFUSE(0xa1,7,4,0) && REFUSE(0xa1,7,0,2) && REFUSE(0xa1,4,1,1,0x8b,0,0));
    CHECK(SAY(0xa1,4,1,2,1,0xa8,0xfd,0xe8,3,0xe8,3,0x58,2) && r.bank.user[0].profile.eq);
    CHECK(SAY(0xa1,7,1,0) && !r.bank.user[0].profile.eq && r.bank.user[0].profile.count==1 && SAY(0xa1,7,1,1) && r.bank.user[0].profile.eq);
}
static unsigned tagged(uint8_t *q, unsigned slot, unsigned part, const uint8_t *all, unsigned size, unsigned n)
{
    uint16_t c=link_crc(all,size,(uint8_t)slot);
    q[0]=0xa1; q[1]=8; q[2]=(uint8_t)(slot|part<<4); q[3]=(uint8_t)(c>>8); q[4]=(uint8_t)c;
    memcpy(q+5,all+(part ? PHONE_SCENE_PART : 0),n);
    return n+5;
}
static void scenes(void)
{
    enum { ALL=3+SCENE_BYTES, REST=ALL-PHONE_SCENE_PART };
    open(48000);
    uint8_t a[ALL]={2,0xe8,3}, b[ALL]={TIMBRE_KEEP_STEREO}, one[32], two[32], other[32];
    memcpy(a+3,&timbre_presets[4],SCENE_BYTES);
    memcpy(b+3,&timbre_presets[6],SCENE_BYTES);
    CHECK(SAY(0xa1,4,1,1,1,0xa8,0xfd,0xe8,3,0xe8,3,0x58,2));
    const struct timbre_profile *v=&r.bank.user[0].profile;
    unsigned n1=tagged(one,1,0,a,ALL,PHONE_SCENE_PART), n2=tagged(two,1,1,a,ALL,REST);
    CHECK(n1==32 && say(n1,one) && !v->scene.enabled && !e.refresh && say(n2,two) && e.refresh);
    CHECK(!memcmp(&v->scene,a+3,SCENE_BYTES) && v->spatial && v->crossfeed==.1f && v->eq && v->count==1);
    uint32_t rev=r.bank.user[0].revision;
    CHECK(say(n2,two) && say(n1,one) && !e.refresh && r.bank.user[0].revision==rev); /* replay, reversed */
    /* Halves of different scenes never combine. The older stereo stays. */
    n1=tagged(other,1,0,b,ALL,PHONE_SCENE_PART);
    CHECK(say(n1,other) && say(n2,two) && r.bank.user[0].revision==rev && say(n1,other));
    n2=tagged(two,1,1,b,ALL,REST);
    CHECK(say(n2,two) && !memcmp(&v->scene,b+3,SCENE_BYTES) && v->spatial && v->crossfeed==.1f);
    rev=r.bank.user[0].revision;
    /* An EQ part in between starts over, and the other way round. */
    CHECK(say(32,one) && SAY(0xa1,4,1,9,10,0,0,100,0,0xe8,3,0,0,101,0,0xe8,3,0,0,102,0,0xe8,3,0,0));
    (void)tagged(two,1,1,a,ALL,REST);
    CHECK(say(REST+5,two) && r.bank.user[0].revision==rev);
    /* Damage that kept a valid frame still fails the check of the whole. */
    one[20]^=1;
    CHECK(say(32,one)==false && r.bank.user[0].revision==rev);
    CHECK(say(REST+4,two)==false && say(31,one)==false);
    one[2]=0; CHECK(!say(32,one)); one[2]=4; CHECK(!say(32,one)); one[2]=0x21; CHECK(!say(32,one));
    /* A correct checksum does not excuse a bad scene. */
    a[3+8]=31;
    (void)tagged(one,1,0,a,ALL,PHONE_SCENE_PART); (void)tagged(two,1,1,a,ALL,REST);
    CHECK(say(32,one) && !say(REST+5,two) && r.bank.user[0].revision==rev);
    /* Three bytes clear it. */
    const uint8_t none[3]={0};
    n1=tagged(one,1,0,none,3,3);
    CHECK(say(n1,one) && !v->scene.enabled && !v->spatial && v->crossfeed==0 && v->eq);
    CHECK(settings_record_valid(record()));
}
static void reset(void)
{
    static struct timbre_editor fresh;
    uint8_t l=loss; bool m=mute;
    open(48000);
    fresh.loss=&l; fresh.mute=&m;
    timbre_editor_defaults(&fresh);
    e.converter_options=56;
    e.converter_running=e.live_high_range=true;
    CHECK(SAY(0xa1,6,16,1,0xff,1,60,15,1,0,120,2,3,1,2) && SAY(0xa1,6,14,1,64,1) && SAY(0xa1,6,14,1,32,2) && SAY(0xa1,6,14,1,28,0,1,0));
    CHECK(SAY(0xa1,1,3) && SAY(0xa1,6,16,1,0,2,4) && SAY(0xa1,6,21,2,1,11,60,30,90,80,70) && SAY(0xa1,6,15,2,'X'));
    CHECK(SAY(0xa1,6,19,1,5,60,12,80,20,40) && SAY(0xa1,6,23,1,0xe8,3,10,0xec) && SAY(0xa1,4,2,9,1,0xa8,0xfd,0xe8,3,0xe8,3,0x58,2));
    CHECK(REFUSE(0xa1,9,'R','E','S','E','x') && REFUSE(0xa1,9,'R','E','S','E','T',0));
    const uint8_t *const old=e.loss;
    CHECK(SAY(0xa1,9,'R','E','S','E','T') && e.refresh && !e.high_range && !e.genre && e.loss==old);
    CHECK(e.converter_running && e.live_high_range && e.range_mask==3 && e.converter_options==56);
    uint8_t is[SETTINGS_BYTES], want[SETTINGS_BYTES];
    memcpy(is,record(),sizeof is);
    settings_snapshot(want,&s.session,&fresh,&r,SETTINGS_LIVE);
    CHECK(!memcmp(is,want,480) && settings_record_valid(is));
    for (unsigned k=0;k<3;k++) CHECK(!r.bank.user[k].profile.eq && !r.bank.user[k].profile.count);
    CHECK(SAY(0xa1,9,'R','E','S','E','T') && !e.refresh && !memcmp(is,record(),sizeof is));
}
static void headset(void)
{
    struct mic_source *m=&usb.mic;
    open(48000);
    CHECK(REFUSE(0xa1,10,1,3) && REFUSE(0xa1,10,0,1)); /* no headset */
    usb.connected=true;
    CHECK(REFUSE(0xa1,10,1,3));
    s.capture=&usb; /* phone_listen does this */
    m->available=m->requested=m->automatic=m->sense.valid=m->sense.detected=true;
    CHECK(SAY(0xa1,10,1,3) && usb.live.record.attenuation==3 && REFUSE(0xa1,10,1,17) && REFUSE(0xa1,10,2,1) && REFUSE(0xa1,10,0,2) && REFUSE(0xa1,10,0));
    uint32_t epoch=m->epoch;
    CHECK(SAY(0xa1,10,1,3) && m->epoch==epoch);
    /* Off by sound may be undone by sound. Off over USB may not. */
    CHECK(SAY(0xa1,10,0,0) && !m->requested && m->declined==MIC_OFF_SOUND && SAY(0xa1,10,0,1) && m->requested && !m->declined);
    CHECK(usb_capture_change(&usb,false,0,MIC_OFF_USB) && REFUSE(0xa1,10,0,1) && !m->requested);
    CHECK(SAY(0xa1,10,0,0) && m->declined==MIC_OFF_USB && REFUSE(0xa1,10,0,1) && usb_capture_change(&usb,false,1,MIC_OFF_USB) && m->requested);
}
static void direct(void)
{
    edits(); scenes(); reset(); headset();
    open(48000);
    CHECK(SAY(0xa1,1,2) && e.selected==2 && e.refresh);
    CHECK(!SAY(0xa1,1,0) && !SAY(0xa1,1,4) && !SAY(0xa1,1) && !SAY(0xa1,1,1,0) && !SAY(0xa0,1,1) && e.selected==2);
    /* Save what plays, then load it again without the later change. */
    CHECK(SAY(0xa1,6,21,2,1,M_30,100,0,100,100,100) && SAY(0xa1,11,2) && !timbre_changed(&e,&r) && SAY(0xa1,11,2));
    CHECK(SAY(0xa1,6,21,2,1,M_15,100,0,100,100,100) && timbre_changed(&e,&r) && SAY(0xa1,1,2) && e.bank[1].mode==M_30 && e.refresh);
    /* Slot 0 is whichever profile plays. */
    CHECK(SAY(0xa1,1,2) && SAY(0xa1,6,21,0,1,M_30,100,0,100,100,100) && e.bank[1].mode==M_30);
    CHECK(SAY(0xa1,4,0,9,1,0x18,0xfc,100,0,0xe8,3,200,0) && r.bank.user[1].profile.count==1 && !r.bank.user[0].profile.count);
    CHECK(SAY(0xa1,7,0,0) && !r.bank.user[1].profile.eq && SAY(0xa1,3,0,0) && e.bank[1].mode==M_DRY && SAY(0xa1,1,2) && e.bank[1].mode==M_30);
    CHECK(SAY(0xa1,11,1) && e.selected==1 && e.bank[0].mode==M_30 && REFUSE(0xa1,11,0) && REFUSE(0xa1,11,4) && REFUSE(0xa1,11));
    memset(e.bank,0,sizeof e.bank);
    timbre_keep(&e,&r);
    CHECK(SAY(0xa1,1,2));
    CHECK(SAY(0xa1,2,0) && e.bypass && e.refresh && SAY(0xa1,2,0) && !e.refresh);
    CHECK(SAY(0xa1,2,1) && !e.bypass && e.refresh && !SAY(0xa1,2,2));
    CHECK(SAY(0xa1,3,2,1) && e.bank[1].mode==M_30 && e.bank[1].strength==100 && e.refresh);
    CHECK(SAY(0xa1,3,2,1) && !e.refresh && SAY(0xa1,3,2,2) && e.bank[1].mode==M_3D);
    CHECK(SAY(0xa1,3,2,0) && e.bank[1].mode==M_DRY && !e.bank[1].strength && !SAY(0xa1,3,2,3));
    e.bank[2].version=KEMAR_VERSION; e.bank[2].mode=M_3D; e.bank[2].strength=100;
    CHECK(SAY(0xa1,3,3,1) && e.bank[2].mode==M_30 && !e.listen[2].mode && !e.refresh);
    /* Any other operation, whatever its length. */
    for (unsigned op=0;op<256;op++) for (unsigned n=1;n<=32;n++) if (!op || op>11) {
        uint8_t q[32]={0xa1,(uint8_t)op,1};
        CHECK(!say(n,q) && !e.refresh);
    }
    /* One band, 1 kHz +6 dB. The preamp must cover it. */
    uint32_t rev=r.bank.user[1].revision;
    CHECK(!SAY(0xa1,4,2,9,1,0,0,0xe8,3,0xe8,3,0x58,2) && r.bank.user[1].revision==rev);
    CHECK(SAY(0xa1,4,2,9,1,0xa8,0xfd,0xe8,3,0xe8,3,0x58,2) && e.refresh && r.bank.user[1].revision==rev+1);
    CHECK(r.bank.user[1].profile.count==1 && r.bank.user[1].profile.bands[0].db==6 && r.bank.user[1].profile.preamp_db==-6);
    CHECK(SAY(0xa1,4,2,10,1,0xa8,0xfd,0xe8,3,0xe8,3,0x58,2) && !e.refresh && r.bank.user[1].revision==rev+1);
    /* Parts in the wrong order, and one lost with its transfer replaced. */
    uint8_t part[3][29]={{0xa1,4,1,7,10,0,0},{0xa1,4,0x11,7},{0xa1,4,0x21,7}};
    for (unsigned i=0;i<10;i++) {
        uint8_t *b=i<3 ? part[0]+7+6*i : i<7 ? part[1]+4+6*(i-3) : part[2]+4+6*(i-7);
        b[0]=(uint8_t)(100+i); b[2]=0xe8; b[3]=3;
    }
    rev=r.bank.user[0].revision;
    CHECK(say(22,part[2]) && say(25,part[0]) && r.bank.user[0].revision==rev && say(28,part[1]) && r.bank.user[0].revision==rev+1);
    for (unsigned i=0;i<10;i++) CHECK(r.bank.user[0].profile.bands[i].hz==100+(float)i);
    part[0][3]=8; part[0][9]=0xe9;
    CHECK(say(25,part[0]) && say(28,part[1]) && say(22,part[2]) && r.bank.user[0].revision==rev+1);
    /* Random input never crashes or reaches anything else. */
    srand(3);
    for (unsigned i=0;i<2000000;i++) {
        uint8_t q[32];
        for (unsigned j=0;j<32;j++) q[j]=(uint8_t)(rand()>>7);
        if (i&1) { q[0]=0xa1; q[1]&=15; }
        if (i&2) q[2]&=0x23;
        if ((i&5)==5) {
            static const uint8_t ops[8]={14,15,16,19,21,23,18,10};
            q[1]=6; q[2]=ops[q[2]&7]; q[3]&=3; q[4]&=q[5]; q[5]&=q[6]&q[7];
        }
        if (say((unsigned)rand()%33,q)) CHECK(settings_record_valid(record()));
        CHECK(e.selected>=1 && e.selected<=3);
        for (unsigned k=0;k<3;k++) CHECK(timbre_profile_valid(&r.bank.user[k].profile));
    }
    puts("PASS: phone commands, bounds, part order and 2,000,000 random messages");
    puts("PASS: every USB edit offered by sound, scenes, reset and microphone, refusals change nothing");
}
static void microphone(uint32_t rate)
{
    usb.connected=usb.clocks=usb.buffers=usb.mic.available=true;
    usb.live.configuration=1;
    usb.live.record=(struct mic_format){rate,2,3};
    usb.caps.mode=UAC2;
    usb.mic.epoch=9;
}
/* Requests on stdin as s16le mono at RATE, the answer on stdout at MIC. */
static void answer(unsigned rate, unsigned mic)
{
    open(rate);
    microphone(mic);
    e.selected=2; e.filter=3; e.dre=true; e.balance=9; e.genre=2; e.high_range=true;
    e.range_mask=3; e.converter_running=e.live_high_range=true; e.live_filter=1; e.converter_options=56;
    memcpy(e.names[2],"QUIET\0\0",8);
    e.bank[2]=(struct measured_choice){.version=1,.mode=M_30,.strength=100,.direct=100,.early=100,.late=100};
    const uint8_t eq[]={0xa1,4,2,9,1,0xa8,0xfd,0xe8,3,0xe8,3,0x58,2};
    CHECK(phone_command(&p,&s,&r,eq,sizeof eq));
    int16_t in[6];
    size_t n;
    unsigned credit=0, sent=0;
    bool more=true;
    while (more || phone_reply.active) {
        n=more ? fread(in,2,6,stdin) : 6;
        if (!n) { more=false; continue; }
        if (more) {
            uint8_t pcm[24];
            for (size_t i=0;i<n;i++) for (unsigned c=0;c<2;c++) {
                pcm[4*i+2*c]=(uint8_t)in[i];
                pcm[4*i+2*c+1]=(uint8_t)((uint16_t)in[i]>>8);
            }
            CHECK(timbre_enqueue(&r.audio,pcm,4*n));
            phone_listen(&p,&usb,&r,(unsigned)n);
            r.audio.head=(r.audio.head+(unsigned)n)%TIMBRE_QUEUE;
            r.audio.used-=(unsigned)n;
        }
        credit+=mic;
        int32_t tone[7]={0};
        uint8_t out[21];
        unsigned k=credit/8000;
        credit%=8000;
        (void)reply_fill(&phone_reply,9,mic,tone,k);
        usb_capture_pack(tone,k,2,out);
        CHECK(fwrite(out,2,k,stdout)==k);
        CHECK(++sent<8000*40);
    }
    CHECK(p.accepted==3 && !p.refused);
}
/* What phone_listen does after a request arrives. */
#define answer_now() phone_answer(&usb,&r)
/* Requests that must not be answered, and one that is cut off. */
static void silence(void)
{
    int32_t x[6]={7,7,7,7,7,7};
    open(48000);
    CHECK(SAY(0xa1,5,1) && phone_reply.wanted && !e.refresh && !SAY(0xa1,5) && !SAY(0xa1,5,1,2));
    answer_now();
    CHECK(!phone_reply.active && !phone_reply.wanted); /* host is not recording */
    CHECK(!usb.mic.offer);
    /* High-speed playback without a microphone interface asks for one. */
    for (unsigned i=0;i<6;i++) {
        usb.connected=usb.mic.automatic=usb.caps.high_speed=true;
        usb.caps.mode=i==1 ? UAC1 : UAC2;
        usb.caps.high_speed=i!=2;
        usb.descriptors.config[4]=i==3 ? 4 : 2;
        usb.mic.declined=i==4 ? MIC_OFF_USB : 0;
        usb.mic.offer=i==5 ? MIC_OFFERED : MIC_NOT_ASKED;
        CHECK(SAY(0xa1,5,1));
        answer_now();
        CHECK(!phone_reply.active && usb.mic.offer==(i==5 ? MIC_OFFERED : i ? MIC_NOT_ASKED : MIC_ASKED));
        CHECK(SAY(0xa1,1,1) && !e.genre); /* other commands never ask */
    }
    open(48000);
    CHECK(SAY(0xa1,1,2) && SAY(0xa1,2,1) && !usb.mic.offer);
    microphone(48000);
    CHECK(SAY(0xa1,5,1)); answer_now();
    CHECK(phone_reply.active && reply_fill(&phone_reply,9,48000,x,6) && x[1]!=7);
    CHECK(SAY(0xa1,5,1)); answer_now();
    CHECK(phone_reply.clock); /* the repeat did not start over */
    CHECK(SAY(0xa1,5,2)); answer_now();
    CHECK(!phone_reply.clock && phone_reply.nonce==2);
    for (unsigned i=0;i<6;i++) x[i]=7;
    CHECK(!reply_fill(&phone_reply,10,48000,x,6) && !phone_reply.active && x[0]==7 && x[5]==7);
    CHECK(!reply_fill(&phone_reply,9,48000,x,6) && x[0]==7); /* never resumes */
    puts("PASS: answers need an open microphone, survive repeats and end with it, or ask USB for one");
}
int main(int argc, char **argv)
{
    if (argc<2) { direct(); silence(); return 0; }
    bool whole=argc==3 && !strcmp(argv[1],"record");
    if (argc==3 && !whole) { answer((unsigned)atoi(argv[1]),(unsigned)atoi(argv[2])); return 0; }
    open((unsigned)atoi(argv[argc-1]));
    if (whole) {
        microphone(48000);
        usb.live.record.attenuation=0;
        r.board.mic_bound=true;
        usb.descriptors.config[4]=4;
        usb.mic.requested=usb.mic.sense.valid=usb.mic.sense.detected=true;
        e.converter_options=56;
    }
    int16_t in[6];
    size_t n;
    while ((n=fread(in,2,6,stdin))) {
        uint8_t pcm[24];
        for (size_t i=0;i<n;i++) for (unsigned c=0;c<2;c++) {
            pcm[4*i+2*c]=(uint8_t)in[i];
            pcm[4*i+2*c+1]=(uint8_t)((uint16_t)in[i]>>8);
        }
        CHECK(timbre_enqueue(&r.audio,pcm,4*n));
        phone_listen(&p,&usb,&r,(unsigned)n);
        r.audio.head=(r.audio.head+(unsigned)n)%TIMBRE_QUEUE;
        r.audio.used-=(unsigned)n;
    }
    if (whole) {
        int32_t tone[6];
        CHECK(!p.refused && !usb.mic.ticket && loss==31 && !mute);
        phone_answer(&usb,&r);
        while (reply_fill(&phone_reply,usb.mic.epoch,48000,tone,6)) if (!phone_reply.active) break;
        CHECK(fwrite(phone_reply.record,1,REPLY_BYTES,stdout)==REPLY_BYTES);
        return 0;
    }
    printf("{\"selected\":%u,\"bypass\":%u,\"accepted\":%u,\"refused\":%u,\"wakes\":%u,\"modes\":[%u,%u,%u],\"eq\":[",
           e.selected,e.bypass,p.accepted,p.refused,p.link.wakes,e.bank[0].mode,e.bank[1].mode,e.bank[2].mode);
    for (unsigned k=0;k<3;k++) {
        const struct timbre_profile *v=&r.bank.user[k].profile;
        printf("%s{\"preamp\":%.2f,\"bands\":[",k?",":"",(double)v->preamp_db);
        for (unsigned i=0;i<v->count;i++)
            printf("%s[%d,%.0f,%.2f,%.3f]",i?",":"",v->bands[i].shape,(double)v->bands[i].hz,(double)v->bands[i].db,(double)v->bands[i].q);
        printf("]}");
    }
    puts("]}");
    return 0;
}
