#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""Emit the normalized fractional-delay FIR bank for Class 1 playback."""
import math

taps, phases = 64, 64
print('_Static_assert(ADAPTIVE_TAPS==64 && ADAPTIVE_PHASES==64, "FIR dimensions");')
print('static const float taps[ADAPTIVE_PHASES/2+1][ADAPTIVE_TAPS]={')
for i in range(phases//2+1):
    row = []
    for k in range(taps):
        x = k - (taps//2-1) - i/phases
        # Three-term Blackman window centered on the requested phase.
        angle = math.pi*x/(taps//2)
        window = .42 + .5*math.cos(angle) + .08*math.cos(2*angle)
        sinc = float(x==0) if x.is_integer() else math.sin(math.pi*x)/(math.pi*x)
        row.append(window*sinc)
    total = sum(row)
    print('{'+','.join((v/total).hex()+'f' for v in row)+'},')
print('};')
