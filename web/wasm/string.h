// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_WASM_STRING_H
#define TIMBRE_WASM_STRING_H
#include <stddef.h>
void *memset(void *, int, size_t);
void *memcpy(void *restrict, const void *restrict, size_t);
int memcmp(const void *, const void *, size_t);
#endif
