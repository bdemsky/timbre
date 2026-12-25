# SPDX-License-Identifier: Apache-2.0
"""Compose an offline startup backup from complete slots and optional EQ curves."""
from copy import deepcopy

from . import control_files as files
from .omel import SLOTS, checked_label
from .profiles import pack


def register(commands):
    cmd = commands.add_parser('arrange', allow_abbrev=False,
                              help='Arrange three profiles for the DAC buttons without connecting')
    cmd.add_argument('base', help='Backup supplying device preferences and unchanged slots')
    cmd.add_argument('output', help='New JSON backup')
    cmd.add_argument('--start', choices=SLOTS, help='Initial slot (default from base)')
    cmd.add_argument('--copy', nargs=3, action='append', default=[],
                     metavar=('DEST', 'BACKUP', 'SOURCE'), help='Copy a complete slot from an original backup')
    cmd.add_argument('--name', nargs=2, action='append', default=[],
                     metavar=('DEST', 'LABEL'), help='Set a slot label of up to eight ASCII characters')
    cmd.add_argument('--eq', nargs=2, action='append', default=[],
                     metavar=('DEST', 'FILE'), help='Replace only the EQ from AutoEQ text')


def targets(rows):
    seen = set()
    for dest, *values in rows:
        if dest not in SLOTS or dest in seen:
            raise ValueError('Expected a unique USER1, USER2 or USER3 per option')
        seen.add(dest)
        yield dest, *values


def arrange(args):
    base = files.local(args.base)
    originals = {base: files.load(base)}
    body = deepcopy(originals[base])
    body['selected_slot'] = args.start or body['selected_slot']
    banks = body['user_slots']
    for dest, path, src in targets(args.copy):
        if src not in SLOTS:
            raise ValueError('Expected a source USER1, USER2 or USER3')
        path = files.local(path)
        if path not in originals:
            originals[path] = files.load(path)
        bank = originals[path]['user_slots'][src]
        if dest != 'USER3' and (bank['listening']['mode'] == 4 or
                                bank.get('renderer', [0, 0])[1] == 14):
            raise ValueError('Expansive requires USER3')
        banks[dest] = deepcopy(bank)
    for dest, label in targets(args.name):
        if len(label) > 8:
            raise ValueError('Use at most eight characters')
        banks[dest]['name'] = checked_label(label)
    for dest, path in targets(args.eq):
        source = files.local(path)
        if source.stat().st_size > 65536:
            raise ValueError('AutoEQ text exceeds 64 KiB')
        curve = files.imported(source.read_text(encoding='utf-8-sig'))
        profile = banks[dest]['profile']
        for field in ('eq', 'preamp_db', 'bands'):
            profile[field] = curve[field]
        pack(profile)
    # Composed profiles are new drafts, never live write credentials.
    for bank in banks.values():
        bank['revision'] = 0
    files.write_backup(body, args.output)
    return dict(offline=True, applied=False, output=str(args.output),
                selected_slot=body['selected_slot'], settings=body['settings'],
                slots={key: dict(name=b['name'], bands=len(b['profile']['bands']),
                                 preamp_db=b['profile']['preamp_db']) for key, b in banks.items()})
