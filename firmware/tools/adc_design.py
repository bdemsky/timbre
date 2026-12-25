# SPDX-License-Identifier: GPL-3.0-only
"""Generate the microphone resampling filter.

The converter resamples at about one to one, so the filter should pass the
audible band and stop at half the sample rate. It is a sinc under a Kaiser
window, 64 samples long, with 16 cubic segments per sample. Each segment
matches the filter and its slope at both ends."""
import math
import struct

PHASES, HALF = 16, 32
STOP_DB = 90                       # attenuation from half the rate upward
BETA = .1102*(STOP_DB-8.7)         # Kaiser's design formulas
WIDTH = (STOP_DB-7.95)/(2.285*math.pi*2*HALF)
CUTOFF = 1-WIDTH/2                 # middle of the transition, 1 is half the rate
SCALE = (1 << 23)-1


def bessel(x, order):
    """Modified Bessel function I0 or I1."""
    term = total = (x/2)**order
    k = 0
    while term > total*1e-18:
        k += 1
        term *= x*x/4/(k*(k+order))
        total += term
    return total


def prototype(x):
    """Filter and slope at x samples from its center."""
    if not x:
        return CUTOFF, 0.
    r = math.sqrt(max(0., 1-(x/HALF)**2))
    top = bessel(BETA, 0)
    w = bessel(BETA*r, 0)/top
    dw = -BETA*x/HALF**2/top*(bessel(BETA*r, 1)/r if r else BETA/2)
    h = math.sin(math.pi*CUTOFF*x)/(math.pi*x)
    dh = (CUTOFF*math.cos(math.pi*CUTOFF*x)-h)/x
    return w*h, dw*h+w*dh


def design():
    """First half of the symmetric filter. Highest power first in u, which
    runs from -1/PHASES to 1/PHASES. 24 bits above a zero byte."""
    out = bytearray()
    for j in range(-HALF*PHASES, 0):
        left, dl = prototype(j/PHASES)
        right, dr = prototype((j+1)/PHASES)
        slope = (right-left)*PHASES/2
        a = ((dl+dr)/4-slope)*PHASES**2/2
        b = (dr-dl)*PHASES/8
        c = slope-a/PHASES**2
        d = (left+right)/2-b/PHASES**2
        for v in (a, b, c, d):
            q = round(v*SCALE)
            if not -SCALE <= q <= SCALE:
                raise ValueError('Filter coefficient overflow')
            out += struct.pack('<I', (q & 0xffffff) << 8)
    return bytes(out)


if __name__ == '__main__':
    table = design()
    for i in range(0, len(table), 16):
        print(','.join(f'0x{value:02x}' for value in table[i:i+16]) + ',')
