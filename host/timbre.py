# SPDX-License-Identifier: Apache-2.0
"""Inspect or edit Timbre settings on macOS. Outputs JSON."""
import argparse
import json
import sys
from time import sleep
from .control_files import local, publish_backup
from . import arrange, device, eq_editor, native, scene, target_eq
from .device import edit, query
from .telemetry import compare, endpoint_delta, read_accessory, read_gpio, read_buttons, read_controls, read_meters, read_stack
from .omel import DIRECT_TRIMS, GENRES, MODES, RENDERERS, SLOTS, measured_params
from .controls import scaled, CHOICES, LAB


def main(argv=None):
    p = argparse.ArgumentParser(prog='timbre', usage='%(prog)s [-v] COMMAND [OPTIONS]',
                                description=__doc__+'\n\n'+native.usage(),
                                formatter_class=argparse.RawDescriptionHelpFormatter, allow_abbrev=False)
    p.add_argument('-v', '--verbose', action='store_true', help='Send OMEL operation metadata to stderr')
    commands = p.add_subparsers(prog=p.prog, dest='command', required=True, metavar='COMMAND')
    from . import flash
    native.register(commands)
    eq_editor.register(commands)
    target_eq.register(commands)
    arrange.register(commands)
    trio = commands.add_parser('listening-set', allow_abbrev=False,
                               help='Build a Dry, 30° speakers and Panorama 3D backup offline')
    trio.add_argument('autoeq', help='Parametric EQ text file')
    trio.add_argument('output', help='New JSON backup')
    trio.add_argument('--match', action='store_true', help='Match renderer levels locally at 48 kHz')
    trio.add_argument('--start', choices=SLOTS, default='USER1', help='Initial listening slot')
    extract = commands.add_parser('extract-settings', allow_abbrev=False,
                                  help='Recover startup or saved profiles from a local Timbre backup')
    extract.add_argument('image', help='Personalized program, or saved settings dump with --journal')
    extract.add_argument('--journal', action='store_true',
                         help='Read layout-v1 banks from a 256 KiB snapshot or 8 KiB bank pair')
    extract.add_argument('--previous', action='store_true',
                         help='With --journal, recover the older of two confirmed saves')
    extract.add_argument('output', help='New JSON backup')
    extract.add_argument('--sha256', help='Optional independent file digest')
    prepare = commands.add_parser('prepare-settings', allow_abbrev=False,
                                  help='Embed a backup in a personal firmware file offline')
    prepare.add_argument('image', nargs='?', default='release/Timbre.bin', help='Trusted template, defaults to release/Timbre.bin')
    prepare.add_argument('backup', help='Controller backup JSON or earlier personal Timbre .bin')
    prepare.add_argument('output', help='New program file')
    prepare.add_argument('--sha256', help='Trusted digest when using an external template')
    restore = commands.add_parser('restore', allow_abbrev=False, help='Preview a backup or restore it to the DAC')
    restore.add_argument('file')
    restore.add_argument('--expect', type=int, nargs=3, metavar=('USER1','USER2','USER3'))
    restore.add_argument('--before', help='New file for pre-restore backup')
    plan = restore.add_mutually_exclusive_group()
    plan.add_argument('--dry-run', action='store_true', help='Validate the backup offline')
    plan.add_argument('--yes', action='store_true', help='Apply after checking all revisions and saving a backup')
    again = commands.add_parser('restart', allow_abbrev=False, help='Start the DAC firmware again without unplugging it')
    again.add_argument('--yes', action='store_true', help='Pause playback and take headphones off first')
    rom = commands.add_parser('enter-rom', allow_abbrev=False, help='Request ROM while idle on supported builds')
    rom.add_argument('--wait-port', type=lambda s:int(s,0), help='Wait for a fresh USB attachment at this locationID and verify ROM')
    entry = rom.add_mutually_exclusive_group()
    entry.add_argument('--check', action='store_true', help='Read host interlocks only, without requesting a reset')
    entry.add_argument('--yes', action='store_true', help='Pause playback and take headphones off before reset')
    commands.add_parser('lab-list', help='List the 24 LAB choices offline')
    commands.add_parser('protocol', help='Identify the connected OMEL endpoint')
    for name in ('info','read','compare','eq-show','meters'):
        sub = commands.add_parser(name, allow_abbrev=False)
        sub.add_argument('--json', action='store_true', help='JSON is the default')
        if name == 'meters':
            sub.add_argument('--first-overrun', action='store_true',
                             help='Include latched USB packet gap and previous pass costs if available')
            sub.add_argument('--controls', action='store_true',
                             help='Include selected slot, listening mode, renderer, bypass and volume')
            sub.add_argument('--watch', action='store_true',
                             help='Print a JSON line per sample with a one-second pause between samples')
            sub.add_argument('--count', type=int, help='Stop --watch after this many samples')
        if name in ('info','read','eq-show'):
            scope = sub.add_mutually_exclusive_group()
            scope.add_argument('--all', action='store_true')
            scope.add_argument('--slot', choices=SLOTS)
    commands.add_parser('discover', help='Check the OMEL version and capabilities')
    commands.add_parser('health', help='Read stream state, meters and fault counters')
    probe = commands.add_parser('bank-check', allow_abbrev=False,
                                help='Read both cached sector checksums from the read-only probe')
    reference = probe.add_mutually_exclusive_group()
    reference.add_argument('--expect-backup', metavar='FILE',
                           help='Compare against an 8 KiB bank pair or a 256 KiB post-install backup')
    reference.add_argument('--expect-crc32', nargs=2, metavar=('BANK_A','BANK_B'),
                       help='Compare against two eight-digit hex CRCs from an independent backup')
    commands.add_parser('buttons', help='Read cached button contacts, last gesture and HID delivery state')
    commands.add_parser('accessory', help='Read boot ADC2 and the last valid GPIO scan, if available')
    commands.add_parser('diagnostics', help='Read Idle clock and converter captures')
    store = commands.add_parser('store', allow_abbrev=False,
                                help='Save what plays as USER1, USER2 or USER3 and go on with that profile')
    store.add_argument('value', choices=SLOTS)
    store.add_argument('--yes', action='store_true', help='Replace that profile')
    commands.add_parser('snapshot', help='Read status and all three user profiles')
    for name in ('profile','open-read'):
        profile = commands.add_parser(name, help='Inspect one user slot'+(' with live telemetry' if name == 'open-read' else ''))
        profile.add_argument('--slot', choices=SLOTS, default=SLOTS[0])
    commands.add_parser('backup', help='Export settings and user profiles').add_argument('file', nargs='?', help='New file')
    select = commands.add_parser('slot', allow_abbrev=False, help='Load a profile, dropping changes that were not saved, or bypass EQ')
    select.add_argument('value', choices=(*SLOTS, 'OFF', *GENRES))
    select.add_argument('--expect', type=int,
                        help='Expected target revision, or USER1 revision for OFF or temporary genres')
    choice = select.add_mutually_exclusive_group()
    choice.add_argument('--yes', action='store_true', help='Make this change on the DAC')
    choice.add_argument('--dry-run', action='store_true', help='Validate offline')
    switches = {k:v for k,v in CHOICES.items() if k not in ('dre','supply')}
    for name in (*switches, 'lab', 'direction', 'emulation', 'width', 'vol-steps', 'name', 'personal', 'renderer', 'select', 'balance', 'bypass', 'listen', 'eq-load', 'eq-reset', 'preamp', 'scene'):
        sub = commands.add_parser(name, allow_abbrev=False, help='Change a setting and read it back')
        if name in ('name','lab','direction','emulation','listen'):
            sub.add_argument('user', nargs='?', choices=SLOTS, help='USER slot, or pass --slot instead')
            sub.add_argument('--slot', choices=SLOTS)
        elif name not in (*switches, 'balance', 'bypass', 'width', 'vol-steps'):
            default = name in ('eq-load', 'eq-reset')
            sub.add_argument('--slot', required=not default, default=SLOTS[0] if default else None,
                             choices=SLOTS)
        sub.add_argument('--expect', type=int, help='Expected slot revision, required for --yes')
        choice = sub.add_mutually_exclusive_group()
        choice.add_argument('--yes', action='store_true', help='Make this change on the DAC')
        choice.add_argument('--dry-run', action='store_true', help='Validate offline')
        if name in ('eq-load', 'eq-reset'):
            sub.add_argument('--select', action='store_true',
                             help='Select the edited slot and clear bypass after verification')
            if name == 'eq-load':
                sub.add_argument('--name', help='Also rename the profile (up to 8 printable ASCII characters)')
        if name=='scene':
            source=sub.add_mutually_exclusive_group(required=True)
            source.add_argument('--preset',choices=scene.NAMES)
            source.add_argument('--file', help='JSON scene file')
            source.add_argument('--clear',action='store_true',help='Remove the custom scene')
            sub.add_argument('--matched',action='store_true',help='Use the level-matched preset')
        elif name in ('lab','direction'):
            sub.add_argument('value',type=int,choices=range(1,25) if name=='lab' else (15,30,75))
            sub.add_argument('--trim')
        elif name=='emulation':
            sub.add_argument('levels',type=int,nargs=3,choices=range(0,101,20))
        elif name in switches:
            sub.add_argument('value', choices=switches[name][1])
        elif name in ('name','personal'):
            sub.add_argument('value', type=json.loads if name == 'personal' else str)
        elif name in ('width','vol-steps'):
            sub.add_argument('value', type=int)
        elif name in ('listen','renderer'):
            labs = tuple(f'lab{i:02d}' for i in range(1,25))
            sub.add_argument('mode', choices=MODES+labs if name == 'listen' else RENDERERS)
            if name == 'renderer':
                for label in ('direct','early','late'):
                    sub.add_argument('--'+label, type=int, default=100, metavar='PERCENT')
            sub.add_argument('strength', type=int, choices=range(0,101,20))
            sub.add_argument('trim', help='Attenuation in dB, -12 through 0')
        elif name == 'bypass':
            sub.add_argument('value', choices=('on', 'off'))
        elif name in ('balance', 'preamp'):
            sub.add_argument('db', help='Gain in dB')
        elif name == 'eq-load':
            sub.add_argument('autoeq', help='AutoEQ text file')
    diff = commands.add_parser('compare-backups', help='Compare two checked profile backups offline')
    diff.add_argument('before')
    diff.add_argument('after')
    args = p.parse_args(argv)
    slot = getattr(args, 'slot', SLOTS[0])
    if hasattr(args, 'user'):
        if (args.user is None) == (slot is None):
            p.error('Supply exactly one USER slot, either positionally or with --slot')
        slot = slot or args.user
    log_token = device.verbose.set(args.verbose)
    try:
        if args.command == 'eq-edit':
            data = eq_editor.preview(args)
        elif args.command == "eq-target":
            data = target_eq.preview(args)
        elif args.command == 'arrange':
            data = arrange.arrange(args)
        elif args.command == 'listening-set':
            from .control_files import listening_set
            data = listening_set(args.autoeq,args.output,args.start,match_levels=args.match)
        elif args.command == 'capabilities':
            data = native.inventory(args.connected)
        elif args.command == 'serial':
            from .factory import serial_command
            data = serial_command(args)
        elif args.command == 'spdif':
            from . import spdif
            data = spdif.select(args)
        elif args.command == 'uac':
            from .usb_class import select_class
            data = select_class(args)
        elif args.command == 'mic':
            data = native.microphone(args)
        elif args.command in ('journal', 'save'):
            from . import journal
            data = journal.command(args)
        elif args.command in native.PREFS:
            data = native.setting(args)
        elif args.command == 'factory-reset':
            data = native.defaults(args)
        elif args.command == 'store':
            if not args.yes:
                raise ValueError('Replacing a profile requires --yes')
            with device.session(write=True) as c:
                data = c.keep(SLOTS.index(args.value)+1)
                if data is None:
                    raise ValueError('This needs newer DAC firmware')
                data['selected'] = SLOTS[data['selected']-1]
        elif args.command == 'match':
            data = native.matched(args)
        elif args.command == 'buttons':
            with device.session() as connection:
                data = dict(buttons=read_buttons(connection))
        elif args.command == 'accessory':
            with device.session() as connection:
                data = dict(boot_accessory=read_accessory(connection), gpio=read_gpio(connection))
        elif args.command == 'stack':
            with device.session() as connection:
                data = read_stack(connection)
        elif args.command == 'meters':
            if args.count is not None and (not args.watch or args.count < 1):
                raise ValueError('--count requires --watch and a positive sample count')
            remaining = args.count
            previous = None
            while True:
                with device.session() as connection:
                    data = read_meters(connection, trace_overrun=args.first_overrun)
                    if args.controls:
                        data['controls'] = read_controls(connection)
                        data['buttons'] = read_buttons(connection)
                if not args.watch:
                    break
                packet = data.get('packet_timing')
                data['ep7_since_last_poll'] = endpoint_delta(previous, packet)
                previous = packet
                print(json.dumps(data, allow_nan=False), flush=True)
                if remaining is not None:
                    remaining -= 1
                    if not remaining:
                        return 0
                sleep(1)
        elif args.command in ('compare', 'open-read'):
            with device.session() as connection:
                if args.command == 'compare':
                    data = compare(connection)
                else:
                    data = connection.profile(SLOTS.index(slot)+1)
                    data['live'] = read_meters(connection)
        elif args.command == 'bank-check':
            import re
            expected = None
            if args.expect_backup is not None:
                from .open_hardware import bank_reference
                expected = bank_reference(args.expect_backup)
            elif args.expect_crc32:
                if any(not re.fullmatch('[0-9a-fA-F]{8}', x) for x in args.expect_crc32):
                    raise ValueError('Expected eight hex digits per sector CRC32')
                expected = [(x.lower(), None) for x in args.expect_crc32]
            data = query('bank-check', slot=slot)
            if expected:
                for bank, (crc, status) in zip('AB', expected):
                    rec = data[bank]
                    if (rec['status'] not in ('erased', 'nonblank') or
                            (status and rec['status'] != status) or rec['crc32'] != [crc]*2):
                        raise ValueError(f'Bank {bank} missing, unstable or different from backup')
                data['both_sector_checksums_match'] = True
                data['distinct_sector_checksums'] = expected[0][0] != expected[1][0]
                if not data['distinct_sector_checksums']:
                    data['warning'] = 'Identical checksums cannot distinguish bank addresses'
        elif args.command == 'extract-settings':
            from .factory import extract
            data = extract(args)
        elif args.command == 'prepare-settings':
            from .factory import prepare
            data = prepare(args)
        elif args.command == 'compare-backups':
            from .control_files import compare_backups
            data = compare_backups(args.before, args.after)
        elif args.command == 'restore' and args.dry_run:
            from .control_files import load
            data = dict(offline=True, applied=False, backup=load(args.file))
        elif args.command == 'restore':
            from .device import restore_profiles
            data = restore_profiles(args.file, args.expect, args.before, apply=args.yes)
        elif args.command == 'restart':
            if not args.yes:
                raise ValueError('Restart requires --yes and a physical Timbre')
            from .device import enter_rom
            data = enter_rom(restart=True)
        elif args.command == 'enter-rom' and args.check:
            if args.wait_port is not None:
                raise ValueError('Check the currently connected physical Timbre without --wait-port')
            from .device import check_rom_entry
            data = check_rom_entry()
        elif args.command == 'enter-rom':
            if not args.yes:
                raise ValueError('ROM entry requires --yes and a physical Timbre')
            from .device import enter_rom
            data = enter_rom() if args.wait_port is None else flash.wait_for_entry(args.wait_port)
        elif hasattr(args, 'expect'):
            if not args.dry_run and (not args.yes or args.expect is None):
                raise ValueError('Explicit --yes and --expect revision required to change a setting')
            command, value = args.command, None
            if command == 'slot':
                if args.value == 'OFF':
                    command, value = 'bypass', True
                elif args.value in GENRES:
                    command, value = 'genre', args.value
                else:
                    command, slot = 'select', args.value
            elif command in ('lab','direction'):
                if command == 'lab':
                    mode, default = f'lab{args.value:02d}', 30
                else:
                    mode, default = f'direct{args.value}', DIRECT_TRIMS[args.value]
                trim = default if args.trim is None else -scaled(args.trim, 10, -120, 0)
                command, value = 'renderer', [1, RENDERERS.index(mode),100,trim,100,100,100]
            elif command=='emulation':
                value = dict(zip(('eq','depth','room'),args.levels))
            elif command in switches:
                command, choices = switches[command]
                value = choices.index(args.value)
            elif command in ('width','vol-steps','name','personal'):
                command = 'steps' if command == 'vol-steps' else command
                value = args.value
            elif command == 'balance':
                value = scaled(args.db, 2, -12, 12)
            elif command == 'bypass':
                value = args.value == 'on'
            elif command == 'eq-load':
                command = 'autoeq'
                with local(args.autoeq).open(encoding='utf-8-sig') as source:
                    value = source.read(65537)
            elif command == 'renderer':
                value = [1, RENDERERS.index(args.mode), args.strength,
                         -scaled(args.trim, 10, -120, 0), args.direct, args.early, args.late]
            elif command == 'listen' and args.mode.startswith('lab'):
                command = 'renderer'
                value = [1, RENDERERS.index(args.mode), args.strength,
                         -scaled(args.trim, 10, -120, 0), 100, 100, 100]
            elif command == 'listen' and args.mode != 'off':
                command = 'renderer'
                value = measured_params(SLOTS.index(slot)+1, args.mode, args.strength,
                                        -scaled(args.trim, 10, -120, 0))
            elif command == 'listen':
                command = 'mode'
                value = dict(mode=MODES.index(args.mode), strength=args.strength,
                             trim_tenths=-scaled(args.trim, 10, -120, 0))
            elif command == 'scene':
                if args.matched and not args.preset:
                    raise ValueError('--matched requires --preset')
                if args.preset:
                    value = scene.preset(args.preset, args.matched)
                elif args.file:
                    path = local(args.file)
                    if path.stat().st_size > 65536:
                        raise ValueError('Use a scene JSON file up to 64 KiB')
                    value = json.loads(path.read_text(encoding='utf8'))
                    if not isinstance(value, dict):
                        raise ValueError('Expected a scene object')
            elif command == 'preamp':
                value = scaled(args.db, 100, -6000, 0)/100
            data = edit(command, slot=slot, revision=0 if args.expect is None else args.expect,
                        value=value, preview=args.dry_run, select_after=getattr(args, 'select', False),
                        label=getattr(args, 'name', None))
            if args.dry_run:
                data['expected_revision'] = args.expect
        elif args.command == 'lab-list':
            data = dict(enumerate(LAB, 1))
        else:
            if getattr(args, 'all', False):
                slot = 'all'
            data = query(args.command, slot=slot)
        text = json.dumps(data, indent=2, allow_nan=False)
        if args.command == 'backup' and args.file:
            publish_backup(data, args.file)
        else:
            print(text)
    except KeyboardInterrupt:
        if args.command == 'meters' and args.watch:
            return 130
        raise
    except (OSError, ValueError, RuntimeError, EOFError, ArithmeticError) as error:
        print(p.prog+':', error, file=sys.stderr)
        return 1
    finally:
        device.verbose.reset(log_token)
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
