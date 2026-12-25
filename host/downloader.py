# SPDX-License-Identifier: Apache-2.0
"""Explicitly ask one Timbre to enter ROM. Never erase or flash."""
import secrets
import struct
import zlib


def request(exchange, *, uac=2, restart=False):
    if uac not in (1, 2):
        raise ValueError('Unknown USB audio class')
    token = secrets.token_bytes(8)
    if not any(token):
        raise ValueError('Empty token')

    def send(op, fields=b''):
        body = (b'OMEL\0\0\1' + bytes([op]) + token + fields).ljust(59, b'\0')
        packet = b'\7' + body + struct.pack('<I', zlib.crc32(body))
        a = exchange(packet)
        if (len(a) != 64 or a[:8] != packet[:8] or a[8] != op+128 or a[9:17] != token
                or zlib.crc32(a[1:60]) != int.from_bytes(a[60:], 'little')):
            raise ValueError('Invalid downloader response')
        return a[17:60]

    hello = send(1)
    allowed = (152, 184) if uac == 1 else (8, 24, 56, 88, 120)
    if hello[:3] != b'\0\1\0' or hello[3] not in allowed or any(hello[4:]):
        raise ValueError('Unexpected OMEL identity')
    header = struct.pack('<BBBIBB', 1, 1, 0, 0, uac, 0)
    reply = send(25, header+(b'MELODY-RUN' if restart else b'MELODY-ROM'))
    if reply[8] == 4:
        raise ValueError('Timbre is playing. Stop playback, then ask again')
    if reply != header+b'ACCEPTED'+bytes(26):
        raise ValueError('Downloader request not accepted')
