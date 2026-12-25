# SPDX-License-Identifier: GPL-3.0-only
"""Measure and check a linked Timbre image. Never touches a device."""
import hashlib
import struct
import sys
from pathlib import Path

BASE = 0x48000000
LIMIT = 0x36000         # Sectors 54 to 63 belong to the DAC, not to us.
# Entry jumps and recovery code. This path lets a damaged image fall back to
# the DAC's own downloader. A changed hash needs a hardware test first.
RECOVERY = '03ceda8a25ca3d99fff5a433d0cfc9267bd49d5c853b31eb4630b0e9f6e82386'


def recovery(data):
    return hashlib.sha256(data[:4] + data[96:0x4a0] + data[4096:4100]).hexdigest()


def check(data):
    word = lambda i: struct.unpack_from('<I', data, i)[0]
    def need(ok, what):
        if not ok:
            raise SystemExit('Bad image: ' + what)
    need(4100 <= len(data) <= LIMIT and len(data) % 4 == 0, 'size')
    need(data[4:8] == b'SPV@' and word(8) == BASE + 4096 and word(12) == 0x4f414d41, 'header')
    need(word(16) == 0xc000 and word(28) == 4 and data[32:36] == b'CPU\0', 'header fields')
    need(word(36) == BASE and word(40) == len(data), 'length')
    for i, name in enumerate((b'MOD\0', b'PBK\0', b'EXT\0')):
        need(data[48+16*i:52+16*i] == name and word(52+16*i) == BASE + 0x38000, 'device records')
    need(sum(data) - sum(data[44:48]) & 0xffffffff == word(44), 'checksum')
    need(recovery(data) == RECOVERY, 'recovery code changed')


if __name__ == '__main__':
    command, name = sys.argv[1:]
    image = Path(name).read_bytes()
    if command == 'sum':
        if image[44:48] != bytes(4):
            raise SystemExit('Expected an empty checksum field')
        print(f'timbre_sum = {sum(image) & 0xffffffff};')
    elif command == 'check':
        check(image)
        print(f'Timbre.bin: {len(image)} of {LIMIT} bytes, SHA-256 {hashlib.sha256(image).hexdigest()}')
    else:
        raise SystemExit('usage: image.py sum|check file')
