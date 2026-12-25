// SPDX-License-Identifier: GPL-3.0-only
// The settings code can report live device state. On a computer there is none.
#include <stdbool.h>
#include <stdint.h>

struct timbre_hardware;
bool spv_read_session(const struct timbre_hardware *h, unsigned page, uint8_t *out);
bool spv_read_session(const struct timbre_hardware *h, unsigned page, uint8_t *out)
{
    (void)h; (void)page; (void)out;
    return false;
}
