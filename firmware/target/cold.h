// SPDX-License-Identifier: GPL-3.0-only
#ifndef SPV_COLD_H
#define SPV_COLD_H
#include "platform.h"

enum spv_cold_stage { COLD_DENIED, COLD_WINDOW, COLD_WAIT, COLD_FLASH, COLD_PLL, COLD_REBASE };
struct spv_cold_contract {
    bool post_recovery, local_execution, local_traps, domain_exclusive, isolated;
    bool allow_system_switch;
    uint32_t (*cycles)(void);
};
/* Offline review only. Caller, return path, constants, bus callbacks and
 * traps must all be local. All outcomes require staying local until XIP is
 * separately qualified. COLD_REBASE requires timebase reinitialization. */
enum spv_cold_stage spv_cold_program(const struct spv_io *, const struct spv_cold_contract *);
/* RV32 low cycle counter. Illegal where counter access has not been granted. */
uint32_t spv_cycles(void);
uint32_t spv_machine_cycles(void);
#endif
