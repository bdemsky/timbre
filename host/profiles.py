# SPDX-License-Identifier: Apache-2.0
"""Profile encoding and AutoEQ text."""
from decimal import Decimal, ROUND_HALF_UP
import re
import struct
import zlib

from . import scene
from .render import ROOT  # Used by the other modules

NUMBER = r'([+-]?[0-9]{1,6}(?:\.[0-9]{1,8})?)'
FILTER = re.compile(r'Filter (\d{1,2}): (ON|OFF) (PK|LSC|HSC) Fc '+NUMBER+' Hz Gain '+NUMBER+' dB Q '+NUMBER)
PREAMP = re.compile('Preamp: '+NUMBER+' dB')


def units(text, scale, lo, hi):
    if not re.fullmatch(NUMBER, text) or not lo <= Decimal(text) <= hi:
        raise ValueError(f'Expected {lo} through {hi}')
    return int((Decimal(text)*scale).to_integral_value(rounding=ROUND_HALF_UP))


def autoeq(text, mix='0'):
    """Strict parametric text subset. No network lookups or inferred filter types."""
    preamp, bands, ids = None, [], set()
    for raw in text.splitlines():
        line = ' '.join(raw.split('#')[0].split())
        if not line:
            continue
        pre = PREAMP.fullmatch(line)
        if pre and preamp is None:
            preamp = units(pre[1], 100, -60, 0)
            continue
        peak = FILTER.fullmatch(line)
        if not peak or int(peak[1]) in ids or not 1 <= int(peak[1]) <= 10:
            raise ValueError(f'Unsupported or duplicate line: {line}')
        ids.add(int(peak[1]))
        if peak[2] == 'ON':
            hz = units(peak[4], 1, 20, 20000)
            q = units(peak[6], 1000, Decimal('.1'), 20)
            bands.append((hz | (0x8000 if peak[3]=='LSC' else 0),
                          q | (0x8000 if peak[3]=='HSC' else 0), units(peak[5], 100, -18, 18)))
    if preamp is None or not bands:
        raise ValueError('Supply one preamp and at least one enabled filter')
    feed = units(mix, 10000, 0, Decimal('.5'))
    return (struct.pack('<BBhHH', len(bands), 3 if feed else 1, preamp, feed, 0) +
            b''.join(struct.pack('<HHh', *b) for b in bands)).ljust(68, b'\0')


def describe(data):
    if len(data) not in (68,102):
        raise ValueError('Invalid profile size')
    space = scene.decode(data[68:]) if len(data)==102 else None
    n, flags, db, mix, reserved = struct.unpack_from('<BBhHH', data)
    if (n>10 or flags>3 or reserved!=int(space is not None) or any(data[8+6*n:68])
            or not -6000<=db<=0 or mix>5000):
        raise ValueError('Invalid stored profile')
    bands = []
    for hz, q, gain in struct.iter_unpack('<HHh', data[8:8+6*n]):
        shape = (hz>>15) | ((q>>15)<<1)
        hz, q = hz&32767, q&32767
        if shape==3 or not 20<=hz<=20000 or not 100<=q<=20000 or not -1800<=gain<=1800:
            raise ValueError('Invalid stored band')
        bands.append(dict(kind=("PK","LSC","HSC")[shape], hz=hz, q=q/1000, db=gain/100))
    return dict(eq=bool(flags&1), spatial=bool(flags&2), preamp_db=db/100,
                crossfeed=mix/10000, bands=bands, scene=space)


def frame(body):
    if len(body)!=59:
        raise ValueError('Wrong report length')
    return bytes([7])+body+struct.pack('<I', zlib.crc32(body))


def pack(info):
    if type(info)!=dict or set(info)!={'bands','eq','spatial','preamp_db','crossfeed','scene'}:
        raise ValueError('Incomplete profile')
    if type(info['eq'])!=bool or type(info['spatial'])!=bool:
        raise ValueError('Invalid switches')
    bands = info['bands']
    if type(bands)!=list or len(bands)>10:
        raise ValueError('Invalid band count')
    raw = struct.pack('<BBhHH',len(bands),int(info['eq'])+2*info['spatial'],
                      units(str(info['preamp_db']),100,-60,0),
                      units(str(info['crossfeed']),10000,0,Decimal('.5')),0)
    for b in bands:
        if type(b)!=dict or set(b)!={'kind','hz','q','db'}:
            raise ValueError('Invalid filter fields')
        kind = ('PK','LSC','HSC').index(b['kind'])
        raw += struct.pack('<HHh',units(str(b['hz']),1,20,20000) | ((kind&1)<<15),
                           units(str(b['q']),1000,Decimal('.1'),20) | ((kind&2)<<14),
                           units(str(b['db']),100,-18,18))
    raw = raw.ljust(68,bytes(1))
    if info['scene'] is not None:
        raw = scene.attach(raw,scene.encode(info['scene']))
    if describe(raw)!=info:
        raise ValueError('Noncanonical precision')
    return raw
