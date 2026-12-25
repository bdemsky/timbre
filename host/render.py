# SPDX-License-Identifier: Apache-2.0
"""Read stereo WAV files."""
from pathlib import Path
import wave


ROOT = Path(__file__).resolve().parents[1]


def read_stereo(source):
    path = source.resolve()
    if ROOT not in path.parents or path.suffix.lower() != '.wav' or not path.is_file():
        raise ValueError("Choose a local test WAV")
    with wave.open(str(path), 'rb') as stream:
        if stream.getnchannels()!=2 or stream.getcomptype()!='NONE':
            raise ValueError("Expected uncompressed stereo PCM")
        frames = stream.getnframes()
        bits, rate = 8*stream.getsampwidth(), stream.getframerate()
        pcm = stream.readframes(frames)
        if len(pcm) != frames * (bits//4):
            raise ValueError("Incomplete PCM file")
    return pcm, rate, bits
