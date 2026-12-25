# SPDX-License-Identifier: Apache-2.0
"""Offline OMEL read-only client. No device discovery or physical transport."""
import struct
from .profiles import frame


def request(token, op=1, seq=0, page=0, revision=0, slot=1, *, uac=2):
    if uac not in (1,2):
        raise ValueError("Unknown USB audio class")
    header=b'OMEL\0\0\1'+bytes([op])+token
    if op==1:
        return frame(header+bytes(43))
    return frame(header+struct.pack('<BBBIBB',seq,slot,page,revision,uac,0)+bytes(34))
