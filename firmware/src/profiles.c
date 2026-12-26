// SPDX-License-Identifier: GPL-3.0-only
#include "report_internal.h"
#include "timbre/settings.h"
#include "timbre/service.h"
#include <string.h>
#include "timbre/usb.h"

static uint32_t word(const uint8_t *p)
{
    return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void put(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (8 * i));
}

static unsigned half(const uint8_t *p)
{
    return p[0] | ((unsigned)p[1] << 8);
}

static float gain(const uint8_t *p)
{
    int x = (int)half(p);
    return (float)(x >= 32768 ? x - 65536 : x) / 100.0f;
}

static bool zeros(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        if (p[i])
            return false;
    return true;
}

bool timbre_decode(struct timbre_profile *dest, const uint8_t p[PROFILE_BYTES])
{
    if (!dest || !p || p[0] > TIMBRE_BANDS || p[1] > 3 || half(p + 6) > 1 ||
        (!p[6] && !zeros(p + 68, SCENE_BYTES)) || !zeros(p + 8 + 6 * p[0], 60u - 6u * p[0]))
        return false;
    struct timbre_profile v = {.count = p[0],
                               .eq = (p[1] & 1) != 0,
                               .spatial = (p[1] & 2) != 0,
                               .preamp_db = gain(p + 2),
                               .crossfeed = (float)half(p + 4) / 10000.0f};
    for (unsigned i = 0; i < v.count; ++i) {
        const uint8_t *b = p + 8 + 6 * i;
        unsigned hz = half(b), q = half(b + 2);
        unsigned shape = (hz >> 15) | ((q >> 15) << 1);
        v.bands[i] = (struct timbre_band){(float)(hz & 32767), (float)(q & 32767) / 1000.0f,
                                          gain(b + 4), (enum timbre_shape)shape};
    }
    memcpy(&v.scene, p + 68, SCENE_BYTES);
    if (!timbre_profile_valid(&v))
        return false;
    *dest = v;
    return true;
}

/* Compare decoded fields, never padding, unused bands or a stale wire cache. */
static bool same_profile(const struct timbre_profile *a, const struct timbre_profile *b)
{
    if (a->count != b->count || a->preamp_db != b->preamp_db || a->crossfeed != b->crossfeed ||
        a->eq != b->eq || a->spatial != b->spatial || memcmp(&a->scene, &b->scene, SCENE_BYTES))
        return false;
    for (unsigned i = 0; i < a->count; ++i) {
        const struct timbre_band *x = &a->bands[i], *y = &b->bands[i];
        if (x->hz != y->hz || x->q != y->q || x->db != y->db || x->shape != y->shape)
            return false;
    }
    return true;
}

/* A full bank commit is a control transaction. Keep its decoder and
 * comparison out of the packet handler's local instruction budget. */
#ifdef __riscv
__attribute__((noinline))
#endif
static bool commit(struct timbre_profiles *s, struct timbre_runtime *r)
{
    struct timbre_profile v;
    if (!timbre_decode(&v, s->staging))
        return false;
    bool selected = s->editor && s->editor->selected == s->slot;
    bool unchanged = selected && !s->editor->refresh && timbre_slot_current(r, s->slot) &&
                     same_profile(&v, &r->bank.user[s->slot - 1].profile);
    if (!timbre_commit(&r->bank, s->slot, s->revision, &v))
        return false;
    if (unchanged)
        r->active_revision = s->revision + 1;
    else if (selected)
        s->editor->refresh = true;
    memcpy(s->stored[s->slot - 1], s->staging, PROFILE_BYTES);
    return true;
}

/* Four bytes on DIAG describe the same render instant as the slot
 * and revision. Never reconstruct applied effects from the requested
 * bank, which may change before the next audio interval. */
static void live_dsp(const struct timbre_runtime *r, const struct timbre_editor *e, uint8_t *p)
{
    enum { MEASURED=1, SCENE=2, FEED=4, EQ_FADE=8, SPACE_FADE=16, RAMP=32, PENDING=64 };
    p[0]=1;
    if (r->state!=STREAMING) return; /* report payload is zero filled */
    const struct timbre_audio *audio=&r->audio;
    const struct timbre_space *space=&audio->space;
    unsigned flags=(audio->fade_left ? EQ_FADE : 0) | (audio->ramp ? RAMP : 0) |
                   (e && e->refresh ? PENDING : 0);
    if (space->measured) {
        const struct measured *m=&space->path[0].binaural;
        flags|=MEASURED;
        if (measured_transitioning(m)) flags|=SPACE_FADE;
        p[3]=m->mode;
    } else {
        if (space->path[space->active].scene.enabled) flags|=SCENE;
        if (audio->crossfeed!=0) flags|=FEED;
        if (space->remaining) flags|=SPACE_FADE;
    }
    p[1]=(uint8_t)audio->count;
    p[2]=(uint8_t)flags;
}

/* Keep control-only dispatch in flash even when the size optimizer
 * would inline it into the resident framing and replay checks. */
#ifdef __riscv
__attribute__((noinline))
#endif
static enum profile_status command(struct timbre_profiles *s, struct timbre_runtime *r,
                                   const uint8_t *q, uint8_t *out)
{
    unsigned slot = q[18], page = q[19], op = q[8];
    uint32_t rev = word(q + 20);
    if (op == OMEL_SPDIF) {
        struct timbre_coax *c = s->coax;
        unsigned action = q[38];
        if (!c || !c->state || !s->editor || slot != 1 || page || rev || action > 2 ||
            memcmp(q+26, "TIMBRE-SPDIF", 12) || !zeros(q+39, 21))
            return PROFILE_RANGE;
        unsigned state = c->state(c->owner);
        if (action && (q[17] != 1 || r->state != IDLE || !(state & 1)))
            return PROFILE_BUSY;
        /* Saved with the other settings. Used from the next stream on. */
        if (action) s->editor->coax = action == 2;
        bool streaming = r->state == STREAMING;
        out[26] = 1;
        out[27] = s->editor->coax;
        out[28] = streaming && s->editor->coax && (state & 2) && !(state & 4);
        out[29] = (state & 4) != 0;
        out[30] = state & 1;
        out[31] = streaming;
        if (streaming) put(out+32, r->audio.rate);
        return PROFILE_OK;
    }
    if (op == OMEL_UAC) {
        uint8_t current = r->identity.pid == 0x126 ? UAC2 : UAC1;
        uint8_t wanted = q[36];
        struct timbre_class_control *c = s->classes;
        if (!c || !c->request || slot != 1 || page || rev || wanted > UAC2 ||
            memcmp(q+26,"TIMBRE-UAC",10) || !zeros(q+37,23))
            return PROFILE_RANGE;
        bool change = wanted && wanted != current;
        if (change && r->state != IDLE)
            return PROFILE_BUSY;
        if (change && (q[17] != 1 ||
                       !c->request(c->owner, wanted, s->token)))
            return PROFILE_RANGE;
        out[26] = current;
        out[27] = wanted;
        out[28] = 1;
        out[29] = change;
        if (!wanted) memcpy(out+30,c->previous,8);
        return PROFILE_OK;
    }
    if (op == OMEL_MIC) {
        struct usb_device *u=s->capture;
        if (!u || u->runtime!=r || slot!=1 || page) return PROFILE_RANGE;
        struct mic_source *m=&u->mic;
        if (!zeros(q+26,34)) {
            bool gain_request=!memcmp(q+26,"MGL",3);
            if ((!gain_request && memcmp(q+26,"MIC",3)) ||
                q[29]>(gain_request ? 16 : 1) || !zeros(q+30,30))
                return PROFILE_RANGE;
            if (rev!=m->epoch) return PROFILE_CONFLICT;
            if (!usb_capture_change(u,gain_request,q[29],MIC_OFF_USB)) return PROFILE_BUSY;
            if (s->editor && gain_request) s->editor->mic_gain=q[29];
            else if (s->editor && m->automatic) s->editor->mic_off=m->declined;
        } else if (rev) return PROFILE_RANGE;
        uint8_t *a=out+26;
        a[0]=1;
        a[1]=m->requested; a[2]=m->sense.valid; a[3]=m->sense.detected;
        a[4]=m->sense.checking; a[5]=m->available; a[6]=u->live.record.alt;
        a[7]=m->armed; a[8]=m->busy; a[9]=m->exhausted;
        a[10]=u->live.record.attenuation; a[11]=(uint8_t)m->sense.band;
        put(a+12,u->live.record.rate);
        put(a+16,m->epoch);
        put(a+20,m->overruns);
        put(a+24,m->sense.valid ? m->sense.raw : 0);
        return PROFILE_OK;
    }
    if (op == OMEL_CLOCK_CASE) {
        const struct timbre_hardware *h=s->hardware;
        if (!h || !h->select_clock || q[17]!=1 || slot!=1 || page || rev ||
            memcmp(q+26,"PLL-TEST",8) || !zeros(q+35,25) ||
            !h->select_clock(h->clock_ctx,q[34])) return PROFILE_RANGE;
        out[26]=q[34];
        return PROFILE_OK;
    }
    if (op == OMEL_DOWNLOADER) {
        if (!s->download || q[17]!=1 || slot!=1 || page || rev ||
            (memcmp(q+26,"MELODY-ROM",10) && memcmp(q+26,"MELODY-RUN",10)) || !zeros(q+36,24))
            return PROFILE_RANGE;
        if (*s->download) return PROFILE_BUSY;
        if (r->state!=IDLE) return PROFILE_BUSY; /* stop playback first */
        *s->download=q[34]=='U' ? 2 : 1;
        memcpy(out+26,"ACCEPTED",8);
        return PROFILE_OK;
    }
    if (op == OMEL_HARDWARE && ((page >= 52 && page <= 89) || (page >= 92 && page <= 102)
                              || page==103
                              || page==104 || page==105
                              ) && slot == 1 && !rev &&
        s->hardware && s->hardware->clock_ctx && zeros(q + 26, 34)) {
        if (page == 96 && r->state != IDLE) return PROFILE_BUSY;
        extern bool spv_read_session(const struct timbre_hardware *, unsigned, uint8_t *);
        return spv_read_session(s->hardware, page, out + 26) ? PROFILE_OK : PROFILE_RANGE;
    }
    /* The settings as they would be saved now, for an update. */
    if (op == OMEL_HARDWARE && page >= 106 && page < 106+SETTINGS_PAGES && slot == 1 && !rev &&
        s->journal && zeros(q + 26, 34)) {
        if (r->state != IDLE || s->pages) return PROFILE_BUSY;
        return settings_page(s, r, page-106, out + 26) ? PROFILE_OK : PROFILE_RANGE;
    }
    if (!slot || slot > TIMBRE_SLOTS || (page > 2 && !(op==OMEL_HARDWARE && page<25+3*XTI_COUNT)) ||
        (op != OMEL_READ_BANK && op != OMEL_STAGE && op != OMEL_HARDWARE && page) ||
        (op != OMEL_STAGE && op != OMEL_SCENE_SET && op != OMEL_SAVE && op != OMEL_UPDATE_PREFS &&
         op != OMEL_NAME && op != OMEL_GLOBALS && op != OMEL_DEFAULTS && op != OMEL_LISTEN && op != OMEL_MEASURED && op != OMEL_PERSONAL &&
         !zeros(q + 26, 34)))
        return PROFILE_RANGE;
    uint32_t current = r->bank.user[slot - 1].revision;
    put(out + 20, current);
    if (op == OMEL_HARDWARE) {
        const struct timbre_hardware *h=s->hardware;
        if (!h || slot!=1 || rev) return PROFILE_RANGE;
        uint8_t *a=out+26;
        a[0]=1; a[1]=(uint8_t)page;
        if (page>=21+3*XTI_COUNT) {
            if (!h->start_probe || !h->gate_probe || h->xti.mode!=CLOCK_BIAS)
                return PROFILE_RANGE;
            unsigned offset=page-21-3*XTI_COUNT, chip=offset/2;
            a[2]=h->extra_state[chip];
            a[3]=h->id_probe;
            if (a[2]==2)
                for (unsigned i=0;i<7;i++)
                    put(a+4+4*i,h->extra_start[chip][7*(offset%2)+i]);
        } else if (page>=19+3*XTI_COUNT) {
            if (!h->start_probe || !h->gate_probe || h->xti.mode!=CLOCK_BIAS)
                return PROFILE_RANGE;
            if (page==19+3*XTI_COUNT) {
                a[2]=h->history_count;
                for (unsigned i=0;i<7 && i<h->history_count;i++)
                    put(a+4+4*i,h->reset_history[i]);
            } else {
                a[2]=h->analog_state;
                if (h->analog_state==2)
                    for (unsigned i=0;i<5;i++)
                        put(a+4+4*i,h->analog_sample[i]);
            }
        } else if (page>=17+3*XTI_COUNT) {
            unsigned chip=page-17-3*XTI_COUNT;
            if (!h->start_probe || !h->gate_probe || h->xti.mode!=CLOCK_BIAS)
                return PROFILE_RANGE;
            unsigned bit=1u<<chip;
            a[2]=(h->start_attempted & bit)!=0;
            a[3]=(h->start_valid & bit)!=0;
            if (a[3])
                for(unsigned i=0;i<7;i++)
                    put(a+4+4*i,h->start_domains[chip][i]);
        } else if (page>=15+3*XTI_COUNT) {
            if (!h->gate_probe || !h->timed_probe || h->xti.mode!=CLOCK_BIAS) return PROFILE_RANGE;
            a[2]=h->gates_valid;
            if (h->gates_valid)
                for(unsigned i=0;i<7;i++)
                    put(a+4+4*i,h->gates[(page-15-3*XTI_COUNT)*7+i]);
        } else if (page==14+3*XTI_COUNT) {
            if (!h->timed_probe || h->xti.mode!=CLOCK_BIAS) return PROFILE_RANGE;
            for(unsigned i=0;i<2;i++) {
                uint8_t *row=a+2+16*i;
                const struct timbre_cadence *c=&h->cadence[i];
                put(row,c->before_start); put(row+4,c->direct); put(row+8,c->after_filter);
                row[12]=c->status; row[13]=c->valid; row[14]=c->verified;
            }
        } else if (page==13+3*XTI_COUNT) {
            const struct timbre_follow *f=&h->follow;
            if(!f->quiet_us || !h->xti.mode) return PROFILE_RANGE;
            put(a+2,f->quiet_us);
            for(unsigned k=0;k<2;k++){
                uint8_t *row=a+6+14*k;
                put(row,f->gap[k]);
                row[4]=f->present[k]; row[5]=f->matched[k];
                memcpy(row+6,f->bytes[k],7);
                row[13]=f->rate_100us[k];
            }
        } else if (page==12+3*XTI_COUNT) {
            if(!h->audition_log[0]) return PROFILE_RANGE;
            memcpy(a+2,h->audition_log,sizeof h->audition_log);
        } else if (page>=9) {
            const struct xti_record *x = &h->xti;
            if (!x->mode) return PROFILE_RANGE;
            if (page==9) {
                a[2]=x->mode; a[3]=x->started; a[4]=x->polled;
                a[5]=x->first[0]; a[6]=x->first[1];
                put(a+8,x->attempted); put(a+12,x->valid);
                for (unsigned i=0;i<2;i++) {
                    put(a+16+8*i,x->first_us[i]); put(a+20+8*i,x->last_us[i]);
                }
            } else if (page==10+3*XTI_COUNT) {
                a[2]=x->mode; a[3]=x->protected_chips; a[4]=x->powered; a[5]=x->started;
                for (unsigned i=0;i<2;i++) {
                    uint8_t *q=a+6+10*i;
                    q[0]=x->reset_count[i];
                    for (unsigned j=0;j<6;j++) q[1+j]=x->reset[i][j];
                    q[7]=x->between[i]; q[8]=x->armed_status[i]; q[9]=x->status_reads[i];
                }
            } else if (page==11+3*XTI_COUNT) {
                a[2]=x->mode; a[3]=x->powered; a[4]=x->started;
                for (unsigned i=0;i<2;i++) {
                    put(a+5+8*i,x->start_us[i]); put(a+9+8*i,x->power_us[i]);
                }
            } else {
                unsigned phase=(page-10)/3, start=((page-10)%3)*8;
                if (!(x->valid & (1u<<phase))) return PROFILE_RANGE;
                for (unsigned i=0;i<8 && start+i<20;i++)
                    put(a+2+4*i,x->values[phase][start+i]);
            }
        } else if (page==8) {
            if (!h->bench_audio || !h->clock_tree_valid) return PROFILE_RANGE;
            for (unsigned i=0;i<8;i++) put(a+2+4*i,h->clock_tree[i]);
        } else if (page==7) {
            if (!h->bench_audio) return PROFILE_RANGE;
            put(a+2,h->service_context); put(a+6,h->gap_context);
            put(a+10,h->feedback_passes); put(a+14,h->feedback_peak);
            put(a+18,h->block_peak); put(a+22,h->underruns);
            put(a+26,h->fault_gap_us); put(a+30,h->last_context);
        } else if (page==6) {
            if (!h->bench_audio) return PROFILE_RANGE;
            memcpy(a+2,h->clock_probe,32);
        } else if (page==5) {
            if (!h->bench_audio) return PROFILE_RANGE;
            const struct timbre_publication *p=&h->publication;
            put(a+2,p->result); put(a+6,p->previous); put(a+10,p->current);
            put(a+14,p->checked); put(a+18,p->destination); put(a+22,p->before);
            put(a+26,p->after); put(a+30,p->blocks);
        } else if (page>=3) {
            if (h->hid_trace!=2 || !h->sample) return PROFILE_RANGE;
            uint32_t cycles=0;
            uint64_t ticks=0;
            a[0]=4;
            a[2]=(uint8_t)h->sample(h->sample_ctx,&cycles,&ticks);
            put(a+3,cycles);
            put(a+7,(uint32_t)ticks);
            put(a+11,(uint32_t)(ticks>>32));
        } else if (!page) {
            a[2]=h->stage; a[3]=h->chip; a[4]=h->samples; a[5]=h->alternate;
            memcpy(a+6,h->id,10);
            put(a+16,h->processor);put(a+20,h->trim[0]);put(a+24,h->trim[1]);
            put(a+28,h->last_command);a[32]=h->pll;a[33]=h->reason;
        } else if (page==1) {
            put(a+2,h->cycles);put(a+6,h->ticks);put(a+10,h->scale);put(a+14,h->wire_status);
            put(a+18,h->dma_position);put(a+22,h->blocks);put(a+26,h->elapsed);
            a[30]=h->dma;a[31]=h->disabled;a[32]=h->probe_error;a[33]=(uint8_t)(h->pads && !h->high_pads);
        } else {
            put(a+2,h->uncertain);put(a+6,h->coalesced);put(a+10,h->service);
            put(a+14,h->gap);put(a+18,h->missed);
            if (h->hid_trace) {
                a[0]=h->hid_trace==2 ? 4 : 3;
                a[22]=h->first_power; a[23]=h->setup_seen;
                put(a+24,h->first_cycles); put(a+28,h->first_ticks);
                a[32]=h->window; a[33]=h->timer_passes;
            } else if (h->bench_audio) {
                a[0]=2;
                a[22]=h->phase; a[23]=h->pair_fault; a[24]=h->shutdown;
                a[25]=h->release; a[26]=h->loss;
                put(a+27,h->high_pads);
            }
        }
        return PROFILE_OK;
    }
    if (op == OMEL_DIAG) {
        if (rev)
            return PROFILE_RANGE;
        struct timbre_diagnostics d = timbre_diagnostics(r);
        out[26] = (uint8_t)d.state;
        out[27] = (uint8_t)d.slot;
        out[28] = (uint8_t)d.eq_bypassed;
        out[29] = (uint8_t)d.muted;
        put(out + 30, d.active_revision);
        put(out + 34, d.rate);
        put(out + 38, d.clipped);
        put(out + 42, d.underruns);
        put(out + 46, d.overruns);
        /* The host volume from which this EQ gets no louder, in 0.01 dB below
         * the top. The flag tells it from the preamp of older firmware. */
        int top = (int)d.boost;
        if (s->editor && s->editor->loss)
            top += (int)*s->editor->loss - (int)timbre_loss(s->editor, *s->editor->loss);
        put(out + 50, 0x10000u | 50u * (unsigned)(top > 0 ? top : 0));
        /* Keep the original authoring and read-only reports byte exact. */
        if (s->editor) live_dsp(r,s->editor,out+56);
        return PROFILE_OK;
    }
    if (rev != current)
        return PROFILE_CONFLICT;
    if (op >= OMEL_SELECT && op <= OMEL_PERSONAL && s->editor) {
        if (s->pages)
            return PROFILE_BUSY;
        enum profile_status result = timbre_edit(s->editor, r, q, out);
        /* A reset must also replace what the next power-up would restore. */
        if (result == PROFILE_OK && op == OMEL_DEFAULTS && s->journal &&
            s->journal->reason != JOURNAL_READ_ONLY)
            s->journal->request = true;
        return result;
    }
    if (op == OMEL_READ_BANK) {
        memcpy(out + 26, s->stored[slot - 1] + 34 * page, 34);
        return PROFILE_OK;
    }
    if (op == OMEL_SAVE || op == OMEL_JOURNAL_GET) {
        const struct timbre_settings *head = s->settings;
        struct timbre_journal *j = s->journal;
        if (j) {
            head = j->head;
            if (!s->editor || s->storage)
                return PROFILE_STORAGE;
            j->update(j->owner);
        } else
        if (!s->storage || !s->settings)
            return PROFILE_STORAGE;
        if (op == OMEL_SAVE) {
            bool playing = r->state != IDLE;
            playing = playing && !j;
            if (s->pages || playing)
                return PROFILE_BUSY;
            if (!zeros(q + 31, 29) || q[30] > 100)
                return PROFILE_RANGE;
            if (word(q + 26) != head->generation)
                return PROFILE_CONFLICT;
            if (j) {
                if (slot != s->editor->selected || q[30] != s->editor->brightness)
                    return PROFILE_CONFLICT;
                if (j->reason == JOURNAL_READ_ONLY)
                    return PROFILE_STORAGE;
                /* Never while this transfer is open, and not before audio
                 * has stopped. The host asks again for the outcome. */
                if (j->state != JOURNAL_SAVED) {
                    j->request = true;
                    j->state = JOURNAL_PENDING;
                    j->reason = JOURNAL_WAITING;
                }
            } else
            {
                struct timbre_settings pending = {word(q + 26), (uint8_t)slot, q[30], false};
                enum settings_result result = settings_save(s->storage, &pending, s, r);
                if (result != SETTINGS_OK)
                    return result == SETTINGS_STALE ? PROFILE_CONFLICT : PROFILE_STORAGE;
                *s->settings = pending;
            }
        }
        put(out + 26, head->generation);
        out[30] = head->brightness;
        out[31] = head->slot;
        if (j) {
            out[32] = j->state;
            out[33] = j->reason;
        }
        return PROFILE_OK;
    }
    if (op >= OMEL_SCENE_SET && op <= OMEL_COST) {
        if (r->state != STREAMING || slot != r->slot || s->pages)
            return PROFILE_BUSY;
        struct timbre_space *m = &r->audio.space;
        if (m->measured) return PROFILE_BUSY;
        const struct space_path *p = &m->path[m->active];
        if (op == OMEL_SCENE_SET) {
            struct timbre_scene change;
            memcpy(&change, q + 26, SCENE_BYTES);
            if (!timbre_scene_valid(&change))
                return PROFILE_RANGE;
            if (!space_change(m, &change))
                return PROFILE_BUSY;
        } else if (op == OMEL_SCENE_GET) {
            memcpy(out + 26, &p->scene, SCENE_BYTES);
        } else {
            unsigned mean = space_ops(p, false), peak = space_ops(p, true);
            if (m->remaining) {
                mean += space_ops(&m->path[1 - m->active], false) + 14;
                peak += space_ops(&m->path[1 - m->active], true) + 14;
            }
            put(out + 26, m->remaining);
            put(out + 30, m->switches);
            put(out + 34, sizeof *m);
            put(out + 38, sizeof *r);
            put(out + 42, mean);
            put(out + 46, peak);
            put(out + 50, m->peak < 4095 ? (uint32_t)(m->peak * 1048576.0f) : UINT32_MAX);
            put(out + 54, r->audio.clipped);
            out[58] = (uint8_t)p->quality;
            out[59] = (uint8_t)r->audio.fault;
        }
        return PROFILE_OK;
    }
    if (r->state != IDLE && !s->editor)
        return PROFILE_BUSY;
    if (op == OMEL_ABORT)
        return PROFILE_OK;
    if (op == OMEL_STAGE) {
        if (s->next > 255)
            return PROFILE_BUSY; /* no room for commit */
        if (page != s->pages || (page && (s->slot != slot || s->revision != rev)))
            return PROFILE_ORDER;
        if (page == 2 && s->staging[6] != 1)
            return PROFILE_ORDER;
        if (!page)
            memset(s->staging, 0, sizeof s->staging);
        s->slot = slot;
        s->revision = rev;
        memcpy(s->staging + 34 * page, q + 26, 34);
        ++s->pages;
        return PROFILE_OK;
    }
    if (op != OMEL_COMMIT)
        return PROFILE_UNKNOWN;
    if (s->pages != (s->staging[6] == 1 ? 3u : 2u) || slot != s->slot || rev != s->revision)
        return PROFILE_ORDER;
    if (!commit(s, r))
        return PROFILE_RANGE;
    put(out + 20, current + 1);
    return PROFILE_OK;
}

static bool profile_response(struct timbre_profiles *s, struct timbre_runtime *r, const uint8_t *q,
                           size_t n, uint8_t out[64])
{
    if (!s || !r || !out)
        return false;
    if (!q || n != 64 || q == out || (r->state != IDLE && r->state != STREAMING))
        goto invalid;
    if (q[8] == OMEL_HELLO) {
        /* New clients generate independent tokens, without ordering. */
        if ((s->next && !memcmp(q + 9, s->token, 8)) || zeros(q + 9, 8) || !timbre_hello_fields(q, n, out))
            goto invalid;
        s->pages = 0;
        memset(s->staging, 0, sizeof s->staging);
        memcpy(s->token, q + 9, 8);
        s->next = 1;
        out[20] = (s->storage && s->settings) ? 7 : 3; /* synthetic endpoint capability */
    } else {
        uint8_t crc[4];
        timbre_report_crc(q + 1, crc);
        if (!s->next || s->next > 255 || memcmp(q, "\007OMEL\0\0\001", 8) ||
            q[8] < OMEL_READ_BANK || q[8] >= 128 || memcmp(q + 9, s->token, 8) ||
            q[17] != s->next || q[24] != (r->identity.pid == 0x126 ? UAC2 : UAC1) || q[25] ||
            memcmp(crc, q + 60, 4))
            goto invalid;
        ++s->next;
        memcpy(out, q, 26);
        memset(out + 26, 0, 34);
        out[8] |= 128;
        out[25] = (uint8_t)command(s, r, q, out);
        if (s->next == 256 || out[25] || q[8] == OMEL_COMMIT || q[8] == OMEL_ABORT)
            s->pages = 0;
    }
    return true;
invalid:
    /* Another program's report must not discard a staged upload. */
    if (!q || n != 64 || !memcmp(q + 9, s->token, 8))
        s->pages = 0;
    return false;
}

/* Read the committed runtime bank, including profiles supplied by the board
 * rather than uploaded through the simulator's separate authoring tools. */
static void pack_half(uint8_t *p, int x)
{
    p[0] = (uint8_t)x;
    p[1] = (uint8_t)((unsigned)x >> 8);
}

static int rounded(float x)
{
    return (int)(x + (x < 0 ? -0.5f : 0.5f));
}

/* Only control commands and saving need this. Keep it in flash. */
#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
bool timbre_encode(const struct timbre_profile *v, uint8_t p[PROFILE_BYTES])
{
    if (!timbre_profile_valid(v))
        return false;
    memset(p, 0, PROFILE_BYTES);
    p[0] = (uint8_t)v->count;
    p[1] = (uint8_t)((v->eq ? 1 : 0) | (v->spatial ? 2 : 0));
    pack_half(p + 2, rounded(v->preamp_db * 100));
    pack_half(p + 4, rounded(v->crossfeed * 10000));
    for (unsigned i = 0; i < v->count; ++i) {
        const struct timbre_band *b = &v->bands[i];
        pack_half(p + 8 + 6 * i, rounded(b->hz) | (b->shape == TIMBRE_LOW_SHELF ? 32768 : 0));
        pack_half(p + 10 + 6 * i,
                  rounded(b->q * 1000) | (b->shape == TIMBRE_HIGH_SHELF ? 32768 : 0));
        pack_half(p + 12 + 6 * i, rounded(b->db * 100));
    }
    memcpy(p + 68, &v->scene, SCENE_BYTES);
    p[6] = (uint8_t)!zeros(p + 68, SCENE_BYTES);
    return true;
}
bool timbre_encode_banks(struct timbre_profiles *s, const struct timbre_runtime *r)
{
    for (unsigned i = 0; i < TIMBRE_SLOTS; ++i)
        if (!timbre_encode(&r->bank.user[i].profile, s->stored[i]))
            return false;
    return true;
}

#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
static bool replace(struct timbre_service *s, struct timbre_runtime *r, unsigned slot,
                    const uint8_t raw[PROFILE_BYTES], bool eq)
{
    struct timbre_profile v;
    if (!timbre_decode(&v, raw))
        return false;
    for (unsigned i = 0; eq && v.eq && i < v.count; ++i)
        if (v.bands[i].db + v.preamp_db > 0)
            return false;
    if (!same_profile(&v, &r->bank.user[slot - 1].profile)) {
        if (!timbre_commit(&r->bank, slot, r->bank.user[slot - 1].revision, &v))
            return false;
        memcpy(s->session.stored[slot - 1], raw, PROFILE_BYTES);
        if (s->editor->selected == slot)
            s->editor->refresh = true;
    }
    return true;
}

#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
static bool present(const struct timbre_service *s, const struct timbre_runtime *r, unsigned slot,
                    uint8_t raw[PROFILE_BYTES])
{
    return s->editor && slot && slot <= TIMBRE_SLOTS && timbre_encode(&r->bank.user[slot - 1].profile, raw);
}

#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
bool timbre_replace_eq(struct timbre_service *s, struct timbre_runtime *r, unsigned slot,
                       const uint8_t eq[68])
{
    uint8_t raw[PROFILE_BYTES];
    if (eq[0] > TIMBRE_BANDS || eq[1] > 1 || !present(s, r, slot, raw))
        return false;
    raw[0] = eq[0];
    raw[1] = (uint8_t)((raw[1] & 2) | eq[1]);
    memcpy(raw + 2, eq + 2, 2);
    memcpy(raw + 8, eq + 8, 60);
    return replace(s, r, slot, raw, true);
}

#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
bool timbre_switch_eq(struct timbre_service *s, struct timbre_runtime *r, unsigned slot, bool on)
{
    uint8_t raw[PROFILE_BYTES];
    if (!present(s, r, slot, raw))
        return false;
    raw[1] = (uint8_t)((raw[1] & 2) | on);
    return replace(s, r, slot, raw, true);
}

#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
bool timbre_replace_scene(struct timbre_service *s, struct timbre_runtime *r, unsigned slot,
                          const uint8_t p[3 + SCENE_BYTES])
{
    uint8_t raw[PROFILE_BYTES];
    if ((p[0] & ~(2u | TIMBRE_KEEP_STEREO)) || !present(s, r, slot, raw))
        return false;
    if (!(p[0] & TIMBRE_KEEP_STEREO)) {
        raw[1] = (uint8_t)((raw[1] & 1) | p[0]);
        memcpy(raw + 4, p + 1, 2);
    } else if (p[0] != TIMBRE_KEEP_STEREO || p[1] || p[2])
        return false;
    memcpy(raw + 68, p + 3, SCENE_BYTES);
    raw[6] = (uint8_t)!zeros(raw + 68, SCENE_BYTES);
    return replace(s, r, slot, raw, false);
}

#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
bool timbre_reset(struct timbre_service *s, struct timbre_runtime *r)
{
    static const uint8_t flat[PROFILE_BYTES];
    if (!s->editor)
        return false;
    for (unsigned slot = 1; slot <= TIMBRE_SLOTS; ++slot)
        if (!replace(s, r, slot, flat, false))
            return false;
    timbre_editor_reset(s->editor);
    timbre_keep(s->editor, r);
    return true;
}

void timbre_expire(struct timbre_service *s)
{
    if (s->session.next) {
        memcpy(s->retired[s->cursor], s->session.token, 8);
        s->cursor = (s->cursor + 1) % OMEL_HISTORY;
    }
    memset(&s->session, 0, sizeof s->session);
    s->cached = false;
}

bool timbre_report(struct timbre_service *s, struct timbre_runtime *r, uint32_t now,
                   const uint8_t *q, size_t n, uint8_t out[64])
{
    if (!s || !r || !q || !out || q == out || n != 64 ||
        (r->state != IDLE && r->state != STREAMING))
        return false;
    struct timbre_profiles *session = &s->session;
    if (session->next && now - s->last_ms >= OMEL_IDLE_MS)
        timbre_expire(s);
    /* Reject stale replies and operations if the class identity changes. */
    if ((r->identity.pid != 0x126 && r->identity.pid != 0x127) ||
        (session->next && session->attached_pid != r->identity.pid))
        return false;
    /* A repeated transaction gets exactly its original snapshot. */
    if (s->cached && !memcmp(q, s->last, 64)) {
        memcpy(out, s->reply, 64);
        return true;
    }
    if (q[8] == OMEL_HELLO) {
        if (!timbre_hello_fields(q, n, out) || zeros(q + 9, 8) || !memcmp(session->token, q + 9, 8))
            return false;
        for (unsigned i = 0; i < OMEL_HISTORY; ++i)
            if (!memcmp(s->retired[i], q + 9, 8))
                return false;
        timbre_expire(s);
        memcpy(session->token, q + 9, 8);
        session->next = 1;
        out[20] = OMEL_READ;
        session->hardware=s->hardware;
        session->download=s->download;
        session->coax=s->coax;
        session->attached_pid=r->identity.pid;
        session->classes=s->classes;
        if (s->editor && !s->read_only) {
            session->editor = s->editor;
            session->storage = s->editor->storage;
            session->settings = s->editor->settings;
            out[20] |= OMEL_EDIT;
            if (r->identity.pid == 0x127 && session->download)
                out[20] |= OMEL_ADAPTIVE_ROM;
            session->capture=s->capture;
            if (session->capture) out[20] |= OMEL_CAPTURE;
            if (session->storage && session->settings)
                out[20] |= OMEL_JOURNAL;
            if (s->journal && !session->storage && !session->settings) {
                session->journal=s->journal;
                out[20] |= OMEL_JOURNAL;
            }
        }
    } else {
        /* Require the same editable ROM binding that the handshake advertised. */
        if (q[8] == OMEL_DOWNLOADER && (s->read_only ||
            !s->editor || s->editor != session->editor || !s->download ||
            s->download != session->download))
            return false;
        if (q[8] != OMEL_READ_BANK && q[8] != OMEL_DIAG && !(q[8]==OMEL_HARDWARE && s->hardware) &&
            !(q[8]==OMEL_CLOCK_CASE && s->hardware && s->hardware->select_clock) &&
            !(q[8]==OMEL_MIC && !s->read_only && s->editor && s->editor==session->editor &&
              s->capture && session->capture==s->capture) &&
            !(q[8]==OMEL_UAC && !s->read_only && s->editor && s->editor==session->editor &&
              s->classes && s->classes==session->classes) &&
            !(q[8]==OMEL_SPDIF && s->coax && s->coax==session->coax &&
              s->editor && s->editor==session->editor && !s->read_only) &&
            !(q[8]==OMEL_DOWNLOADER && s->download) &&
            (s->read_only || !s->editor || q[8] < OMEL_STAGE || q[8] > OMEL_PERSONAL))
            return false;
        if ((q[8]==OMEL_SAVE || q[8]==OMEL_JOURNAL_GET) &&
            (s->journal!=session->journal || session->editor!=s->editor))
            return false;
        if (q[8] == OMEL_SAVE && !timbre_encode_banks(session, r))
            return false;
        unsigned slot = q[18];
        if (q[8] == OMEL_READ_BANK && slot && slot <= TIMBRE_SLOTS &&
            !timbre_encode(&r->bank.user[slot - 1].profile, session->stored[slot - 1]))
            return false;
        if (!profile_response(session, r, q, n, out))
            return false;
        if (q[8] == OMEL_DIAG && !out[25]) {
            unsigned total = r->audio.attenuation + s->converter_loss;
            out[54] = (uint8_t)(total > 254 ? 254 : total);
            out[55] = (uint8_t)(r->state != STREAMING || r->audio.gain == 0);
        }
    }
    /* Seal once, including service capabilities or live attenuation. */
    timbre_report_crc(out + 1, out + 60);
    memcpy(s->last, q, 64);
    memcpy(s->reply, out, 64);
    s->cached = true;
    s->last_ms = now;
    return true;
}
