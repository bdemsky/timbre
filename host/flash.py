# SPDX-License-Identifier: Apache-2.0
"""Check program images and find the DAC. The web page does the installing."""
import hashlib
import plistlib
import re
import struct
import subprocess

from .control_files import local
from .profiles import ROOT

LIMIT = 0x38000  # Stock ceiling and header tail pointer, independent of app limit.
PROGRAM_LIMIT = 0x36000
BASE = 0x48000000
# Linked Session primary jump, recovery and exit, secondary jump.
RECOVERY_SHA256 = '03ceda8a25ca3d99fff5a433d0cfc9267bd49d5c853b31eb4630b0e9f6e82386'


def validate(data, kind, expected):
    if kind not in ('open', 'stock') or not 4100 <= len(data) <= LIMIT or len(data) % 4:
        raise ValueError('Expected a word-aligned Melody program of 4100 to 229376 bytes')
    if kind == 'open' and len(data) > PROGRAM_LIMIT:
        raise ValueError('Program overlaps reserved settings banks')
    digest = hashlib.sha256(data).hexdigest()
    if not re.fullmatch('[0-9A-Fa-f]{64}', expected) or digest != expected.lower():
        raise ValueError('Program does not match the trusted release SHA-256')
    _, marker, reset, config, extent, date, time, count, cpu, base, size, checksum = struct.unpack_from(
        '<I4s6I4s3I', data)
    if (marker != b'SPV@' or reset != BASE+4096 or config & 3 != 1 or extent != 49152 or
            count != 4 or cpu != b'CPU\0' or base != BASE or size != len(data) or
            (kind == 'open' and config != 0x4f414d41)):
        raise ValueError('Unexpected Melody program header or declared length')
    for i, tag in enumerate((b'MOD', b'PBK', b'EXT')):
        if data[48+i*16:64+i*16] != struct.pack('<4sIII', tag, BASE+LIMIT, 0, 0):
            raise ValueError('Unexpected device tail reference')
    for offset in (date-base, time-base):
        if offset < 96 or not re.match(rb'[ -~]+\x00', data[offset:]):
            raise ValueError('Invalid build metadata reference')
    if sum(data[:44]) + sum(data[48:]) != checksum:
        raise ValueError('ROM checksum mismatch')
    recovery = None
    if kind == 'open':
        recovery = hashlib.sha256(data[:4]+data[96:0x4a0]+data[4096:4100]).hexdigest()
        if recovery != RECOVERY_SHA256:
            raise ValueError('Unrecognized Timbre recovery code or entry jumps')
    return dict(kind=kind, size=size, sha256=digest, checksum=hex(checksum),
                recovery_sha256=recovery, action='checked')


def _candidates(nodes):
    # macOS can serialize the whole IOUSB plane as one root dictionary.
    if isinstance(nodes, dict):
        nodes = [nodes]
    def walk(items):
        if not isinstance(items, list):
            raise ValueError('Invalid USB registry tree')
        for node in items:
            if not isinstance(node, dict):
                raise ValueError('Invalid USB registry node')
            yield node
            yield from walk(node.get('IORegistryEntryChildren', []))
    return [n for n in walk(nodes) if (n.get('idVendor'), n.get('idProduct')) in
                  ((0x0666, 0x0888), (0x2972, 0x0126), (0x2972, 0x0127))]


def check_port(nodes, port):
    candidates = _candidates(nodes)
    if len(candidates) != 1:
        raise ValueError('Connect only the intended Melody in ROM mode')
    n = candidates[0]
    if (n['idVendor'] != 0x0666 or n.get('locationID') != port or
            n.get('USB Product Name') != 'USB20' or n.get('USB Vendor Name') != 'ACTT'):
        raise ValueError('Expected ACTT USB20 in ROM mode on the approved locationID')


def inventory():
    try:
        raw = subprocess.check_output(['/usr/sbin/ioreg', '-p', 'IOUSB', '-l', '-a'], timeout=5)
        return plistlib.loads(raw)
    except (subprocess.SubprocessError, plistlib.InvalidFileException) as exc:
        raise ValueError('Unable to verify USB device') from exc


def wait_for_entry(port, seconds=90, *, already_sent=False):
    """Observe removal, then one fresh attachment. Never repeat a reset request."""
    import time
    from .device import BridgeUnavailable, enter_rom
    if not 0 < port <= 0xffffffff:
        raise ValueError('Specify the physical USB locationID')
    deadline = time.monotonic() + seconds
    disconnected = False
    sent = already_sent
    while time.monotonic() < deadline:
        nodes = inventory()
        found = _candidates(nodes)
        if not found:
            disconnected = True
        elif len(found) != 1 or found[0].get('locationID') != port:
            raise ValueError('Unexpected device or USB location. Aborting.')
        elif found[0]['idVendor'] == 0x0666:
            check_port(nodes, port)
            return dict(action='ROM verified', port=hex(port), requested=sent)
        elif disconnected and not sent:
            if found[0]['idProduct'] not in (0x126, 0x127):
                raise ValueError('Unexpected USB identity')
            # IOUSB registration may precede the HID service. Only retry
            # before the bridge is open. Never retry HELLO or a request here.
            try:
                enter_rom(port, expected_uac=1 if found[0]['idProduct']==0x127 else 2)
            except BridgeUnavailable:
                pass
            else:
                sent = True
                deadline = time.monotonic() + 10
        time.sleep(.08)
    raise TimeoutError('No verified ROM attachment. Do not flash.')


def local_pin():
    path = local(ROOT/'release/Timbre.bin.sha256')
    if not path.is_file():
        raise ValueError('release/Timbre.bin.sha256 is missing. Supply --sha256')
    digest = path.read_text(encoding='ascii').split()[0]
    if not re.fullmatch('[a-f0-9]{64}', digest):
        raise ValueError('Invalid release/Timbre.bin.sha256')
    return digest
