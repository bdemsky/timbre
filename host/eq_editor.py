# SPDX-License-Identifier: Apache-2.0
"""Read a USER bank or local file and prepare a portable, corrected EQ."""
from decimal import Decimal

from . import control_files, device
from .omel import SLOTS
from .profiles import units


def register(commands):
    p = commands.add_parser('eq-edit', allow_abbrev=False,
                            help='Preview, edit and export parametric EQ without device writes')
    source = p.add_mutually_exclusive_group()
    source.add_argument('--file', help='Start from an AutoEQ text file')
    source.add_argument('--backup', help='Start from a verified backup (defaults to selected slot)')
    p.add_argument('--slot', choices=SLOTS,
                   help='Read a stored bank from the backup or, without --backup, the DAC')
    band = ('TYPE', 'HZ', 'DB', 'Q')
    p.add_argument('--set', dest='replace', nargs=5, action='append', metavar=('N', *band),
                   help='Replace original band N (1-based)')
    p.add_argument('--remove', type=int, action='append', metavar='N', help='Remove original band N')
    p.add_argument('--add', nargs=4, action='append', metavar=band,
                   help='Append PK, LSC or HSC. Repeat for more bands')
    p.add_argument('--preamp', metavar='DB', help='Requested gain from -60 through 0 before headroom correction')
    p.add_argument('--output', help='Write a new .txt file for eq-load or listening-set')


def _band(kind, hz, db, q):
    if kind not in ('PK', 'LSC', 'HSC'):
        raise ValueError('Use PK, LSC or HSC')
    return dict(kind=kind, hz=units(hz, 1, 20, 20000),
                db=units(db, 100, -18, 18)/100, q=units(q, 1000, Decimal('.1'), 20)/1000)


def _text(preamp, bands):
    lines = [f'Preamp: {preamp:.2f} dB']
    for i, band in enumerate(bands, 1):
        lines.append(f"Filter {i}: ON {band['kind']} Fc {band['hz']} Hz "
                     f"Gain {band['db']:.2f} dB Q {band['q']:.3f}")
    return '\n'.join(lines)+'\n'


def preview(a):
    if a.file is not None and a.slot:
        raise ValueError('Choose a file or a USER slot')
    slot = a.slot
    revision = None
    if a.file is not None:
        source = control_files.local(a.file)
        if source.stat().st_size > 65536:
            raise ValueError('AutoEQ text exceeds 64 KiB')
        profile = control_files.eq_draft(source.read_text(encoding='utf-8-sig'))
    elif a.backup is not None or slot:
        if a.backup is not None:
            backup = control_files.load(a.backup)
            slot = slot or backup['selected_slot']
            bank = backup['user_slots'][slot]
        else:
            with device.session() as client:
                bank = client.read(SLOTS.index(slot)+1)
        revision = bank['revision']
        profile = bank['profile']
        if not profile['eq'] and profile['bands']:
            raise ValueError('EQ is disabled. Export a backup to preserve inactive bands.')
    else:
        profile = dict(preamp_db=0, bands=[])

    # Keep all indices relative to the input even when removals are interleaved.
    original = profile['bands']
    edits = {}
    for raw in (a.replace or []) + [[n] for n in a.remove or []]:
        index = int(raw[0])
        if index in edits or not 1 <= index <= len(original):
            raise ValueError('Choose distinct band numbers from the original EQ')
        edits[index] = _band(*raw[1:]) if len(raw)>1 else None
    bands = [band for i,b in enumerate(original,1) if (band := edits.get(i,b)) is not None]
    bands.extend(_band(*args) for args in a.add or [])
    if not 1 <= len(bands) <= 10:
        raise ValueError('Choose 1 to 10 bands. Use eq-reset for an empty bank.')
    requested = profile['preamp_db'] if a.preamp is None else units(a.preamp,100,-60,0)/100
    # Go through exactly the same all-rate headroom and quantization path as eq-load.
    checked = control_files.imported(_text(requested, bands))
    text = _text(checked['preamp_db'], checked['bands'])
    if a.output is not None:
        with control_files.local(a.output).open('x', encoding='utf8') as dest:
            dest.write(text)
    return dict(slot=slot, source_revision=revision, requested_preamp_db=requested,
                preamp_db=checked['preamp_db'], bands=checked['bands'], autoeq=text,
                output=a.output, applied=False)
