# SPDX-License-Identifier: GPL-3.0-only
"""Properties of the generated microphone filter."""
import math
from pathlib import Path
import struct
import sys


ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT/'firmware/tools'))
import adc_design


def segments(table):
    """Cubics in u = 2*(x-center), one for each 1/16 sample. The stored half is mirrored."""
    left = [tuple(v >> 8 for v in row) for row in struct.iter_unpack('<4i', table)]
    return left + [(-a, b, -c, d) for a, b, c, d in reversed(left)]


def prototype(rows, points=8):
    """The interpolated impulse response, sampled at interval midpoints."""
    out = []
    for a, b, c, d in rows:
        for i in range(points):
            u = ((2*i+1)/points-1)/16
            out.append((((a*u+b)*u+c)*u+d)/(1 << 23))
    return out


def gain(taps, freq):
    """Magnitude in dB at freq, where 1 is half the input sample rate."""
    mid = (len(taps)-1)/2
    total = sum(t*math.cos(math.pi*freq*(k-mid)/128) for k, t in enumerate(taps))/128
    return 20*math.log10(max(abs(total), 1e-12))


def test_table_layout_and_repeatability():
    table = adc_design.design()
    assert table == adc_design.design()
    assert len(table) == 8192 and not any(table[::4]) and any(table)


def test_filter_response():
    rows = segments(adc_design.design())
    taps = prototype(rows)
    assert len(taps) == 64*128
    assert max(abs(a-b) for a, b in zip(taps, reversed(taps))) < 1e-12
    # Neighbouring cubics meet within two steps of the 24-bit coefficients.
    value = lambda row, u: ((row[0]*u+row[1])*u+row[2])*u+row[3]
    assert max(abs(value(a, 1/16)-value(b, -1/16)) for a, b in zip(rows, rows[1:])) < 2
    # Every phase of the resampler has unity gain at DC.
    assert all(abs(sum(taps[p::128])-1) < 1e-5 for p in range(128))
    assert max(abs(gain(taps, i/100)) for i in range(82)) < .01
    # Nothing above half the rate folds back into the recording.
    assert max(gain(taps, i/100) for i in range(100, 301)) < -88
    assert gain(taps, 20/24) > -.1
