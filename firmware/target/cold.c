// SPDX-License-Identifier: GPL-3.0-only
#include "cold.h"
#include <stddef.h>
#ifdef __riscv
#define LOCAL __attribute__((section(".timbre.local")))
_Static_assert(offsetof(struct spv_io, fence) == 12 &&
                   offsetof(struct spv_cold_contract, cycles) == 8 &&
                   offsetof(struct spv_cold_contract, allow_system_switch) == 5 && COLD_REBASE == 5,
               "local.S ABI");
#else
#define LOCAL
#endif
#include "registers.h"

enum {
    POLL_LIMIT = 65536,
    FLASH_LIMIT = 0x48036000,
    FLASH_BASE = 0x48000000,
    FLASH_PAGE = 4096,
    HEADER_MAGIC = 0x40565053
};

static LOCAL bool load(const struct spv_io *io, uint32_t address, uint32_t *value)
{
    return io->read(io->context, address, WORD, value);
}
static LOCAL bool store(const struct spv_io *io, uint32_t address, uint32_t value)
{
    return io->write(io->context, address, WORD, value);
}
static LOCAL bool update(const struct spv_io *io, uint32_t address, uint32_t mask, uint32_t bits)
{
    uint32_t a, b;
    return load(io, address, &a) && load(io, address, &b) && a == b &&
           store(io, address, (a & ~mask) | bits);
}

#ifdef __riscv
/* Use the copied local callbacks only. */
static LOCAL bool cold_mark(const struct spv_io *io, unsigned stage)
{
    (void)store(io, 0x13ef80, stage);
    return true;
}
#else
#define cold_mark(io, stage) true
#endif
LOCAL enum spv_cold_stage spv_cold_program(const struct spv_io *io,
                                           const struct spv_cold_contract *policy)
{
    if (!io || !io->read || !io->write || !io->fence || !policy || !policy->cycles ||
        !policy->post_recovery || !policy->local_execution || !policy->local_traps ||
        !policy->domain_exclusive || !policy->isolated)
        return COLD_DENIED;
    uint32_t magic, config, flags, start, size, key;
    if (!load(io, HEADER_ALIAS + 4, &magic) || magic != HEADER_MAGIC ||
        !load(io, HEADER_ALIAS + 12, &config) || (config & 0x20) || ((config >> 6) & 3) == 2 ||
        !load(io, BOOT_FLAGS, &flags))
        return COLD_DENIED;
#ifdef __riscv
    (void)store(io, 0x13ef94, (flags >> 17) & 1);
#endif
    if (flags & (1u << 17)) {
        if (!load(io, HEADER_ALIAS + 8, &start) || !load(io, HEADER_ALIAS + 16, &size) ||
            !load(io, BOOT_KEY, &key) || !size || start < FLASH_BASE || start >= FLASH_LIMIT ||
            size > FLASH_LIMIT - start)
            return COLD_DENIED;
        uint32_t end = (start + size + FLASH_PAGE - 1u) & ~(FLASH_PAGE - 1u);
        if (!store(io, FLASH_CTRL + 0x34, key) || !store(io, FLASH_CTRL + 0x38, start) ||
            !store(io, FLASH_CTRL + 0x3c, end) || !store(io, FLASH_CTRL + 0x30, 0x21))
            return COLD_WINDOW;
    }
    (void)cold_mark(io, 5);
    if (policy->allow_system_switch &&
        (!update(io, RESET + 0x24, 1, 0) || !store(io, 0x20110120, 0)))
        return COLD_DENIED;
    if (!update(io, FLASH_CTRL, 1u << 24, 1u << 24))
        return COLD_FLASH;
    uint32_t origin = policy->cycles();
    unsigned poll = 0;
    while (policy->cycles() - origin < 100)
        if (++poll >= POLL_LIMIT)
            return COLD_WAIT;
    for (poll = 0; poll < POLL_LIMIT; ++poll) {
        uint32_t status;
        if (!load(io, FLASH_CTRL + 8, &status))
            return COLD_WAIT;
        if (status & 32)
            break;
    }
    if (poll == POLL_LIMIT)
        return COLD_WAIT;
    (void)cold_mark(io, 6);
    uint32_t word = ((config >> 6) & 3) == 1 ? 0x0236f30d : 0x0236f708;
    if (!store(io, FLASH_CTRL, word) || !io->fence(io->context))
        return COLD_FLASH;
    (void)cold_mark(io, 9);
    if (!policy->allow_system_switch)
        return COLD_REBASE;
    const uint32_t domain = 1u << 27;
    uint32_t osc;
    if (!update(io, GATE + 4, 0xff0, 0) || !update(io, GATE, domain, domain) ||
        !update(io, RESET, domain, domain) || !update(io, OSC_CONTROL, 3, 3) ||
        !update(io, DOMAIN_CONTROL, 1u << 25, 1u << 25) ||
        !update(io, DOMAIN_CONTROL, 1u << 10, 0) || !update(io, DOMAIN_CONTROL + 4, 0x700, 0x600) ||
        !update(io, RESET, domain, domain) || !update(io, GATE, domain, domain) ||
        !load(io, OSC_CONTROL, &osc) || !(osc & 1) || !cold_mark(io, 10) ||
        !store(io, SYSTEM_PLL, 0x3c3) || !store(io, SYSTEM_SELECT, 0x204) || !cold_mark(io, 11) ||
        !update(io, FLASH_CTRL, 0x1f000, 0xa000) || !store(io, BUS_DIVIDER, 0x10) ||
        !io->fence(io->context))
        return COLD_PLL;
    (void)cold_mark(io, 12);
    return COLD_REBASE;
}
