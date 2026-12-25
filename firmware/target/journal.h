// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_BOARD_JOURNAL_H
#define TIMBRE_BOARD_JOURNAL_H
#include "profile_rom.h"
#include "timbre/service.h"
struct spv_target;
/* An edit is saved once the settings have not changed for QUIET_MS while
 * audio was stopped throughout, and at most once per GAP_MS. */
enum { JOURNAL_POLL_MS=100, JOURNAL_QUIET_MS=10000, JOURNAL_GAP_MS=60000 };
/* Read once at power-up, one requested save per power-up, or everything. */
enum journal_mode { JOURNAL_READS=1, JOURNAL_ONE_SAVE, JOURNAL_AUTOMATIC };
/* Callbacks belong to a qualified board owner. The same context is
 * supplied to idle, acquire and release. Release must restore mapping
 * and interrupt ownership before returning. */
struct spv_journal_binding {
    struct spv_profile_policy policy;
    bool (*acquire)(void *);
    void (*release)(void *);
    enum journal_mode mode;
    /* One word that may survive a restart. Counts restarts after faults.
     * Any other content counts as none. */
    volatile uint32_t *restarts;
};
struct spv_journal {
    struct spv_profile_session rom;
    struct spv_journal_binding binding;
    struct timbre_settings settings;
    struct timbre_journal control;
    struct spv_target *target;
    uint8_t record[SETTINGS_BYTES]; /* what the next power-up restores */
    enum settings_result found;
    uint32_t since, saved_ms, hash;
    uint8_t faults;
    bool known; /* record describes flash, or defaults with nothing stored */
    bool attached, busy, timing, saved, failed, skipped;
};
/* Before USB attachment and before any DMA. The record to restore, or NULL.
 * Unless ready, or with skip, nothing is read. Nothing is then saved until
 * asked for. */
const uint8_t *spv_journal_load(struct spv_journal *, const struct spv_journal_binding *, bool ready,
                                bool skip);
/* After the settings were applied. */
bool spv_journal_attach(struct spv_target *, struct spv_journal *);
/* Once per pump. True if a save waits only for the parked reader. */
bool spv_journal_service(struct spv_target *, uint32_t ms);
/* Just before a restart that follows a fault. */
void spv_journal_restarting(struct spv_journal *);
#endif
