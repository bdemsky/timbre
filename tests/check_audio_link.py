# SPDX-License-Identifier: GPL-3.0-only
"""Encoder in JavaScript, simulated phone path, decoder in C. Synthetic
music only: pink noise and bursts of white noise standing in for cymbals."""
import json, subprocess, sys, tempfile, warnings
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import numpy as np
warnings.filterwarnings('ignore')
root = Path(__file__).resolve().parents[1]
(root/'build').mkdir(exist_ok=True)
scratch = tempfile.TemporaryDirectory(dir=root/'build')
out = Path(scratch.name)
subprocess.run(['cc','-std=c11','-O2','-Wall','-Wextra','-Werror','-fsanitize=undefined,address',
                '-I',root/'firmware/include',root/'firmware/src/audio_link.c',root/'tests/audio_link_decode.c','-o',out/'decode'], check=True)

def sound(frames, rate):
    js = ("const linkSound=Function(require(\"fs\").readFileSync(process.argv[1])+\";return linkSound\")();const [f,r]=JSON.parse(process.argv[2]);"
          "for(const b of f)process.stdout.write(Buffer.from(linkSound(b,r,1).buffer))")
    raw = subprocess.run(['node','-e',js,str(root/'web/link.js'),json.dumps([frames,rate])],
                         check=True, stdout=subprocess.PIPE).stdout
    return np.frombuffer(raw,'<f4').astype(float)

def resample(x, a, b):
    n = round(len(x)*b/a); X = np.fft.rfft(x); Y = np.zeros(n//2+1, complex)
    k = min(len(X),len(Y)); Y[:k] = X[:k]
    return np.fft.irfft(Y,n)*n/len(x)

def music(rng, n, rate, level, bright):
    f = np.fft.rfftfreq(n,1/rate)
    x = np.fft.irfft((rng.normal(size=f.size)+1j*rng.normal(size=f.size))/np.sqrt(np.maximum(f,20)),n)
    x *= 10**(level/20)/np.sqrt(np.mean(x*x))
    t = np.arange(n)/rate
    return x + 10**(bright/20)*rng.normal(size=n)*np.exp(-(t%.5)/.08)

def run(case):
    name, page, dac, tone, level, bright, volume, size, count = case
    rng = np.random.default_rng(page+dac+size-tone)
    frames = [[int(v) for v in rng.integers(0,256,size)] for _ in range(count)]
    x = sound(frames, page)*10**(tone/20)
    if page != dac: x = resample(x, page, dac)
    if level is not None: x = x + music(rng, len(x), dac, level, bright)
    x = np.clip(x,-1,1)*10**(volume/20)
    y = np.clip(np.round(x*2**23),-2**23,2**23-1).astype('<i4')
    r = subprocess.run([out/'decode',str(dac)], input=y.tobytes(), capture_output=True, check=True)
    got = r.stdout.decode().split()
    sent = [bytes(f).hex() for f in frames]
    wrong = [g for g in got if g not in sent]
    return name, len(got)-len(wrong), count, len(wrong), r.stderr.decode().strip()

cases = [
    ('silence behind it, 48 kHz',          48000,48000,-20,None,0,0,4,60),
    ('silence behind it, 44.1 kHz',        44100,44100,-20,None,0,0,4,60),
    ('page 48, DAC 44.1 kHz',              48000,44100,-20,-18,-45,0,4,60),
    ('page 44.1, DAC 48 kHz',              44100,48000,-20,-18,-45,0,4,60),
    ('music, tones at -20 dB',             48000,48000,-20,-18,-45,0,4,60),
    ('music, tones at -30 dB',             48000,48000,-30,-18,-45,0,4,60),
    ('music, tones at -36 dB',             48000,48000,-36,-18,-45,0,4,60),
    ('bright cymbals, tones at -30 dB',    48000,48000,-30,-18,-30,0,4,60),
    ('bright cymbals, tones at -20 dB',    48000,48000,-20,-18,-30,0,4,60),
    ('phone volume 40 dB down',            48000,48000,-30,-18,-45,-40,4,60),
    ('phone volume 60 dB down',            48000,48000,-30,-18,-45,-60,4,60),
    ('32-byte messages in music',          48000,48000,-30,-18,-45,0,32,20),
    ('music alone, no tones',              48000,48000,-200,-18,-30,0,32,60),
]
if __name__ == '__main__':
    with ThreadPoolExecutor(4) as pool: rows = list(pool.map(run,cases))
    for name, good, count, wrong, note in rows: print(f'{name:36} {good:3}/{count} wrong {wrong}  {note}')
    if any(r[3] for r in rows): sys.exit('A corrupted message was accepted')
    if any(r[1]!=r[2] for r in rows[:6]) or rows[-1][1]: sys.exit('An ordinary case failed')
