// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_SETTINGS_H
#define TIMBRE_SETTINGS_H
#include "timbre/profiles.h"

/* Abstract storage with two independent erase units. No physical address.
 * Serialization, retention and completion are backend obligations. */
enum { SETTINGS_BYTES=488 };
struct timbre_storage {
    void *context;
    bool (*read)(void *, unsigned bank, uint8_t out[SETTINGS_BYTES]);
    /* Independent backend provenance. Unknown bytes never confer ownership. */
    bool (*owned)(void *, unsigned bank);
    bool (*claim_blank)(void *, unsigned bank);
    bool (*erase)(void *, unsigned bank);
    bool (*write)(void *, unsigned bank, unsigned offset, const uint8_t *p, unsigned length);
};
struct timbre_settings {
    uint32_t generation;
    uint8_t slot, brightness;
    /* Only for an explicit request. Without a usable record in either
     * unit, permit writing over contents that are not recognized. */
    bool replace;
};
enum settings_result { SETTINGS_OK, SETTINGS_EMPTY, SETTINGS_INVALID, SETTINGS_IO, SETTINGS_STALE };
/* Compare the current settings with a record in RAM. Volume, mute, EQ
 * revisions and the generation do not count. Without banks an EQ edit
 * counts as a change. Otherwise the caller has encoded the banks first. */
bool settings_same(uint8_t *record, const struct timbre_profiles *, const struct timbre_editor *,
                   const struct timbre_runtime *, bool banks);
/* The current settings without checksum or seal. LIVE has what plays in its
 * slot. FLASH also has the saved version of a changed profile. SAVED has that
 * version alone. Only FLASH can give an OMS5 record. */
enum settings_view { SETTINGS_LIVE, SETTINGS_FLASH, SETTINGS_SAVED };
void settings_snapshot(uint8_t record[SETTINGS_BYTES], const struct timbre_profiles *,
                       const struct timbre_editor *, const struct timbre_runtime *, enum settings_view);
/* One 34-byte page of the current settings as a complete record, generation 1.
 * Lets an updater carry over every field without knowing them. */
enum { SETTINGS_PAGES=(SETTINGS_BYTES+33)/34 };
bool settings_page(struct timbre_profiles *, const struct timbre_runtime *, unsigned page, uint8_t out[34]);
/* Identifies the current content, so that a later edit is noticed. */
uint32_t settings_hash(const struct timbre_profiles *, const struct timbre_editor *,
                       const struct timbre_runtime *);
bool settings_record_valid(const uint8_t *record);
/* Only the record that settings_load would restore. */
enum settings_result settings_find(const struct timbre_storage *io, uint8_t record[SETTINGS_BYTES]);
enum settings_result settings_load(const struct timbre_storage *io, struct timbre_settings *settings,
                                   struct timbre_profiles *session, struct timbre_runtime *r);
enum settings_result settings_save(const struct timbre_storage *io, struct timbre_settings *settings,
                                   const struct timbre_profiles *session, const struct timbre_runtime *r);
#endif
