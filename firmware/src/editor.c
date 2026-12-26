// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/service.h"
#include "pcm_scale.h"
#include <string.h>

/* Proposed offline OMEL editor. Never configures hardware. */
void timbre_editor_defaults(struct timbre_editor *e)
{
    const struct timbre_editor defaults = {.health = e->health,
                                           .converter_options = e->converter_options,
                                           .range_mask = e->range_mask,
                                           .serial_descriptor = e->serial_descriptor,
                                           .storage = e->storage,
                                           .settings = e->settings,
                                           .loss = e->loss,
                                           .mute = e->mute,
                                           .selected = 1,
                                           .brightness = 25,
                                           .dre = true,
                                           .steps = 120,
                                           .balance = 12,
                                           .width = 100,
                                           .speakers = 1,
                                           .names = {"USER1", "USER2", "USER3"}};
    *e = defaults;
    for (unsigned i = 0; i < 3; ++i)
        e->listen[i].eq = 100;
}

#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
void timbre_editor_reset(struct timbre_editor *e)
{
    static const uint8_t value[] = {1, 120, 12, 0, 1, 100, 0, 0, 0, 0, 0};
    uint8_t *const field[] = {&e->selected, &e->steps, &e->balance, &e->local_keys, &e->speakers,
                              &e->width, &e->feed, &e->spatial, &e->bypass, &e->reference, &e->genre};
    _Static_assert(sizeof value == sizeof field / sizeof *field, "one value each");
    bool changed = false;
    for (unsigned i = 0; i < sizeof value; ++i) {
        changed |= *field[i] != value[i];
        *field[i] = value[i];
    }
    for (unsigned i = 0; i < TIMBRE_SLOTS; ++i) {
        const struct timbre_listen listen = {.eq = 100};
        const uint8_t name[8] = {'U', 'S', 'E', 'R', (uint8_t)('1' + i)};
        /* Only the first slot is heard afterwards. */
        changed |= !i && (e->bank[0].mode || memcmp(&e->listen[0], &listen, sizeof listen));
        e->listen[i] = listen;
        e->bank[i] = (struct measured_choice){0};
        e->strength[i] = 0;
        memset(e->tuning[i], 0, sizeof e->tuning[i]);
        memcpy(e->names[i], name, sizeof name);
    }
    e->brightness = 25;
    e->filter = 0;
    e->class_ab = e->high_range = false;
    e->dre = true;
    if (changed)
        e->refresh = true;
}

static bool blank(const uint8_t *p, unsigned n)
{
    for (unsigned i = 0; i < n; ++i)
        if (p[i])
            return false;
    return true;
}
static void put(uint8_t *p, uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(value >> (8 * i));
}

enum { GENRE_MASK = 512 };
static enum profile_status globals(struct timbre_editor *e, const uint8_t *p, uint8_t *out)
{
    /* Zero mask is read-only. Validate the entire update first. */
    uint8_t v[] = {e->steps, e->balance, e->local_keys, e->speakers, e->width,
                   e->feed,  e->spatial, e->bypass,     e->reference};
    unsigned mask = p[0] + 256u * p[1];
    uint8_t genre = e->genre;
    if (mask == GENRE_MASK) {
        if (!blank(p+2,9) || p[11] > TIMBRE_GENRES || !blank(p+12,22))
            return PROFILE_RANGE;
        genre = p[11];
        v[7] = 0;
    } else if (mask > 511 || !blank(p + 11, 23))
        return PROFILE_RANGE;
    unsigned changed = 0;
    for (unsigned i = 0; i < 9; ++i) {
        if (mask & (1u << i)) {
            if (v[i] != p[2 + i])
                changed |= 1u << i;
            v[i] = p[2 + i];
        } else if (p[2 + i])
            return PROFILE_RANGE;
    }
    if ((v[0] != 60 && v[0] != 120) || v[1] > 24 || v[2] > 1 || v[3] > 1 || v[4] > 200 ||
        v[5] > 3 || v[6] > 3 || v[7] > 1 || v[8] > 2)
        return PROFILE_RANGE;
    if (mask) {
        e->steps = v[0];
        e->balance = v[1];
        e->local_keys = v[2];
        e->speakers = v[3];
        e->width = v[4];
        e->feed = v[5];
        e->spatial = v[6];
        if (mask & 128)
            genre = 0;
        if (genre != e->genre || e->bypass != v[7])
            e->refresh = true;
        e->genre = genre;
        e->bypass = v[7];
        e->reference = v[8];
        if ((mask & 1) && e->steps == 60 && (*e->loss & 1))
            ++*e->loss;
        if (changed & 0x1fa)
            e->refresh = true;
    }
    memcpy(out, v, sizeof v);
    out[9]=e->genre;
    out[10]=TIMBRE_GENRES;
    return PROFILE_OK;
}

enum profile_status timbre_edit(struct timbre_editor *e, struct timbre_runtime *r, const uint8_t *q,
                                uint8_t *out)
{
    unsigned op = q[8], slot = q[18];
    const uint8_t *p = q + 26;
    uint8_t *a = out + 26;
    if (!e || !e->loss || !e->mute || !slot || slot > 3)
        return PROFILE_RANGE;
    if (op == OMEL_NAME && p[0] == 2) {
        /* Shares the operation for names. 0 asks, 1 saves what plays as this
         * slot. Read the revisions again afterwards. */
        if (memcmp(p + 1, "KEEP", 4) || p[5] > 1 || !blank(p + 6, 28) ||
            (p[5] && !timbre_store(e, r, slot)))
            return PROFILE_RANGE;
        const uint8_t now[] = {1, timbre_changed(e, r), e->selected,
                               VERSION_MAJOR, VERSION_MINOR, VERSION_PATCH};
        memcpy(a, now, sizeof now);
        return PROFILE_OK;
    }
    if (op == OMEL_PERSONAL) {
        if (p[0] > 1 || !blank(p + 25, 9) || (!p[0] && !blank(p + 1, 24)))
            return PROFILE_RANGE;
        uint8_t *tuning = e->tuning[slot - 1];
        if (p[0]) {
            if (!personal_valid(p + 1))
                return PROFILE_RANGE;
            if (e->selected == slot && e->bank[slot - 1].mode == M_LAB24 &&
                memcmp(tuning, p + 1, 24))
                e->refresh = true;
            memcpy(tuning, p + 1, 24);
        }
        memcpy(a, tuning, 24);
        return PROFILE_OK;
    }
    if (op == OMEL_MEASURED) {
        struct measured_choice *choice = &e->bank[slot - 1];
        _Static_assert(sizeof *choice == 7, "wire format");
        bool active = r->state == STREAMING && slot == r->slot;
        struct timbre_space *s = &r->audio.space;
        struct measured *m = &s->path[0].binaural;
        if (p[0] > 1 || !blank(p + 8, 26) || (!p[0] && !blank(p + 1, 7)))
            return PROFILE_RANGE;
        if (p[0]) {
            struct measured_choice next;
            memcpy(&next, p + 1, 7);
            if (!measured_valid(next))
                return PROFILE_RANGE;
            /* Disabled choices have no audible fields. A new off record
             * can still update the stored version and future defaults. */
            if ((choice->mode || next.mode) && memcmp(choice, &next, sizeof next)) {
                if (active && s->measured && !e->refresh && measured_change(m, next, e->speakers != 0))
                    ++s->switches;
                else if (slot == e->selected)
                    e->refresh = true;
            }
            *choice = next;
        }
        memcpy(a, choice, 7);
        a[0] = KEMAR_VERSION;
        a[7] = active && s->measured ? (uint8_t)m->mode : 0;
        a[8] = active && s->measured ? (uint8_t)m->latency : 0;
        a[9] = !active                                     ? 1
               : e->refresh                                ? 2
               : !choice->mode                             ? 0
               : !s->measured || !m->mode                  ? 3
               : measured_transitioning(m)                 ? 4
               : m->mode == M_DRY && choice->mode != M_DRY ? 5
                                                           : 0;
        put(a + 10, r->audio.rate);
        if (active && s->measured)
            put(a + 14, m->attacks);
        put(a + 18, r->audio.clipped);
        return PROFILE_OK;
    }
    if (op == OMEL_NAME) {
        if (p[0] > 1 || !blank(p + 9, 25) || (!p[0] && !blank(p + 1, 8)))
            return PROFILE_RANGE;
        if (p[0]) {
            if (!p[1])
                return PROFILE_RANGE;
            for (unsigned i = 1; i <= 8; ++i) {
                if (!p[i]) {
                    if (!blank(p + i, 9 - i))
                        return PROFILE_RANGE;
                    break;
                }
                if (p[i] < 32 || p[i] > 126 || (p[i] >= 'a' && p[i] <= 'z'))
                    return PROFILE_RANGE;
            }
            memcpy(e->names[slot - 1], p + 1, 8);
        }
        memcpy(a, e->names[slot - 1], 8);
        return PROFILE_OK;
    }
    if (op == OMEL_GLOBALS) {
        if (p[1]==2 && slot!=1) return PROFILE_RANGE;
        return globals(e, p, a);
    }
    if (op == OMEL_TIMING) {
        const struct timbre_health *h = e->health;
        if (!h || !h->timer_scale)
            return PROFILE_UNKNOWN;
        a[0] = 1;
        put(a + 1, h->timer_scale);
        put(a + 5, h->max_service);
        put(a + 9, h->max_gap);
        put(a + 13, h->max_transition);
        put(a + 17, h->deadline_misses);
        put(a + 21, h->timed_passes);
        return PROFILE_OK;
    }
    if (op == OMEL_HEALTH) {
        const struct timbre_health *health = e->health;
        if (!health)
            return PROFILE_UNKNOWN;
        a[0] = 1;
        a[1] = health->configuration;
        a[2] = health->alternate;
        a[3] = health->ownership;
        put(a + 4, health->generation);
        put(a + 8, health->uncertain_status);
        put(a + 12, health->lost_keys);
        put(a + 16, health->feedback_busy);
        put(a + 20, health->feedback_invalid);
        if (health->pair_phase || health->pair_fault) {
            a[0] = 2;
            a[24] = health->pair_phase;
            a[25] = health->pair_fault;
            a[26] = health->pair_addr;
            a[27] = health->pair_last;
            put(a + 28, health->pair_reg);
            a[32] = (uint8_t)health->pair_count;
            a[33] = (uint8_t)(health->pair_count >> 8);
        }
        return PROFILE_OK;
    }
    if (op == OMEL_METERS) {
        put(a, e->frames);
        put(a + 4, e->peaks[0]);
        put(a + 8, e->peaks[1]);
        put(a + 12, r->audio.malformed);
        put(a + 16, r->audio.space.switches);
        a[20] = (uint8_t)r->route;
        a[21] = (uint8_t)(r->state == STREAMING && !e->refresh);
        a[22] = (uint8_t)e->refresh;
        if (e->health) {
            a[23] = e->health->phase;
            a[24] = e->health->reason;
            a[25] = e->health->detail;
            put(a + 26, e->health->incidents);
            put(a + 30, e->health->missed);
        }
        return PROFILE_OK;
    }
    if (op == OMEL_DEFAULTS) {
        if (r->state != IDLE)
            return PROFILE_BUSY;
        if (memcmp(p, "DEFAULTS", 8) || !blank(p + 20, 14))
            return PROFILE_RANGE;
        for (unsigned i = 0; i < 3; ++i) {
            uint32_t rev = r->bank.user[i].revision;
            if (rev == UINT32_MAX)
                return PROFILE_RANGE;
            for (unsigned j = 0; j < 4; ++j)
                if (p[8 + i * 4 + j] != (uint8_t)(rev >> (8 * j)))
                    return PROFILE_CONFLICT;
        }
        for (unsigned i = 0; i < 3; ++i) {
            r->bank.user[i].profile = (struct timbre_profile){0};
            ++r->bank.user[i].revision;
        }
        timbre_editor_defaults(e);
        timbre_keep(e, r);
        /* The host owns mute and may never repeat it. Quiet, not silent. */
        if (*e->loss < 80)
            *e->loss = 80;
        put(out + 20, r->bank.user[slot - 1].revision);
        return PROFILE_OK;
    }
    if (op == OMEL_LISTEN) {
        struct timbre_listen *l = &e->listen[slot - 1];
        _Static_assert(sizeof *l == 6, "listen record");
        if (p[0] > 1 || !blank(p + 7, 27) || (!p[0] && !blank(p + 1, 6)))
            return PROFILE_RANGE;
        if (p[0]) {
            unsigned mode = p[1], strength = p[2];
            if (mode > 14 || strength > 100 || strength % 20 || p[3] > 120 ||
                (mode <= 1 ? strength != 0 : !strength) || (mode >= 12 && strength != 100))
                return PROFILE_RANGE;
            for (unsigned j = 4; j <= 6; ++j)
                if (p[j] > 100 || p[j] % 20)
                    return PROFILE_RANGE;
            if (e->selected == slot && memcmp(l, p + 1, 6))
                e->refresh = true;
            memcpy(l, p + 1, 6);
        }
        memcpy(a, l, 6);
        return PROFILE_OK;
    }
    if (op == OMEL_SELECT) {
        if (!timbre_load(e, r, slot))
            return PROFILE_RANGE;
    } else if (op == OMEL_UPDATE_PREFS) {
        unsigned fields = p[0];
        if (fields == 64) {
            /* High range requires a board grant and an explicit request.
             * Never raise range via profile selection or restore. */
            if (slot != 1 || !blank(p+1,6) || p[7]>1 || !blank(p+8,26) ||
                (e->range_mask != 1 && e->range_mask != 3) ||
                !(e->range_mask & (1u << p[7])))
                return PROFILE_RANGE;
            e->high_range = p[7]!=0;
        } else if (fields == 32) {
            if (!(e->converter_options & 32) || !blank(p+1,5) || p[6]>4 || !blank(p+7,27))
                return PROFILE_RANGE;
            e->filter = p[6];
        } else if (!fields || fields > 31 || p[1] > 120 || p[2] > 1 || p[3] > 100 || p[4] > 1 ||
            p[5] > 1 || !blank(p + 6, 28) || (e->steps == 60 && (p[1] & 1)))
            return PROFILE_RANGE;
        for (unsigned i = 0; i < 5; ++i)
            if (!(fields & (1u << i)) && p[1 + i])
                return PROFILE_RANGE;
        if (fields & 1)
            *e->loss = p[1];
        if (fields & 2)
            *e->mute = p[2] != 0;
        if (fields & 4)
            e->brightness = p[3];
        if (fields & 8)
            e->class_ab = p[4] != 0;
        if (fields & 16)
            e->dre = p[5] != 0;
    } else if (op != OMEL_PREFS)
        return PROFILE_UNKNOWN;
    a[0] = e->selected;
    a[1] = *e->loss;
    a[2] = (uint8_t)*e->mute;
    a[3] = e->brightness;
    a[4] = (uint8_t)e->class_ab;
    a[5] = (uint8_t)e->dre;
    /* Match against the settings latched at the last muted setup.
     * A staged edit cannot claim live readback until a matching start. */
    a[6] = e->converter_options;
    a[7] = e->converter_running ? (uint8_t)(e->converter_options &
        ((e->live_filter==e->filter ? 32 : 0) | (e->live_supply_ab==e->class_ab ? 8 : 0))) : 0;
    a[8] = e->filter;
    /* One-based running values keep a zero extension compatible with
     * old readers and distinguish a pending choice from a muted stop. */
    a[12] = e->converter_running && (e->converter_options & 32)
                ? (uint8_t)(1 + e->live_filter) : 0;
    a[13] = e->converter_running && (e->converter_options & 8)
                ? (uint8_t)(1 + e->live_supply_ab) : 0;
    /* Byte 59 records command completion only. Undocumented DRE fields
     * have no verified readback and must never set the applied mask. */
    a[33] = e->converter_running && (e->converter_options & 16)
                ? (uint8_t)(1 + e->commanded_dre) : 0;
    /* S1 identifies a supported empty serial separately from old firmware.
     * Report only the actual USB descriptor, never pending profile edits. */
    const uint8_t *s = e->serial_descriptor;
    if (s && s[0] <= 16) {
        unsigned n = s[0];
        unsigned i = 0;
        while (i < n && s[1+i] >= 33 && s[1+i] <= 126)
            ++i;
        if (i == n) {
            a[14] = 'S';
            a[15] = 1;
            a[16] = (uint8_t)n;
            for (i = 0; i < n; ++i)
                a[17+i] = s[1+i];
        }
    }
    if (e->range_mask) {
        a[9] = e->range_mask;
        a[10] = (uint8_t)e->high_range;
        a[11] = e->converter_running ? (e->live_high_range ? 2 : 1) : 0;
    }
    return PROFILE_OK;
}

#ifdef __riscv
#define SETUP __attribute__((noinline, section(".text.session_setup")))
#else
#define SETUP
#endif
static unsigned mapped(const struct timbre_editor *e, unsigned host)
{
    int level = (int)host + (host >= e->range_pivot ? e->range_trim :
                             e->range_trim * (int)host / e->range_pivot);
    return level < 0 ? 0 : level > 254 ? 254 : (unsigned)level;
}
SETUP
unsigned timbre_output_loss(struct timbre_editor *e, unsigned host)
{
    unsigned old = e->range_seen;
    if (host == old)
        return mapped(e, host);
    e->range_seen = (uint8_t)host;
    if (e->range_held) {
        int held = e->range_held - 1, gap = held - (int)host;
        bool lower = held > (int)old;
        /* Only our own key presses are absorbed. A larger move is the
         * listener reaching for the volume. */
        if (e->range_presses && lower == (host > old) &&
            (lower ? gap >= -RANGE_STEP : gap <= RANGE_STEP)) {
            e->range_trim = (int16_t)gap;
            e->range_pivot = (uint8_t)host;
            return mapped(e, host);
        }
        e->range_held = 0;
    }
    /* Switched near the top. Make room once the host volume is lower. */
    if (e->range_trim > 0 && e->range_pivot < RANGE_STEP && host > e->range_pivot)
        e->range_pivot = (uint8_t)(host < RANGE_STEP ? host : RANGE_STEP);
    return mapped(e, host);
}
SETUP
void timbre_range(struct timbre_editor *e, unsigned host)
{
    if (e->range_aligned == e->high_range)
        return;
    int level = (int)timbre_loss(e, host) + (e->high_range ? RANGE_STEP : -RANGE_STEP);
    level = level < 0 || host > 254 ? 0 : level > 254 ? 254 : level;
    e->range_aligned = e->high_range;
    e->range_trim = (int16_t)(level - (int)host);
    e->range_pivot = e->range_seen = e->range_from = (uint8_t)host;
    e->range_held = (int16_t)(e->range_trim ? level + 1 : 0);
    e->range_presses = 0;
    e->range_ms = 0;
}
SETUP
unsigned timbre_range_key(struct timbre_editor *e, unsigned host, bool ready, uint32_t now)
{
    enum { SETTLE_MS = 500, MOST = 12 };
    if (!e->range_held)
        return MEDIA_NONE;
    bool moved = host != e->range_seen;
    (void)timbre_output_loss(e, host);
    if (!ready || moved || !e->range_ms) {
        e->range_ms = now ? now : 1;
        return MEDIA_NONE;
    }
    if (now - e->range_ms < SETTLE_MS || !e->range_held)
        return MEDIA_NONE;
    int gap = e->range_held - 1 - (int)host;
    int step = (int)host - e->range_from;
    unsigned left = (unsigned)(gap < 0 ? -gap : gap), last = (unsigned)(step < 0 ? -step : step);
    /* Stop at the nearest step, or when the host does not follow. */
    if (left <= 1 || e->range_presses >= MOST ||
        (e->range_presses && (!last || 2 * left <= last || (step > 0) != (gap > 0)))) {
        e->range_held = 0;
        return MEDIA_NONE;
    }
    e->range_from = (uint8_t)host;
    e->range_ms = now ? now : 1;
    ++e->range_presses;
    return gap > 0 ? MEDIA_DOWN : MEDIA_UP;
}
struct timbre_kept timbre_saved;
SETUP
void timbre_profile_copy(struct timbre_kept *k, const struct timbre_editor *e,
                         const struct timbre_runtime *r, unsigned slot)
{
    unsigned i = slot - 1;
    _Static_assert(sizeof *k == PROFILE_BYTES + 45, "bytes only");
    memset(k, 0, sizeof *k);
    (void)timbre_encode(&r->bank.user[i].profile, k->wire);
    memcpy(k->name, e->names[i], sizeof k->name);
    memcpy(k->listen, &e->listen[i], sizeof k->listen);
    /* Without a soundstage the other fields mean nothing. */
    if (e->bank[i].mode)
        memcpy(k->bank, &e->bank[i], sizeof k->bank);
    memcpy(k->tuning, e->tuning[i], sizeof k->tuning);
}
SETUP
void timbre_keep(const struct timbre_editor *e, const struct timbre_runtime *r)
{
    timbre_profile_copy(&timbre_saved, e, r, e->selected);
}
SETUP
bool timbre_changed(const struct timbre_editor *e, const struct timbre_runtime *r)
{
    struct timbre_kept now;
    timbre_profile_copy(&now, e, r, e->selected);
    return memcmp(&now, &timbre_saved, sizeof now) != 0;
}
SETUP
static bool put_profile(struct timbre_editor *e, struct timbre_runtime *r, unsigned slot,
                        const struct timbre_kept *k)
{
    unsigned i = slot - 1;
    struct timbre_kept old;
    struct timbre_profile v;
    timbre_profile_copy(&old, e, r, slot);
    if (memcmp(old.wire, k->wire, sizeof old.wire) &&
        (!timbre_decode(&v, k->wire) || !timbre_commit(&r->bank, slot, r->bank.user[i].revision, &v)))
        return false;
    memcpy(e->names[i], k->name, sizeof k->name);
    memcpy(&e->listen[i], k->listen, sizeof k->listen);
    memcpy(&e->bank[i], k->bank, sizeof k->bank);
    memcpy(e->tuning[i], k->tuning, sizeof k->tuning);
    /* The remembered strength belongs to the sound that was replaced. */
    if (memcmp(&old, k, sizeof old))
        e->strength[i] = 0;
    return true;
}
SETUP
bool timbre_load(struct timbre_editor *e, struct timbre_runtime *r, unsigned slot)
{
    bool changed = timbre_changed(e, r);
    if (changed && !put_profile(e, r, e->selected, &timbre_saved))
        return false;
    if (changed || e->selected != slot || e->bypass || e->genre || !timbre_slot_current(r, slot))
        e->refresh = true;
    e->selected = (uint8_t)slot;
    e->bypass = e->genre = 0;
    timbre_keep(e, r);
    return true;
}
SETUP
bool timbre_store(struct timbre_editor *e, struct timbre_runtime *r, unsigned slot)
{
    if (slot != e->selected) {
        struct timbre_kept now;
        timbre_profile_copy(&now, e, r, e->selected);
        memcpy(now.name, e->names[slot - 1], sizeof now.name);
        /* Both must fit before either changes. */
        if (r->bank.user[slot - 1].revision == UINT32_MAX ||
            r->bank.user[e->selected - 1].revision == UINT32_MAX ||
            !put_profile(e, r, slot, &now) || !put_profile(e, r, e->selected, &timbre_saved))
            return false;
        /* The same sound from another slot. */
        e->selected = (uint8_t)slot;
        e->refresh = true;
    }
    timbre_keep(e, r);
    return true;
}
SETUP
struct measured_choice timbre_renderer(const struct timbre_editor *e, unsigned slot)
{
    if (!timbre_uses_reference(e, slot))
        return e->bank[slot - 1];
    return (struct measured_choice){KEMAR_VERSION, e->reference == 1 ? M_NATURAL : M_WIDE,
                                    100, e->listen[0].trim_tenths, 100, 100, 100};
}
SETUP
bool timbre_step_mode(struct timbre_editor *e, unsigned slot, enum timbre_step step)
{
    static const uint8_t modes[] = {M_DRY, M_30, M_3D};
    const struct timbre_listen *l = &e->listen[slot - 1];
    struct measured_choice *m = &e->bank[slot - 1], next = *m;
    if (step == STEP_NEXT) {
        unsigned from = m->mode ? m->mode : l->mode <= 1 ? M_DRY : l->mode == 13 ? M_30 : M_OFF;
        step = from == M_DRY ? STEP_30 : from == M_30 ? STEP_3D : STEP_DRY;
    }
    /* A synthetic scene hands its trim over. The slot's own scene and
     * listening record stay for when the renderer is switched off. */
    if (!m->mode)
        next = (struct measured_choice){KEMAR_VERSION, 0, 0, l->trim_tenths, 100, 100, 100};
    /* Dry and 30° have no strength of their own. */
    if (m->mode >= M_STUDIO && m->mode < M_LAB1)
        e->strength[slot - 1] = m->strength;
    else if (!m->mode && l->mode > 1 && l->mode < 12)
        e->strength[slot - 1] = l->strength;
    next.mode = modes[step];
    next.strength = step == STEP_DRY ? 0 : 100;
    if (step == STEP_3D && e->strength[slot - 1])
        next.strength = e->strength[slot - 1];
    if (!memcmp(m, &next, sizeof next))
        return false;
    *m = next;
    return true;
}

/* Listening modes are independent DSP choices, not measured HRTFs.
 * Modes 0/1 inherit or bypass. 2..11 remix compiled scenes. */
void timbre_effective(const struct timbre_editor *e, unsigned slot, struct timbre_profile *p)
{
    static const uint8_t preset[] = {0, 0, 1, 3, 6, 1, 2, 3, 4, 5, 6, 7, 5, 5, 5};
    const struct timbre_listen *l = &e->listen[slot - 1];
    p->genre = e->bypass ? 0 : e->genre;
    if (e->bypass)
        p->eq = false;
    for (unsigned i = 0; i < p->count; ++i)
        p->bands[i].db *= (float)l->eq * .01f;
    struct timbre_scene *s = &p->scene;
    if (e->bank[slot - 1].mode || timbre_uses_reference(e, slot) || l->mode == 1) {
        *s = (struct timbre_scene){0};
        p->spatial = false;
        return;
    }
    if (l->mode) {
        *s = timbre_presets[preset[l->mode]];
        p->spatial = false;
        s->width_low = (uint8_t)(100 + ((int)s->width_low - 100) * l->strength / 100);
        s->width_high = (uint8_t)(100 + ((int)s->width_high - 100) * l->strength / 100);
        s->feed_low = (uint8_t)(s->feed_low * l->strength / 100);
        s->feed_high = (uint8_t)(s->feed_high * l->strength / 100);
        s->early = (uint8_t)(s->early * l->strength / 100);
        s->late = (uint8_t)(s->late * l->strength / 100);
        s->depth = (uint8_t)(s->depth * l->strength / 100);
        if (l->mode >= 12) {
            s->angle = l->mode == 12 ? 15 : l->mode == 13 ? 30 : 75;
            s->depth = 0;
            s->early = 0;
            s->late = 0;
            s->feed_low = 0;
            s->feed_high = 0;
            s->width_low = 100;
            s->width_high = 100;
        }
    }
    if (!s->enabled && (e->spatial == slot || e->width != 100 || e->feed || l->depth || l->room)) {
        *s = (struct timbre_scene){.enabled = 1,
                                   .width_low = 100,
                                   .width_high = 100,
                                   .width_freq = 20,
                                   .feed_freq = 14,
                                   .direct = 100,
                                   .decay_10ms = 50,
                                   .quality = {3, 3, 2, 1}};
    }
    if (!s->enabled)
        return;
    if (e->spatial == slot) {
        s->width_high = 160;
        s->bass = 12;
    }
    if (e->width != 100) {
        s->width_low = s->width_high = e->width;
        s->bass = 0;
    }
    if (e->feed) {
        s->feed_low = (uint8_t)(e->feed * 8);
        s->feed_high = 0;
        s->feed_freq = e->feed == 3 ? 13 : 14;
    }
    if (l->depth || l->room) {
        if (!s->angle)
            s->angle = 30;
        s->depth = l->depth;
        s->early = (uint8_t)(l->room / 2);
        s->late = (uint8_t)(l->room / 3);
    }
    if (!e->speakers) {
        s->angle = 0;
        s->depth = 0;
        s->early = 0;
        s->late = 0;
    }
}

/* Coefficients are round(2^32 * 10^(-n/200)), for n in 1..15
 * and 16,32,...,240 tenths of a dB. Combining nibbles keeps the
 * whole uint8_t domain bounded. Unity bypasses this function. */
static uint32_t trim_coefficient(unsigned n)
{
    static const uint32_t fine[] = {
        4245803212u, 4197201904u, 4149156932u, 4101661925u, 4054710589u,
        4008296701u, 3962414108u, 3917056729u, 3872218551u, 3827893632u,
        3784076096u, 3740760135u, 3697940008u, 3655610038u, 3613764616u
    };
    static const uint32_t coarse[] = {
        3572398195u, 2971391394u, 2471495712u, 2055700593u, 1709857278u,
        1422197337u, 1182932221u, 983920165u, 818389147u, 680706443u,
        566186958u, 470933799u, 391705673u, 325806588u, 270994116u
    };
    if (!n || n>UINT8_MAX)
        return 0; /* malformed non-unity attenuation fails quiet */
    unsigned lo=n&15u, hi=n>>4;
    if (!hi) return fine[lo-1];
    if (!lo) return coarse[hi-1];
    uint64_t product=(uint64_t)fine[lo-1]*coarse[hi-1];
    return (uint32_t)((product+UINT32_C(0x80000000))>>32);
}

static uint32_t magnitude(int32_t v)
{
    return v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
}

void timbre_post(struct timbre_editor *e, struct timbre_frame *f, unsigned n, bool playing, const struct timbre_peaks *meter)
{
    if (!playing)
        return;
    const struct timbre_listen *l = &e->listen[e->selected - 1];
    unsigned left = l->trim_tenths, right = left;
    if (e->balance < 12)
        left += 5u * (12u - e->balance);
    if (e->balance > 12)
        right += 5u * (e->balance - 12u);

    /* The measured renderer applies its own trim and balance. */
    if (e->bank[e->selected - 1].mode || timbre_uses_reference(e, e->selected))
        left = right = 0;
    if (e->refresh) {
        left = e->applied_left;
        right = e->applied_right;
    } else {
        e->applied_left = (uint8_t)left;
        e->applied_right = (uint8_t)right;
    }
    if (left && e->trim_key[0]!=left) {
        e->trim_q32[0]=trim_coefficient(left);
        e->trim_key[0]=(uint8_t)left;
    }
    if (right && e->trim_key[1]!=right) {
        e->trim_q32[1]=trim_coefficient(right);
        e->trim_key[1]=(uint8_t)right;
    }
    uint32_t ql=e->trim_q32[0], qr=e->trim_q32[1];
    /* Symmetric rounding preserves magnitude order. A valid span
     * meter can be scaled just once per channel, even at INT32_MIN. */
    if (left && right) {
        for (unsigned i=0;i<n;++i) {
            f[i].left=pcm_signed_scale(f[i].left,ql);
            f[i].right=pcm_signed_scale(f[i].right,qr);
        }
    } else if (left) {
        for (unsigned i=0;i<n;++i)
            f[i].left=pcm_signed_scale(f[i].left,ql);
    } else if (right) {
        for (unsigned i=0;i<n;++i)
            f[i].right=pcm_signed_scale(f[i].right,qr);
    }
    uint32_t pl = e->peaks[0], pr = e->peaks[1];
    if (meter && meter->valid) {
        uint32_t x=left ? (uint32_t)pcm_magnitude(meter->left,ql) : meter->left;
        uint32_t y=right ? (uint32_t)pcm_magnitude(meter->right,qr) : meter->right;
        if (x > pl) pl=x;
        if (y > pr) pr=y;
    } else for (unsigned i = 0; i < n; ++i) {
        uint32_t x = magnitude(f[i].left), y = magnitude(f[i].right);
        if (x > pl) pl = x;
        if (y > pr) pr = y;
    }
    e->peaks[0] = pl;
    e->peaks[1] = pr;
    e->frames += n;
}
