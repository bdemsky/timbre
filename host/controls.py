# SPDX-License-Identifier: Apache-2.0
"""Command names, choices and number parsing for the command line tool."""
from decimal import Decimal, ROUND_CEILING, InvalidOperation, localcontext

from .omel import SLOTS

CATALOG = ('KEMAR direct', 'CIPIC 003', 'CIPIC 008', 'CIPIC 021')
ROOM = ('Loudness', 'Bass', 'Expand', 'Mono')
LAB = (tuple(name + suffix for suffix in ('', ' room 30', ' room 60') for name in CATALOG)
       + ROOM + tuple(name + ' Room' for name in ROOM) + ('Quiet', 'Live', 'Cinema', 'Personal'))
CHOICES = {
    'dre': ('dre', ('off', 'on')),
    'supply': ('class_ab', ('adaptive', 'fixed')),
    'key-mode': ('local_keys', ('hid', 'volume')),
    'speakers': ('speakers', ('off', 'on')),
    'reference': ('reference', ('off', 'natural', 'wide')),
    'crossfeed': ('crossfeed', ('off', 'light', 'medium', 'strong')),
    'spatial': ('spatial', ('off', *SLOTS)),
}
UNAVAILABLE = ('stack', 'mic', 'spdif', 'led', 'filter', 'gain', 'uac')
READS = ('protocol', 'open-read', 'info', 'read', 'compare', 'meters', 'eq-show',
         'backup', 'lab-list', 'stack')
COMMANDS = (*READS, *UNAVAILABLE[1:], *CHOICES, 'serial', 'volume', 'vol-steps',
            'width', 'balance', 'slot', 'name', 'eq-load', 'eq-reset', 'restore',
            'factory-reset', 'listen', 'direction', 'emulation', 'lab', 'match')


def scaled(text, factor, low, high):
    try:
        value = Decimal(text) * factor
    except InvalidOperation as exc:
        raise ValueError('Expected a number, such as -2.5') from exc
    if not value.is_finite() or not low <= value <= high or value != int(value):
        raise ValueError('Out of range or unsupported resolution')
    return int(value)


def volume_loss(value, step, steps):
    """Return half-dB attenuation, rounding toward the quieter step."""
    if steps not in (60, 120):
        raise ValueError('Unknown resolution')
    if (step is None) == (value is None):
        raise ValueError('Choose dB or step')
    if step is not None:
        if type(step) is not int or not 0 <= step <= steps:
            raise ValueError('Invalid volume step')
        return (steps-step)*(120//steps)
    if len(value)>64:
        raise ValueError('Expected -60 to 0 dB')
    try:
        db = Decimal(value)
    except InvalidOperation as exc:
        raise ValueError('Expected -60 to 0 dB') from exc
    if not db.is_finite() or not -60 <= db <= 0:
        raise ValueError('Expected -60 to 0 dB')
    with localcontext() as ctx:
        ctx.prec = 66
        count = (-db * (steps//60)).to_integral_value(rounding=ROUND_CEILING)
    return int(count)*(120//steps)
