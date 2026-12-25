// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_REPORT_INTERNAL_H
#define TIMBRE_REPORT_INTERNAL_H
#include "timbre/controls.h"

/* Validate the entire incoming report. Caller must finish the payload
 * and seal bytes 60..63 before caching or transmitting the reply. */
bool timbre_hello_fields(const uint8_t *request, size_t length, uint8_t reply[64]);
#endif
