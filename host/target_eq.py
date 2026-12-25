# SPDX-License-Identifier: Apache-2.0
"""Offline headphone transfer from two corrections to a common reference."""
import math

from . import control_files as files
from .eq_editor import _text


def register(commands):
    p = commands.add_parser('eq-target', allow_abbrev=False,
                            help='Derive headphone tuning from two same-reference AutoEQ files')
    p.add_argument('source', help='Correction for the headphones you wear')
    p.add_argument('target', help='Correction for the headphones to emulate')
    p.add_argument('--fit', action='store_true', help='Allow an approximate ten-band fit')
    p.add_argument('--output', help='New AutoEQ text file')


def _curve(band, grid):
    g, k, dry, mix, low = files._shape(band, 48000)
    result = []
    for w in grid:
        x = w/g
        real, imag = 1-x*x, k*x
        result.append(20*math.log10(math.hypot(dry*real+low, dry*imag+mix*x) /
                                    math.hypot(real, imag)))
    return result


def _fit(bands, grid):
    # Remove the section that changes the combined response least at
    # each step. Then adjust retained gains in hundredths of a dB.
    active = [(b, _curve(b, grid)) for b in bands]
    error = [0.0]*len(grid)
    def score(v):
        return sum(x*x for x in v)
    while len(active) > 10:
        best = math.inf
        for i, (_, shape) in enumerate(active):
            trial = [e-x for e,x in zip(error,shape)]
            cost = score(trial)
            if cost < best-1e-9:
                best, winner, residual = cost, i, trial
        active.pop(winner)
        error = residual
    for step in (400,200,100,50,25,10,5,2,1):
        for i,(band,shape) in enumerate(active):
            best = score(error)
            baseline = [e-x for e,x in zip(error,shape)]
            for sign in (-1,1):
                gain = round(100*band['db'])+sign*step
                if abs(gain)>1800:
                    continue
                candidate = dict(band, db=gain/100)
                response = _curve(candidate,grid)
                trial = [e+x for e,x in zip(baseline,response)]
                cost = score(trial)
                if cost < best-1e-9:
                    active[i] = candidate,response
                    best,error = cost,trial
    return [b for b,_ in active if b['db']]


def transfer(source, target, fit=False):
    a, b = files.eq_draft(source), files.eq_draft(target)
    # Identical sections cancel exactly. Adding dB at a shared center
    # with differing gains does not in general preserve the curve.
    combined = [x for x in a['bands'] if x['db']]
    for band in b['bands']:
        if band in combined:
            combined.remove(band)
        elif band['db']:
            combined.append(dict(band, db=-band['db']))
    count = len(combined)
    if count > 10 and not fit:
        raise ValueError(f'{count} bands required. Use --fit to allow a ten-band approximation.')
    grid = [math.tan(math.pi*20*1000**(i/240)/48000) for i in range(241)]
    grid.extend(math.tan(math.pi*x['hz']/48000) for x in combined)
    bands = _fit(combined,grid) if count > 10 else combined
    # Keep an identity section so a flat result remains importable.
    bands = bands or [dict(kind='PK', hz=1000, q=1, db=0)]
    profile = files.imported(_text(a['preamp_db'], bands))
    # Independent scoring against the original two responses, not the
    # reduced set. Include narrow centers in the peak, not RMS weighting.
    hz = [20*1000**(i/720) for i in range(721)] + [x['hz'] for x in a['bands']+b['bands']]
    error = [0.0]*len(hz)
    for group,sign in ((bands,1),(a['bands'],-1),(b['bands'],1)):
        for band in group:
            for i,f in enumerate(hz):
                error[i] += sign*20*math.log10(files.response(band,f))
    peak = max(range(len(hz)), key=lambda i:abs(error[i]))
    return dict(autoeq=_text(profile['preamp_db'],bands), preamp_db=profile['preamp_db'],
                bands=bands, required_bands=count, fitted=count>10, analysis_hz=48000,
                rms_db=math.sqrt(sum(x*x for x in error[:721])/721),
                peak_db=abs(error[peak]), peak_hz=hz[peak], applied=False)


def preview(args):
    def read(name):
        path=files.local(name)
        if path.stat().st_size>65536:
            raise ValueError('AutoEQ text exceeds 64 KiB')
        return path.read_text(encoding='utf-8-sig')
    result=transfer(read(args.source),read(args.target),args.fit)
    if args.output:
        with files.local(args.output).open('x',encoding='utf8') as dest:
            dest.write(result['autoeq'])
    return result
