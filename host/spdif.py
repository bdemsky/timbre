# SPDX-License-Identifier: Apache-2.0
"""Digital output on the 3.5 mm jack. Untested on hardware."""
from . import device

# By USB Audio class.
RATES = {1: (44100, 48000, 88200, 96000),
         2: (44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000)}


NOTICE = ('Untested: nobody has tried this output with a real receiver yet. It needs a coaxial '
          'adapter in the 3.5 mm jack, and the DAC cannot tell an adapter from headphones, so '
          'unplug those first. The headphone outputs keep playing.')


def _status(c, request=0):
    reply = c.ask(29, payload=b'TIMBRE-SPDIF'+bytes([request]))
    if (len(reply) != 64 or any(reply[20:24]) or reply[26] != 1 or
            max(reply[27:32]) > 1 or any(reply[36:60])):
        raise ValueError('Invalid S/PDIF status')
    requested, active, fault, available, streaming = map(bool, reply[27:32])
    rate = int.from_bytes(reply[32:36], 'little')
    if ((rate not in RATES[c.uac] if streaming else rate != 0) or
            (fault and available) or (active and not (requested and available and streaming))):
        raise ValueError('Inconsistent S/PDIF route or playback rate')
    return dict(requested=requested, coax_active=active, fault=fault,
                available=available, streaming=streaming, rate_hz=rate)


def select(args):
    request = {None:0, 'off':1, 'on':2}[args.value]
    if not request and (args.dry_run or args.yes):
        raise ValueError('Select spdif on or off')
    if args.dry_run:
        return dict(requested=args.value=='on', applied=False, notice=NOTICE)
    if request and not args.yes:
        raise ValueError(NOTICE+' Use --yes to change routing or --dry-run for a preview.')
    with device.session(spdif=request) as c:
        try:
            before = _status(c)
        except (EOFError, OSError) as exc:
            raise ValueError('S/PDIF query unavailable. Check the device and firmware support.') from exc
        if not request:
            return dict(before, applied=False, notice=NOTICE)
        if before['streaming'] or before['coax_active']:
            raise ValueError('Stop playback before changing the digital output')
        if before['fault'] or not before['available']:
            raise ValueError('Coaxial output unavailable or faulted. No route change requested.')
        enable = request == 2
        if before['requested'] == enable:
            return dict(before, applied=False, notice=NOTICE)
        token, identity = c.token, c.discovery()
        c.hello()
        if token == c.token or identity != c.discovery():
            raise ValueError('Device changed or session was not renewed')
        try:
            accepted = _status(c, request)
            verified = _status(c)
        except (EOFError, OSError, ValueError) as exc:
            raise ValueError('Route change unconfirmed. Check timbre spdif before playback.') from exc
        if (verified != accepted or verified['requested'] != enable or
                verified['fault'] or not verified['available'] or verified['streaming']):
            raise ValueError('S/PDIF readback mismatch. Keep playback paused.')
        return dict(verified, applied=True, notice=NOTICE)
