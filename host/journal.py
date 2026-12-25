# SPDX-License-Identifier: Apache-2.0
"""Report saved settings, or ask the DAC to save them now."""
import time

from . import device
from .omel import SLOTS

STATES = (None, 'saved', 'pending', 'failed', 'held')
REASONS = (None, 'waiting until audio is idle', 'flash error', 'unknown contents in both banks',
           'started without saved settings', 'saving disabled in this build')


def _decode(reply):
    generation = int.from_bytes(reply[26:30], 'little')
    brightness, slot, state, reason = reply[30:34]
    if (not 1 <= slot <= 3 or brightness > 100 or not 1 <= state < len(STATES) or
            reason >= len(REASONS) or any(reply[34:60])):
        raise ValueError('Invalid journal metadata')
    return dict(generation=generation, state=STATES[state], reason=REASONS[reason],
                dirty=state != 1, saved_slot=SLOTS[slot-1] if generation else None,
                saved_brightness=brightness if generation else None)


def transact(client, save, *, wait=5, interval=.1):
    if client.caps & 56 != 56:
        raise ValueError('This firmware does not save settings by itself. Use backup or prepare-settings.')
    first = client.diag(1)
    prefs = client.ask(13, 1, first['revision'])
    slot, brightness = prefs[26], prefs[29]
    if not 1 <= slot <= 3 or brightness > 100:
        raise ValueError('Invalid current slot or brightness')
    current = client.diag(slot)
    rev = current['revision']
    before = _decode(client.ask(11, slot, rev))
    idle = first['state'] == current['state'] == 1
    info = dict(selected_slot=SLOTS[slot-1], brightness=brightness, revision=rev, idle=idle)
    if not save:
        return dict(info, **before)
    if not idle:
        raise ValueError('Stop playback and recording before saving')
    generation = before['generation']
    if generation == 0xffffffff:
        raise ValueError('Journal generation exhausted')
    payload = generation.to_bytes(4, 'little') + bytes([brightness])
    try:
        after = _decode(client.ask(10, slot, rev, payload=payload))
        # The DAC answers first and writes once nothing else is going on.
        deadline = time.monotonic() + wait
        while after['state'] == 'pending' and time.monotonic() < deadline:
            time.sleep(interval)
            after = _decode(client.ask(11, slot, rev))
        if after['state'] != 'saved':
            raise ValueError(f"{after['state']}, {after['reason']}")
        if (after['generation'] != generation + int(before['dirty']) or
                (after['generation'] and (after['saved_slot'] != info['selected_slot'] or
                                          after['saved_brightness'] != brightness))):
            raise ValueError('Journal readback mismatch')
    except (EOFError, OSError, ValueError, RuntimeError) as exc:
        raise ValueError(f'Save unconfirmed ({exc}). Check timbre journal before retrying.') from exc
    return dict(info, **after, changed=after['generation'] != generation)


def command(args):
    save = args.command == 'save'
    if save and not args.yes:
        raise ValueError('Use save --yes to write all settings now. The DAC also saves by itself once idle.')
    with device.session(journal=save) as client:
        return transact(client, save)
