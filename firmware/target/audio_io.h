// SPDX-License-Identifier: GPL-3.0-only
#ifndef SPV_AUDIO_IO_H
#define SPV_AUDIO_IO_H
#include "audio_bus.h"
#include "registers.h"

static inline bool audio_io_ready(const struct spv_bus *b)
{
    return b && b->read && b->write && b->known && b->fence && b->known(b->ctx, OUTPUT_POLICY_OK) &&
           b->known(b->ctx, WATCHDOG_MARGIN);
}

#endif
