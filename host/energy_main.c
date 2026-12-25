// SPDX-License-Identifier: GPL-3.0-only
// Runs a startup profile over raw stereo samples from stdin and prints the
// output energy. Used by "timbre match" to compare profile levels offline.
#include <stdint.h>
#include <stdio.h>
#include "../web/energy.h"

int main(void)
{
    uint8_t *input = energy_input();
    if (fread(input, 1, SETTINGS_BYTES, stdin) != SETTINGS_BYTES) return 1;
    int code = energy_begin();
    size_t n;
    while (!code && (n = fread(input, 1, ENERGY_CHUNK, stdin)) != 0)
        code = energy_push((unsigned)n);
    if (code) return code;
    if (ferror(stdin)) return 7;
    printf("%.17g\n", energy_total());
    return 0;
}
