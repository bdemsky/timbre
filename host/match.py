# SPDX-License-Identifier: Apache-2.0
"""Relative stereo RMS estimation at the injected port's single processing rate."""
import math
import struct
import subprocess
import wave
from copy import deepcopy
from .control_files import local
from .omel import RENDERERS, SLOTS, measured_params
from .profiles import ROOT
from .render import read_stereo
from .factory import encode


def probe():
    """One second of quiet noise shaped like music, 48 kHz stereo PCM16.

    Falls about 3 dB per octave from 30 Hz, faster above 2 kHz, with the side
    10 dB below the mid. Integer steps, so the browser makes the same bytes."""
    seed, state, pcm = 1, ([0]*3, [0]*3), bytearray()
    for _ in range(48000):
        pair = []
        for z in state:
            seed = (seed*1664525 + 1013904223) & 0xffffffff
            white = (seed >> 16) - 32768
            for i, k in enumerate((8, 5, 2)):
                z[i] += (white*256 - z[i]) >> k
            pair.append((8*z[0] + 3*z[1] + z[2]) >> 6)
        mid, side = pair[0] >> 6, pair[1]*10 >> 11
        pcm += struct.pack('<hh', mid + side, mid - side)
    return pcm


def propose(doc, music, audition):
    if not (ROOT/'build/energy').is_file():
        raise ValueError('Run make cli first')
    settings = doc['settings']
    if (settings['width'] != 100 or settings['crossfeed'] or settings['reference']
            or settings['balance'] != 12 or settings['bypass']):
        raise ValueError('Matching requires neutral globals and enabled PEQ path')
    if music:
        try:
            pcm, rate, bits = read_stereo(local(music))
        except (EOFError, wave.Error) as error:
            raise ValueError('Invalid WAV reference') from error
    else:
        # Numerical energy only, no playback or export.
        rate, bits, pcm = 48000, 16, probe()
    if (rate, bits) != (48000, 16):
        raise ValueError('Expected 48 kHz stereo PCM16')
    choices = (None, ('natural', 60), ('wide', 100)) if audition else ()
    for name, choice in zip(SLOTS, choices):
        old = doc['user_slots'][name].get('renderer')
        if old and (not choice or RENDERERS[old[1]] != choice[0]):
            raise ValueError('Audition replaces classic modes only. Disable measured renderers first.')
    model = deepcopy(doc)
    levels = {}
    proposed = {}
    for slot, name in enumerate(SLOTS):
        bank = model['user_slots'][name]
        listening = bank['listening']
        if listening['eq'] != 100:
            raise ValueError('Matching requires 100 percent EQ')
        if audition:
            if choices[slot]:
                trim = bank['renderer'][3] if 'renderer' in bank else listening['trim_tenths']
                bank['renderer'] = measured_params(slot+1, *choices[slot], trim)
            else:
                listening.update(mode=0, strength=0)
        model['selected_slot'] = name
        # The firmware loader validates the same startup record used in
        # personalized builds. PCM never leaves the local process pair.
        header = encode(model)
        result = subprocess.run([ROOT/'build/energy'],
                                input=header+pcm, stdout=subprocess.PIPE)
        if result.returncode:
            reason = {3:'Renderer disabled', 6:'Clipping or limiter activity'}.get(
                result.returncode, 'Profile measurement failed')
            raise ValueError(f'{name}: {reason}. Check the reference and profile.')
        energy = float(result.stdout)
        if not math.isfinite(energy) or energy <= 0:
            raise ValueError('Silent or invalid reference')
        level = 10 * math.log10(energy)
        # Measured trim is in the renderer. Classic trim is post-DSP.
        if 'renderer' in bank:
            choice = bank['renderer']
            proposed[name] = dict(renderer=choice, selected=RENDERERS[choice[1]],
                                  trim_tenths=choice[3])
        else:
            level -= listening['trim_tenths']/10
            proposed[name] = listening
        levels[name] = level
    target = min(levels.values())
    for name, level in levels.items():
        # Stop within one 0.1 dB step to avoid ratcheting down on retry.
        item = proposed[name]
        trim = item['trim_tenths'] + math.floor((level-target)*10 + 1e-8)
        if trim > 120:
            raise ValueError('Matching exceeds trim range')
        item['trim_tenths'] = trim
        if 'renderer' in item:
            item['renderer'][3] = trim
    return proposed


def write_trim(client, slot, bank, item):
    """Update just the active trim owner. Keep the expected readback in bank."""
    if 'renderer' in item:
        if bank.get('renderer') != item['renderer']:
            client.renderer(slot, item['renderer'], rev=bank['revision'])
            bank['renderer'] = item['renderer']
    elif bank['listening'] != item:
        client.listening(slot, bank['revision'], item)
        bank['listening'] = item
