// SPDX-License-Identifier: GPL-3.0-only
#include "platform.h"

#if !defined(__riscv) || __riscv_xlen != 32
#error The physical backend is for RV32 object compilation only
#endif

/* Fences order the CPU's visible I/O, including DMA publication. They
 * cannot flush cache lines, bound a stalled load or prove bus retirement. */
static bool barrier(void *context)
{
    (void)context;
    __asm__ volatile("fence iorw, iorw" ::: "memory");
    return true;
}

static bool load(void *context, uint32_t address, enum spv_width width, uint32_t *value)
{
    if (!value || (address & ((unsigned)width - 1u)))
        return false;
    barrier(context);
    switch (width) {
    case BYTE:
        *value = *(volatile const uint8_t *)(uintptr_t)address;
        break;
    case HALF:
        *value = *(volatile const uint16_t *)(uintptr_t)address;
        break;
    case WORD:
        *value = *(volatile const uint32_t *)(uintptr_t)address;
        break;
    default:
        return false;
    }
    return barrier(context);
}

static bool store(void *context, uint32_t address, enum spv_width width, uint32_t value)
{
    if (address & ((unsigned)width - 1u))
        return false;
    barrier(context);
    switch (width) {
    case BYTE:
        if (value > UINT8_MAX)
            return false;
        *(volatile uint8_t *)(uintptr_t)address = (uint8_t)value;
        break;
    case HALF:
        if (value > UINT16_MAX)
            return false;
        *(volatile uint16_t *)(uintptr_t)address = (uint16_t)value;
        break;
    case WORD:
        *(volatile uint32_t *)(uintptr_t)address = value;
        break;
    default:
        return false;
    }
    return barrier(context);
}

struct spv_io spv_mmio(void)
{
    return (struct spv_io){.read = load, .write = store, .fence = barrier};
}

#include "ring.h"

bool spv_ring_address(const struct spv_ring *ring, uint32_t *out)
{
    if (!ring || !out)
        return false;
    uintptr_t address = (uintptr_t)ring->memory;
    if (address < 0x102000u || address > 0x13f000u - sizeof ring->memory || (address & 15))
        return false;
    *out = (uint32_t)address;
    return true;
}

#include "cold.h"
uint32_t spv_machine_cycles(void)
{
    uint32_t value;
    __asm__ volatile("csrr %0, mcycle" : "=r"(value)::"memory");
    return value;
}
uint32_t spv_cycles(void)
{
    uint32_t ticks;
    __asm__ volatile("rdcycle %0" : "=r"(ticks)::"memory");
    return ticks;
}
