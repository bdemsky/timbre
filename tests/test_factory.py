# SPDX-License-Identifier: GPL-3.0-only
"""Startup records inside a firmware file."""
from copy import deepcopy
import struct
import zlib

import pytest

from host.factory import check_image, encode, envelope, locate, MARKER, LEGACY
from host.omel import SLOTS


def sample():
    settings = dict(steps=120, balance=12, local_keys=1, speakers=1, width=100,
                    crossfeed=0, spatial=0, bypass=0, reference=0, class_ab=0,
                    dre=1, brightness=55)
    slots = {}
    for i, key in enumerate(SLOTS):
        slots[key] = dict(name=key, revision=i,
                          profile=dict(eq=True, spatial=False, preamp_db=-i, crossfeed=0,
                                       bands=[], scene=None),
                          listening=dict(mode=0, strength=0, trim_tenths=0, eq=100,
                                         depth=0, room=0))
    return dict(selected_slot='USER3', settings=settings, user_slots=slots)


def test_boot_epoch_and_extended_fields():
    doc = sample()
    raw = encode(doc)
    assert len(raw) == 488 and raw[:12] == b'OMS2\1\0\0\0\3\x37\0\0'
    assert raw[480:] == struct.pack('<I4s', zlib.crc32(raw[:480]), b'DONE')
    for i in range(3):
        assert struct.unpack_from('<I', raw, 12+106*i)[0] == 1
        assert struct.unpack_from('<h', raw, 18+106*i)[0] == -100*i
    other = deepcopy(doc)
    other['user_slots']['USER1']['revision'] = 0xffffffff
    other['time'] = 'another export'
    assert encode(other) == raw
    slot = other['user_slots']['USER3']
    slot['renderer'] = [1, 3, 100, 30, 100, 80, 60]
    slot['personal'] = [[400, 10, -30]] + [[0, 0, 0]]*5
    extended = encode(other)
    assert extended[448:459] == bytes(slot['renderer']) + struct.pack('<HBb', 400, 10, -30)
    prefix = bytes(4100)
    good = prefix + envelope(other)
    check_image(other, good)
    for wrong in (raw, good[:-1], good*2, prefix + envelope(doc), envelope(other)):
        with pytest.raises(ValueError):
            check_image(other, wrong)
    for index in (0, 6, 479, 480, 487, 488, 975):
        damaged = bytearray(good)
        damaged[4100+len(MARKER)+index] ^= 1
        with pytest.raises(ValueError):
            locate(damaged)
    # Mirrored corruption keeps the program sum constant. CRC must still reject it.
    damaged = bytearray(good)
    for index in (6, 494):
        damaged[4100+len(MARKER)+index] ^= 1
    with pytest.raises(ValueError):
        locate(damaged)


def test_filter_marker_compatibility():
    doc = sample()
    base = bytes(4100)
    old = base + envelope(doc, LEGACY)
    check_image(doc, old)
    for index in range(5):
        doc['settings']['filter'] = index
        image = base + envelope(doc)
        check_image(doc, image)
        assert image[4116:4120] == (b'OMS3' if index else b'OMS2')
        assert image[4116+479] == index
        assert sum(image) == sum(base + envelope(sample()))
        if index:
            with pytest.raises(ValueError, match='newer'):
                envelope(doc, LEGACY)
            with pytest.raises(ValueError, match='damaged'):
                locate(base + LEGACY + image[4116:])
    with pytest.raises(ValueError, match='exactly one'):
        locate(old + image)
    for invalid in (-1, 5, True, None, 1.0):
        doc['settings']['filter'] = invalid
        with pytest.raises(ValueError, match='filter'):
            encode(doc)


def test_usb_serial_envelope_and_reply():
    from host.factory import SERIAL, serial_location, serial_record
    from host.omel import converter_report
    prefix = bytes(4100) + envelope(sample())
    reply = bytearray(64)
    assert 'usb_serial' not in converter_report(reply)
    for name in (None, '!', '!' + 'Z'*14 + '~'):
        record = serial_record(name)
        assert sum(record) == 16*255
        image = prefix + SERIAL + record
        assert serial_location(image) == (len(prefix)+16, name)
        for bad in (image[:-1], image+SERIAL, image[:-1]+b'\0', SERIAL+image[16:]):
            with pytest.raises(ValueError):
                serial_location(bad)
        reply[40:59] = b'S\1' + bytes([len(name or '')]) + record[:16]
        assert converter_report(reply)['usb_serial'] == name
        for offset, invalid in ((40,1),(41,2),(42,17),(43,32),(58,127)):
            r = reply.copy()
            r[offset] = invalid
            with pytest.raises(ValueError):
                converter_report(r)
    for bad in ('', 'a'*17, 'a b', '\n', 'x\0', 'é', '\x7f'):
        with pytest.raises(ValueError):
            serial_record(bad)
