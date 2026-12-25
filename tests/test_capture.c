// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/usb.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"capture line %d: %s\n", \
    __LINE__, #x); exit(EXIT_FAILURE); } } while (0)
static struct usb_device u;
static struct timbre_runtime r;
static uint8_t data[512];
static int32_t pcm[49]={-8388608,8388607,-1,0,0x123456};
static struct usb_caps cap={UAC2,true,1,4,500,1024,32,384000,false};

static void setup(uint8_t type, uint8_t op, unsigned value, unsigned index, unsigned len)
{
    uint8_t s[]={type,op,(uint8_t)value,(uint8_t)(value>>8),(uint8_t)index,
                 (uint8_t)(index>>8),(uint8_t)len,(uint8_t)(len>>8)};
    CHECK(usb_setup(&u,s));
}

static void alt(unsigned interface, unsigned setting)
{
    setup(1,11,setting,interface,0);
    CHECK(usb_status(&u,true));
    setup(0x81,10,0,interface,1);
    CHECK(usb_data(&u,data,1) && data[0]==setting && usb_status(&u,true));
}

static void start(bool requested, bool valid, uint32_t raw)
{
    if (u.connected) usb_reset(&u,true);
    u.runtime=&r;
    CHECK(usb_headset_attach(&u,&cap,requested,valid,raw));
    CHECK(usb_resume(&u,true,true));
    setup(0,5,42,0,0);
    CHECK(usb_status(&u,true));
    setup(0,9,1,0,0);
    CHECK(usb_status(&u,true));
}

/* Hold one raw reading for MS at the 10 ms scan and collect actions. */
static unsigned press(struct headset_keys *k,struct headset *h,uint32_t *ms,uint32_t raw,unsigned length)
{
    unsigned seen=0, count=0;
    for (unsigned t=0;t<length;t+=10) {
        *ms+=10;
        (void)headset_sample(h,*ms,true,raw,false);
        unsigned action=headset_key(k,h,*ms);
        if (action) { seen=action; count++; }
    }
    CHECK(count<=1);
    return seen;
}
/* Readings from center button taps on the DAC, 10 ms apart. */
static void recorded_taps(void)
{
    static const uint16_t taps[][24]={
        {0,0,0,0,0,0,0,0,0,0,0,902,754,754,754,754,754,655,740,788,797,797,797,797},
        {0,0,0,0,0,0,0,0,0,0,0,0,0,854,755,755,755,755,755,706,763,790,797,797},
        {0,0,0,0,0,0,0,0,0,0,904,758,758,758,758,758,656,740,774,797,797,797,797,797}};
    for (unsigned n=1;n<=3;n++) {
        struct headset h;
        struct headset_keys k={0};
        uint32_t ms=0;
        unsigned action=0;
        headset_boot(&h,true,797);
        CHECK(!press(&k,&h,&ms,797,100));
        for (unsigned i=0;i<n;i++)
            for (unsigned j=0;j<24;j++) action|=press(&k,&h,&ms,taps[i][j],10);
        action|=press(&k,&h,&ms,797,500);
        CHECK(action==(n==1 ? MEDIA_PLAY : n==2 ? MEDIA_NEXT : MEDIA_PREVIOUS));
        CHECK(h.detected);
        /* The recorded unplug: 928, a short to zero, then 928 for good. */
        CHECK(!press(&k,&h,&ms,928,40) && !press(&k,&h,&ms,0,60) && !press(&k,&h,&ms,897,20));
        CHECK(!press(&k,&h,&ms,928,600) && !h.detected && !k.armed);
    }
}
/* An automatic recording survives a button release, not an unplug. */
static void release_overshoot(void)
{
    cap.mode=UAC2;
    for (unsigned automatic=0;automatic<2;automatic++) {
        start(true,true,797);
        u.mic.automatic=automatic!=0;
        CHECK(u.mic.requested && u.mic.available);
        uint32_t epoch=u.mic.epoch;
        CHECK(!usb_headset_sample(&u,1000,true,0) && u.mic.epoch==epoch);
        CHECK(!usb_headset_sample(&u,1100,true,904));
        CHECK(u.mic.requested==(automatic!=0) && (u.mic.epoch==epoch)==(automatic!=0));
        CHECK(!usb_headset_sample(&u,1110,true,754));
        if (!automatic) continue;
        CHECK(u.mic.requested && u.mic.epoch==epoch && !u.mic.blip);
        /* Never extend an explicit off or an invalid reading. */
        CHECK(!usb_headset_sample(&u,2000,true,928) && u.mic.requested && u.mic.blip);
        CHECK(!usb_headset_sample(&u,2050,true,928) && u.mic.requested);
        CHECK(!usb_headset_sample(&u,2060,true,928) && !u.mic.requested && u.mic.epoch!=epoch);
        CHECK(!usb_headset_sample(&u,2070,true,797) && !u.mic.requested);
        usb_capture_restore(&u);
        CHECK(u.mic.requested);
        CHECK(!usb_headset_sample(&u,3000,true,928) && u.mic.blip);
        CHECK(!usb_headset_sample(&u,3010,false,0) && !u.mic.requested && !u.mic.blip);
    }
    u.mic.automatic=false;
}
/* The microphone that a page asked for, with nothing plugged in. */
static void offered(void)
{
    cap.mode=UAC2;
    u.mic.automatic=true;
    u.mic.offer=MIC_OFFERED;
    start(true,false,0);
    CHECK(u.descriptors.config[4]==4 && u.mic.available && !u.mic.requested);
    alt(3,1);
    CHECK(usb_active(&u,MIC_IN) && !usb_capture_eligible(&u) && !u.mic.requested);
    usb_capture_restore(&u);
    CHECK(!u.mic.requested && !usb_headset_waiting(&u));
    /* A headset plugged in later records without new descriptors. */
    CHECK(!usb_headset_sample(&u,1000,true,790) && !u.mic.requested);
    CHECK(usb_headset_sample(&u,1500,true,790));
    usb_capture_restore(&u);
    CHECK(u.mic.requested && usb_capture_eligible(&u) && u.mic.available);
    u.mic.offer=MIC_NOT_ASKED;
    start(true,false,0);
    CHECK(u.descriptors.config[4]!=4 && !u.mic.available);
    u.mic.automatic=false;
}
static void headset_buttons(void)
{
    static const struct { uint32_t raw; unsigned action; } volume[]={
        {52,MEDIA_UP},{100,MEDIA_UP},{118,MEDIA_UP},{120,MEDIA_DOWN},{180,MEDIA_DOWN},{278,MEDIA_DOWN}};
    static const unsigned centre[]={MEDIA_PLAY,MEDIA_NEXT,MEDIA_PREVIOUS};
    struct headset h;
    struct headset_keys k={0};
    uint32_t ms=UINT32_MAX-900; /* cross the timer wrap */
    headset_boot(&h,true,650);
    CHECK(!press(&k,&h,&ms,650,100) && k.armed);
    for (unsigned i=0;i<sizeof volume/sizeof *volume;i++) {
        CHECK(!press(&k,&h,&ms,volume[i].raw,80));
        CHECK(press(&k,&h,&ms,650,60)==volume[i].action);
        CHECK(!press(&k,&h,&ms,650,500));
    }
    for (unsigned taps=1;taps<=3;taps++) {
        unsigned action=0;
        for (unsigned i=0;i<taps;i++) {
            CHECK(!action && !press(&k,&h,&ms,i ? 0 : 33,80));
            action=press(&k,&h,&ms,650,100);
        }
        /* The third tap is final. Fewer wait for a possible next one. */
        CHECK(action==(taps==3 ? MEDIA_PREVIOUS : 0));
        action|=press(&k,&h,&ms,650,500);
        CHECK(action==centre[taps-1]);
    }
    /* Contact ramps through the neighboring bands without settling. */
    (void)press(&k,&h,&ms,300,10); (void)press(&k,&h,&ms,150,20); (void)press(&k,&h,&ms,40,10);
    CHECK(!press(&k,&h,&ms,10,80) && !press(&k,&h,&ms,90,20));
    CHECK(press(&k,&h,&ms,650,500)==MEDIA_PLAY);
    /* A bounce, a long hold and two different buttons do nothing. */
    CHECK(!press(&k,&h,&ms,180,20) && !press(&k,&h,&ms,650,500));
    CHECK(!press(&k,&h,&ms,10,1200) && !press(&k,&h,&ms,650,500));
    CHECK(!press(&k,&h,&ms,100,1200) && !press(&k,&h,&ms,650,500));
    CHECK(!press(&k,&h,&ms,100,80) && !press(&k,&h,&ms,180,80) && !press(&k,&h,&ms,650,500));
    /* Pulling the plug can short the contacts on the way out. */
    for (unsigned raw=0;raw<300;raw+=60) {
        CHECK(!press(&k,&h,&ms,raw,80) && !press(&k,&h,&ms,901,600) && !h.detected);
        CHECK(!press(&k,&h,&ms,raw,200) && !press(&k,&h,&ms,650,700) && h.detected);
        CHECK(!press(&k,&h,&ms,650,500) && k.armed);
    }
    /* An invalid reading or a missed scan cancels the press. */
    CHECK(!press(&k,&h,&ms,100,80));
    (void)headset_sample(&h,ms,false,0,false);
    CHECK(!headset_key(&k,&h,ms) && !press(&k,&h,&ms,650,500));
    CHECK(!press(&k,&h,&ms,100,80));
    ms+=200;
    CHECK(!press(&k,&h,&ms,650,500));
    /* Plugged in with a button already down. */
    k=(struct headset_keys){0};
    headset_boot(&h,true,100);
    CHECK(!press(&k,&h,&ms,100,300) && !press(&k,&h,&ms,650,500) && k.armed);
}
static void detect(void)
{
    struct headset h;
    for (unsigned x=0;x<1024;++x) {
        headset_boot(&h,true,x);
        CHECK(h.valid && h.raw==x && h.detected==(x>=6 && x<=899));
        headset_boot(&h,true,600);
        CHECK(!headset_sample(&h,55,true,x,false));
        CHECK(h.checking==(x>900));
        CHECK(h.band==(x<34 ? INLINE_LOW : x>=52 && x<=118 ? INLINE_MIDDLE :
                       x>=120 && x<=278 ? INLINE_HIGH : INLINE_NONE));
        headset_boot(&h,false,600);
        CHECK(!headset_sample(&h,UINT32_MAX-100,true,x,false));
        CHECK(!headset_sample(&h,398,true,x,false));
        CHECK(headset_sample(&h,399,true,x,false)==(x>=501 && x<=899));
    }
    offered();
    headset_buttons();
    recorded_taps();
    release_overshoot();
    headset_boot(&h,true,899);
    CHECK(!headset_sample(&h,0,true,901,false));
    CHECK(!headset_sample(&h,500,false,901,false));
    CHECK(!headset_sample(&h,501,true,901,false));
    CHECK(!headset_sample(&h,1001,true,901,true));
    CHECK(h.detected && !h.checking);
    start(true,false,600);
    CHECK(!u.mic.available && u.descriptors.config[4]==3);
    start(false,true,600);
    CHECK(!u.mic.available && u.mic.sense.detected);
    start(true,true,900);
    CHECK(!u.mic.available && !u.mic.sense.detected);
    r.route=COAX;
    start(true,true,600);
    CHECK(!u.mic.available);
    r.route=NO_ROUTE;
    r.board.mic_bound=false;
    start(true,true,600);
    CHECK(!u.mic.available);
    r.board.mic_bound=true;
    puts("PASS: boot and runtime ADC2 thresholds, three raw bands, debounce rollover, playback fallback");
}

static unsigned le(const uint8_t *p)
{
    return p[0]+256u*p[1];
}

static void descriptors(void)
{
    CHECK(u.mic.available && u.descriptors.config[4]==4);
    setup(0x80,6,0x200,0,512);
    CHECK(u.length==u.descriptors.length && usb_data(&u,data,u.length) && usb_status(&u,true));
    CHECK(le(data+2)==u.length);
    unsigned interface=0, setting=0, eps=0, ac_end=0, alts=0, next=0;
    bool clock=false, terminal=false, feature=false, source=false;
    for (unsigned i=0;i<u.length;i=next) {
        uint8_t *p=data+i;
        next=i+p[0];
        CHECK(p[0]>=2 && next<=u.length);
        if (p[1]==11) CHECK(p[2]==1 && p[3]==3);
        if (p[1]==4) {
            CHECK(!eps);
            if (interface==1) CHECK(i==ac_end);
            interface=p[2]; setting=p[3]; eps=p[4];
            if (interface==3) {
                CHECK(setting==alts++ && eps==(setting!=0));
            }
        } else if (p[1]==5) {
            CHECK(eps);
            --eps;
            if (interface==3) {
                CHECK(p[2]==MIC_IN && p[3]==5 && p[6]==1);
                CHECK(le(p+4)==(setting+1)*(cap.high_speed ? 12u : 49u));
            }
        } else if (p[1]==0x24 && interface==1) {
            if (p[2]==1) {
                ac_end=i+le(p+(cap.mode==UAC2 ? 6 : 5));
                if (cap.mode==UAC1) CHECK(p[7]==2 && p[8]==2 && p[9]==3);
            }
            if (p[2]==10 && p[3]==27) clock=true;
            if (p[2]==2 && p[3]==12) source=le(p+4)==0x201;
            if (p[2]==6 && p[3]==14) feature=p[4]==12;
            if (p[2]==3 && p[3]==13) terminal=p[7]==14;
        } else if (p[1]==0x24 && interface==3) {
            if (p[2]==1) CHECK(p[3]==13);
            if (p[2]==2) {
                unsigned offset=cap.mode==UAC2 ? 4 : 5;
                CHECK(p[offset]==setting+1 && p[offset+1]==8*(setting+1));
                if (cap.mode==UAC1) CHECK(p[7]==1 && le(p+8)==48000 && !p[10]);
            }
        }
    }
    CHECK(alts==3 && !eps && feature && terminal && source && clock==(cap.mode==UAC2));
    /* The whole report descriptor: media keys, then report 7 both ways. */
    static const uint8_t report[]={
        0x05,0x0c,0x09,1,0xa1,1,0x85,1,0x15,0,0x25,1,0x75,1,0x95,5,
        0x09,0xe9,0x09,0xea,0x09,0xb5,0x09,0xb6,0x09,0xcd,0x81,2,0x95,3,0x81,3,0xc0,
        0x06,0,0xff,0x09,1,0xa1,1,0x85,7,0x15,0,0x26,0xff,0,0x75,8,0x95,63,
        0x09,2,0x81,2,0x09,3,0x91,2,0xc0};
    setup(0x81,6,0x2200,0,sizeof report);
    CHECK(u.length==sizeof report && u.descriptors.report_length==sizeof report);
    CHECK(usb_data(&u,data,u.length) && usb_status(&u,true) && !memcmp(data,report,sizeof report));
    /* No other output report exists. */
    uint8_t answer[64];
    for (unsigned id=0;id<256;id++) {
        const uint8_t q[8]={0x21,9,(uint8_t)id,2,0,0,64,0}, out[64]={(uint8_t)id,1,0xff};
        CHECK(usb_setup(&u,q)==(id==7) && !usb_status(&u,false));
        CHECK(!usb_report(&u,u.generation,0,out,64,answer));
    }
}

static void gain(void)
{
    unsigned entity=0xe01;
    CHECK(u.live.record.attenuation==MIC_START_LOSS);
    if (cap.mode==UAC2) {
        setup(0xa1,2,512,entity,8);
        CHECK(usb_data(&u,data,8) && usb_status(&u,true));
        CHECK(le(data)==1 && le(data+2)==0xe800 && !le(data+4) && le(data+6)==384);
    } else {
        for (unsigned i=0;i<3;++i) {
            setup(0xa1,(uint8_t)(0x82+i),512,entity,2);
            CHECK(usb_data(&u,data,2) && usb_status(&u,true));
            CHECK(le(data)==(i==0 ? 0xe800u : i==1 ? 0u : 384u));
        }
    }
    for (unsigned i=0;i<65536;++i) {
        setup(0x21,1,512,entity,2);
        uint8_t level[]={(uint8_t)i,(uint8_t)(i>>8)};
        unsigned loss=(65536u-i)&65535u;
        unsigned steps=loss>32768 ? 0 : (loss+192)/384;
        if (steps>16) steps=16;
        u.live.loss=100;
        CHECK(usb_data(&u,level,2) && usb_status(&u,true));
        CHECK(u.live.record.attenuation==steps && u.live.loss==100);
        setup(0xa1,cap.mode==UAC2 ? 1 : 0x81,512,entity,2);
        CHECK(usb_data(&u,data,2) && le(data)==((65536u-384u*steps)&65535u) && usb_status(&u,true));
    }
}

static void stream(unsigned rate,unsigned setting)
{
    if (cap.mode==UAC2) {
        setup(0xa1,2,256,0x1b01,26);
        CHECK(usb_data(&u,data,26) && usb_status(&u,true));
        CHECK(le(data)==2 && le(data+2)==44100 && le(data+14)==48000);
        setup(0x21,1,256,0x1b01,4);
        uint8_t freq[]={(uint8_t)rate,(uint8_t)(rate>>8),0,0};
        CHECK(usb_data(&u,freq,4) && usb_status(&u,true));
    }
    CHECK(u.live.record.rate==rate);
    alt(3,setting);
    uint32_t epoch=u.mic.epoch;
    CHECK(usb_capture_arm(&u,epoch,u.live.record));
    alt(2,1);
    CHECK(usb_active(&u,PLAY_OUT) && usb_active(&u,MIC_IN));
    unsigned total=0;
    for (unsigned i=0;i<(cap.high_speed ? 8000u : 1000u);++i) {
        if (i==100) alt(2,0);
        unsigned n=usb_capture_due(&u);
        uint32_t ticket;
        CHECK(n>=5 && n<=48);
        CHECK(usb_capture_packet(&u,epoch,pcm,n,data,sizeof data,&ticket)==n*(setting+1));
        CHECK(!memcmp(data,setting==1 ? "\x00\x80\xff\x7f\xff\xff" :
                     "\x00\x00\x80\xff\xff\x7f\xff\xff\xff",3*(setting+1)));
        CHECK(!usb_capture_done(&u,epoch,ticket-1));
        CHECK(usb_capture_done(&u,epoch,ticket));
        total+=n;
    }
    CHECK(total==rate);
    alt(3,0);
    CHECK(!r.mic && !usb_capture_due(&u));
}

static void simultaneous(bool record_first)
{
    start(true,true,640);
    uint8_t freq[]={0x44,0xac,0,0};
    setup(0x21,1,256,0x1b01,4);
    CHECK(usb_data(&u,freq,4) && usb_status(&u,true));
    if (record_first) {
        alt(3,2);
        CHECK(usb_capture_arm(&u,u.mic.epoch,u.live.record));
    }
    alt(2,1);
    r.identity.pid=0x126;
    CHECK(timbre_start(&r,ISOLATED_SERIAL,1,48000,16,8000,NULL,NULL));
    CHECK(timbre_volume(&r.audio,80,false));
    uint32_t gen=u.generation;
    if (!record_first) {
        alt(3,2);
        CHECK(usb_capture_arm(&u,u.mic.epoch,u.live.record));
    }
    CHECK(u.generation==gen);
    unsigned recorded=0;
    for (unsigned i=0;i<8000;++i) {
        uint8_t wire[24];
        for (unsigned f=0;f<6;++f)
            memcpy(wire+4*f,"\x00\x20\x00\xe0",4);
        CHECK(timbre_play(&r,wire,sizeof wire));
        unsigned n=usb_capture_due(&u);
        uint32_t ticket;
        CHECK(usb_capture_packet(&u,u.mic.epoch,pcm,n,data,sizeof data,&ticket)==3*n);
        CHECK(usb_capture_done(&u,u.mic.epoch,ticket));
        recorded+=n;
        for (unsigned f=0;f<6;++f) {
            struct timbre_frame output=timbre_next(&r).digital;
            CHECK(output.left>0 && output.right==-output.left);
        }
    }
    CHECK(recorded==44100 && r.audio.attenuation==80 && !r.audio.underruns && !r.audio.overruns);
    if (record_first) {
        alt(2,0);
        timbre_stop(&r);
        CHECK(usb_capture_due(&u));
        alt(3,0);
    } else {
        alt(3,0);
        CHECK(r.state==STREAMING && u.generation==gen);
        alt(2,0);
        timbre_stop(&r);
    }
    CHECK(r.state==IDLE && !r.mic);
}

static void faults(void)
{
    start(true,true,777);
    alt(2,1);
    alt(3,2);
    uint32_t gen=u.generation;
    for (unsigned fault=0;fault<8;++fault) {
        uint32_t epoch=u.mic.epoch,ticket=0;
        struct mic_format wrong=u.live.record;
        ++wrong.rate;
        CHECK(!usb_capture_arm(&u,epoch,wrong));
        CHECK(usb_capture_arm(&u,epoch,u.live.record));
        unsigned n=usb_capture_due(&u);
        CHECK(n==6);
        if (fault==0 || fault==1) {
            memset(data,0x55,sizeof data);
            if (fault) pcm[n-1]=8388608;
            CHECK(!usb_capture_packet(&u,epoch,pcm,n,data,fault ? 18 : 17,&ticket));
            CHECK(!ticket && data[0]==0x55);
            pcm[n-1]=0;
        } else {
            CHECK(usb_capture_packet(&u,epoch,pcm,n,data,sizeof data,&ticket)==18);
            if (fault==2) {
                CHECK(!usb_capture_packet(&u,epoch,pcm,n,data,sizeof data,&ticket));
                CHECK(u.mic.overruns==1);
            } else if (fault==3) {
                setup(1,11,0,3,0);
                CHECK(!usb_status(&u,false) && u.mic.busy);
                alt(3,2);
            } else if (fault==4) {
                uint8_t gain_db[]={0x80,0xfe};
                setup(0x21,1,512,0xe01,2);
                CHECK(usb_data(&u,gain_db,2) && usb_status(&u,true));
            } else if (fault==5) {
                CHECK(!usb_headset_sample(&u,0,false,0));
                CHECK(!usb_headset_sample(&u,10,true,700));
                CHECK(!u.mic.requested && !usb_capture_arm(&u,u.mic.epoch,u.live.record));
                usb_capture_request(&u,true);
            } else if (fault==6) {
                usb_suspend(&u);
                CHECK(!usb_active(&u,MIC_IN) && usb_resume(&u,true,true));
                gen=u.generation;
            } else {
                CHECK(!usb_headset_sample(&u,1,true,901));
                CHECK(!usb_capture_arm(&u,u.mic.epoch,u.live.record));
                CHECK(usb_headset_sample(&u,501,true,901));
                CHECK(!usb_capture_arm(&u,u.mic.epoch,u.live.record));
                CHECK(!u.mic.requested && !u.mic.available);
                alt(3,0);
                CHECK(!usb_setup(&u,(uint8_t[]){1,11,1,0,3,0,0,0}));
                alt(3,0);
            }
        }
        CHECK(gen==u.generation && usb_active(&u,PLAY_OUT) && !u.mic.armed && !r.mic);
        CHECK(epoch!=u.mic.epoch && !usb_capture_done(&u,epoch,ticket));
        CHECK(!usb_capture_packet(&u,epoch,pcm,n,data,sizeof data,&ticket));
    }
    start(true,true,600);
    alt(3,1);
    CHECK(usb_capture_arm(&u,u.mic.epoch,u.live.record));
    uint32_t old=u.mic.epoch;
    usb_capture_request(&u,false);
    CHECK(!u.mic.requested && !r.mic && !usb_capture_due(&u));
    CHECK(!usb_capture_arm(&u,u.mic.epoch,u.live.record));
    usb_capture_request(&u,true);
    CHECK(!usb_capture_arm(&u,old,u.live.record));
    CHECK(usb_capture_arm(&u,u.mic.epoch,u.live.record));
    usb_reset(&u,false);
    CHECK(!r.mic && !usb_capture_due(&u) && !usb_active(&u,MIC_IN));
    puts("PASS: microphone cancellation, host abort, stale completions, unplug and capture overflow");
}

int main(void)
{
    r.state=IDLE;
    r.board.mic_bound=true;
    detect();
    for (unsigned mode=1;mode<=2;mode++) {
        cap.mode=(enum timbre_mode)mode;
        cap.high_speed=mode==2;
        start(true,true,650);
        descriptors();
        gain();
        for (unsigned setting=1;setting<=2;setting++) {
            stream(48000,setting);
            if (mode==2) stream(44100,setting);
        }
    }
    puts("PASS: UAC1/2 recording topology, all gain codes, 44.1/48 kHz mono S16/S24 and independent playback");
    cap.minimum=USB_COMPACT_DUAL;
    cap.budget=USB_PCM_MAX;
    simultaneous(true);
    simultaneous(false);
    puts("PASS: independent 48 kHz stereo render and 44.1 kHz mono packets, either stream first");
    faults();
    return 0;
}
