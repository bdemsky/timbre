// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_ENERGY_H
#define TIMBRE_ENERGY_H
#include "timbre/settings.h"

/* Local measurement only. One analysis per process or WASM instance. */
enum { ENERGY_CHUNK=4096 };
uint8_t *energy_input(void);
int energy_begin(void);
int energy_push(unsigned bytes);
double energy_total(void);
#endif
