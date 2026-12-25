# SPDX-License-Identifier: Apache-2.0
"""One-shot USB class selection on dual-class Timbre builds."""
import time

from . import device, flash


def _request(client, target=0):
    reply = client.ask(28, payload=b'TIMBRE-UAC'+bytes([target]))
    if (reply[26:30] != bytes([client.uac, target, 1, int(bool(target) and target != client.uac)]) or
            any(reply[30 if target else 38:60])):
        raise ValueError('Unexpected USB class response')
    return reply[30:38]


def _identity():
    found = flash._candidates(flash.inventory())
    if not found:
        return None
    if len(found) != 1 or found[0]['idVendor'] != 0x2972:
        raise ValueError('Connect just one Timbre application device')
    port = found[0].get('locationID')
    if type(port) is not int or not 0 < port <= 0xffffffff:
        raise ValueError('Missing USB locationID')
    return port, 1 if found[0]['idProduct'] == 0x127 else 2


def _verify(port, target, token):
    deadline = time.monotonic()+10
    while time.monotonic() < deadline:
        current = _identity()
        if current and current[0] != port:
            raise ValueError('USB location changed during rediscovery')
        if current == (port, target):
            try:
                with device.session(port=port, class_target=0) as client:
                    if client.uac != target or _request(client) != token:
                        raise ValueError('USB class or switch receipt did not match on reconnect')
                    return client.discovery()
            except device.BridgeUnavailable:
                pass  # USB registry entry may precede the HID interface.
        time.sleep(0.15)
    raise TimeoutError('USB class change unverified. Run timbre uac to check the current mode.')


def select_class(args):
    target = int(args.value[0]) if args.value else 0
    if not target and (args.yes or args.dry_run):
        raise ValueError('Select 1.0 or 2.0')
    if target and not (args.yes or args.dry_run):
        raise ValueError('Pause playback and use --yes to allow USB reconnection or --dry-run to preview')
    preview = dict(requested=args.value, applied=False)
    if args.dry_run:
        return preview
    identity = _identity()
    if not identity:
        raise ValueError('No Timbre application device found')
    port, old = identity
    with device.session(port=port, class_target=target) as client:
        if client.uac != old:
            raise ValueError('USB class changed before discovery')
        try:
            _request(client)
        except (EOFError, OSError) as exc:
            raise ValueError('USB class query unavailable. Check the connection and dual-class firmware.') from exc
        if not target or target == old:
            return dict(preview, **client.discovery(), port=hex(port))
        meters = client.meters()
        if meters['running'] or meters['alternate'] or meters['failure'] != 'none':
            raise ValueError('Stop playback and check device health before switching USB class')
        prior = client.discovery()
        old_token = client.token
        client.hello()
        if client.discovery() != prior or client.token == old_token:
            raise ValueError('USB identity changed or session was not renewed')
        token = client.token
        _request(client, target)
    verified = _verify(port, target, token)
    return dict(verified, requested=args.value, previous=old, applied=True, port=hex(port))
