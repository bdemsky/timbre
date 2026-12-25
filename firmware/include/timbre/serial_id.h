/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef TIMBRE_SERIAL_ID_H
#define TIMBRE_SERIAL_ID_H
#include <stdint.h>
#include <stdbool.h>

/* USB identity is provisioned in the linked application. The inverse half
 * preserves the additive image checksum. An invalid record omits iSerial. */
static inline bool timbre_serial_decode(const volatile uint8_t raw[32], char out[17])
{
    unsigned n = 0;
    for (unsigned i = 0; i < 16; ++i) {
        unsigned c = raw[i];
        if ((c ^ raw[i+16]) != 255 || (c && (i != n || c < 33 || c > 126))) {
            out[0] = 0;
            return false;
        }
        if (c)
            out[n++] = (char)c;
    }
    out[n] = 0;
    return true;
}
#endif
