// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_ADC_STAGE_H
#define TIMBRE_ADC_STAGE_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { ADC_STAGE_BYTES = 8192 };

/* Exclusive workspace and immutable slot for the entire validation.
 * Zero-initialize the cursor. Caller clears partial bytes on cancellation. */
/* 64 bytes a pass, well inside a 125 us USB interval. */
struct adc_check { uint32_t offset, any; };
enum adc_progress { ADC_MORE, ADC_INVALID, ADC_VERIFIED };
enum adc_progress adc_stage_slice(struct adc_check *, const volatile uint8_t *slot,
                                  size_t length, uint8_t *sram);

/* Foreground only. Bind slot to the linker-approved staged bytes, excluding
 * the marker. The owner must establish permission and exclusive lifetime
 * of the aligned SRAM workspace before calling. Bad arguments leave SRAM
 * untouched. A failed content check clears the copied bytes.
 *
 * Only success permits the caller to consider submission. Recheck the
 * recording epoch and permission, establish DMA visibility, and retain
 * the workspace until verified retirement. This API never arms capture. */
bool spv_adc_stage(bool authorized, const volatile uint8_t *slot, size_t length,
                   uint8_t *sram, size_t capacity);

#ifdef __riscv
bool spv_adc_stage_local(bool authorized, uint8_t *sram, size_t capacity);
#endif

#endif
