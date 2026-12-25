// SPDX-License-Identifier: GPL-3.0-only
#ifndef SPV_PROFILE_ROM_H
#define SPV_PROFILE_ROM_H

#include "profile_store.h"

/* Installer and board attestations, not evidence inferred from erased bytes.
 * The caller acquires and holds exclusive ownership across the entire call.
 * idle must fail on pending DMA, unconfirmed shutdown, pending USB work,
 * unsafe trap/stack state, unqualified mapping or unavailable RAM. */
struct spv_profile_policy {
    void *context;
    bool (*idle)(void *);
    unsigned layout_version, owned_mask;
    bool direct_read, preserve_on_update, seal_qualified, mutation_qualified;
};

struct spv_profile_session {
    struct profile_store store;
    const struct spv_profile_policy *policy;
    _Alignas(16) uint32_t raw[3];
    /* Last tuple and longest time in cycles for each operation. */
    uint32_t seen[3][3], cycles[3];
    enum bank_operation last;
    unsigned completed;
    bool active, saving;
};

/* Cold start, before a runtime exists. */
enum settings_result spv_profile_find(struct spv_profile_session *,
    const struct spv_profile_policy *, uint8_t record[SETTINGS_BYTES]);
/* Separate from factory defaults. Zero-initialized session in local SRAM.
 * Explicit save only. No raw address or operation on the control protocol. */
enum settings_result spv_profile_run(struct spv_profile_session *,
    const struct spv_profile_policy *, bool save, struct timbre_settings *,
    struct timbre_profiles *, struct timbre_runtime *);
#endif
