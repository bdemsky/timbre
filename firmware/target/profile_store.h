// SPDX-License-Identifier: GPL-3.0-only
#ifndef SPV_PROFILE_STORE_H
#define SPV_PROFILE_STORE_H
#include "timbre/settings.h"

/* Only the installer can establish ownership. The read-only probe has no
 * such capability. The transaction provider owns the SRAM/XIP transition. */
enum bank_operation { BANK_READ, BANK_ERASE, BANK_PROGRAM };
struct bank_port {
    void *context;
    bool (*transaction)(void *,enum bank_operation,unsigned,uint8_t *,unsigned);
    bool (*idle)(void *); /* exclusive, idle USB audio, shut down, retired DMA */
    unsigned layout_version, owned_mask;
    bool preserve_on_update, seal_qualified;
};
struct profile_store {
    struct bank_port port;
    _Alignas(16) uint8_t page[256], verify[256];
    unsigned phase, target;
    bool busy;
    /* Units whose contents were unreadable, torn or not ours. */
    uint8_t damaged;
};
/* Read both units and return the record a power-up should restore. */
enum settings_result spv_store_find(struct profile_store *,uint8_t record[SETTINGS_BYTES]);
enum settings_result spv_store(struct profile_store *,bool save,struct timbre_settings *,
                               struct timbre_profiles *,struct timbre_runtime *);
#endif
