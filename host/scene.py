# SPDX-License-Identifier: Apache-2.0
"""Exact representation of the embedded scene page. No device transport."""
import json
import struct
from pathlib import Path

NAMES = ('Dry','Studio','Room','Panorama','Deep','Front','XL','Panorama 3D')
FIELDS = ('enabled','width_low','width_high','width_50hz','feed_low','feed_high',
          'feed_50hz','bass_10hz','angle','depth','direct','early','late',
          'decay_10ms','trim_quarter_db')
LIMITS = (1,200,200,255,50,50,255,50,75,100,100,100,100,200,96)
ARRAYS = ('quality','correction_half_db','target_half_db')


def preset(name, matched=False):
    """Standalone table exported from Timbre's C fixtures, checked by tests."""
    presets = json.loads(Path(__file__).with_name('scene_presets.json').read_text())
    if name not in NAMES:
        raise ValueError('Unknown scene')
    return decode(bytes(presets[name][int(matched)]))


def encode(scene):
    if type(scene)!=dict or set(scene)!=set(FIELDS+ARRAYS):
        raise ValueError('Incomplete scene')
    fields = [scene[k] for k in FIELDS]
    for x,limit in zip(fields,LIMITS):
        if type(x)!=int or not 0<=x<=limit:
            raise ValueError('Scene parameter out of range')
    for key,n,lo,hi in zip(ARRAYS,(4,3,3),(0,-24,-24),(3,24,24)):
        a = scene[key]
        if type(a)!=list or len(a)!=n or any(type(x)!=int or not lo<=x<=hi for x in a):
            raise ValueError('Invalid '+key)
    raw = struct.pack('<19B6b9x',*fields,*(x for k in ARRAYS for x in scene[k]))
    if any(raw) and (not raw[0] or not raw[3] or not raw[6] or raw[8] not in (0,15,30,75)
                     or raw[13]<10):
        raise ValueError('Invalid scene geometry')
    return raw


def decode(raw):
    if len(raw)!=34:
        raise ValueError('Invalid scene length')
    values = struct.unpack('<19B6b9x',raw)
    scene = dict(zip(FIELDS,values))
    scene.update(quality=list(values[15:19]),correction_half_db=list(values[19:22]),
                 target_half_db=list(values[22:25]))
    if encode(scene)!=raw:
        raise ValueError('Invalid scene padding')
    return scene


def attach(base, page):
    decode(page)
    if len(base) not in (68,102):
        raise ValueError('Invalid base profile')
    return base[:6]+bytes([1,0])+base[8:68]+page
