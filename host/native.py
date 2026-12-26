# SPDX-License-Identifier: Apache-2.0
"""Reviewed CLI inventory and guarded OMEL preferences."""
import argparse
import struct

from . import control_files, device
from .controls import COMMANDS, volume_loss
from .omel import FILTERS, SLOTS, validate_listening

GROUPS = {
    'Inspect': 'protocol open-read info read compare meters buttons stack',
    'Profiles': 'listening-set arrange slot store name eq-show eq-edit eq-target eq-load eq-reset backup restore factory-reset',
    'Listening': 'listen lab-list lab direction match reference speakers emulation spatial width crossfeed',
    'Playback': 'volume mute vol-steps balance filter gain supply dre',
    'Device': 'key-mode led mic spdif uac serial',
    'Diagnostics': 'capabilities discover health snapshot profile diagnostics accessory bank-check',
    'Advanced edits': 'bypass select renderer preamp personal compare-backups',
    'Maintenance': 'journal save extract-settings prepare-settings restart enter-rom'
}
PREFS = {
    'volume':('loss', 1, ()),
    'mute':('mute', 2, ('on',)),
    'led':('brightness', 4, ('off','on')),
    'supply':('class_ab', 8, ('adaptive','fixed')),
    'dre':('dre', 16, ('off','on')),
    'gain':('gain', 64, ('low','high')),
    'filter':('filter', 32, FILTERS)
}


def usage():
    return '\n'.join(f'{group:16} {names}' for group,names in GROUPS.items())


def inventory(connected=False):
    identity, fields = None, None
    if connected:
        with device.session() as c:
            identity = c.discovery()
            if c.caps & 16:
                fields = c.settings()
    commands = {}
    for name in COMMANDS:
        if name == 'spdif':
            status, reason = 'untested', 'Digital output. Run timbre spdif to read it.'
        elif name == 'uac':
            status, reason = 'conditional', 'Run timbre uac to query dual-class firmware'
        elif name == 'mic':
            if not connected:
                status, reason = 'conditional', 'Requires an editable duplex personality'
            elif identity['capabilities'] & 64:
                status, reason = 'editable', 'Permission and requested input gain. Check the host alternate and armed state.'
            else:
                status, reason = 'unavailable', 'No headset with a microphone is plugged in'
        elif name == 'serial':
            status, reason = 'conditional', 'Read on supported builds. Set or clear in a new program image.'
        elif name == 'stack':
            status, reason = 'conditional', 'Run stack while idle on instrumented firmware'
        elif name == 'lab-list':
            status, reason = 'offline', 'Built-in catalog'
        elif name in ('protocol','open-read'):
            status, reason = 'read', 'Requires OMEL read access'
        elif connected and fields is None:
            status, reason = 'unavailable', 'Firmware has no editor capability'
        elif name in ('info','read','compare','meters','eq-show','backup'):
            status, reason = 'read', 'Timing and renderer details depend on the build'
        elif name=='gain':
            if fields is None:
                status, reason = 'conditional', 'Read available output ranges from the connected firmware'
            elif fields.get('range_mask')==3:
                status, reason = 'staged', 'Sound pauses for a moment. The loudness stays the same.'
            elif fields.get('range_mask')==1:
                status, reason = 'low-only', 'Board permits low range only'
            else:
                status, reason = 'unavailable', 'Firmware has no range readback'
        elif name in ('filter','supply','dre','led'):
            mask = PREFS[name][1]
            if fields is None:
                status, reason = 'conditional', 'Use capabilities --connected to check hardware support'
            elif fields['available'] & mask:
                status, reason = (('experimental', 'DRE commands at muted setup, effect unverified') if name=='dre' else
                                  ('editable', 'On/off indicator after USB configuration') if name=='led' else
                                  ('staged', 'Applied on converter initialization, check verified_applied'))
            elif name == 'filter':
                status, reason = 'unavailable', 'Firmware does not advertise a filter selector'
            else:
                status, reason = 'preference-only', 'No hardware effect reported'
        else:
            status, reason = 'editable', 'Requires revision checks and explicit confirmation'
        commands[name] = dict(status=status, reason=reason)
    return dict(identity=identity, controls=commands, preferences=fields)


def register(commands):
    caps = commands.add_parser('capabilities', allow_abbrev=False, help='Show support for every reviewed control')
    caps.add_argument('--connected', action='store_true', help='Also read the connected firmware capability flags')
    commands.add_parser('stack', allow_abbrev=False, help='Check the idle stack watermark and guard in bytes')
    p = commands.add_parser('serial', allow_abbrev=False,
        help='Read USB serial or prepare a personalized firmware image',
        description='Read USB serial or prepare a new program for installation. Omit --profiles to use default profiles.')
    arg = p.add_mutually_exclusive_group()
    arg.add_argument('value', nargs='?')
    arg.add_argument('--clear', action='store_true')
    p.add_argument('--output', help='New program path, never overwritten')
    p.add_argument('--profiles', help='Saved profile backup to include')
    p.add_argument('--dry-run', action='store_true')
    p.add_argument('--yes', action='store_true', help=argparse.SUPPRESS)
    mic = commands.add_parser('mic', allow_abbrev=False, help='Duplex microphone permission and input gain')
    mic.add_argument('value', nargs='?', choices=('on','off'))
    mic.add_argument('--gain-db', type=float, help='Request −24 to 0 dB in 1.5 dB steps without changing permission')
    mic.add_argument('--expect', type=int, help='Capture epoch. Off alone can read this automatically.')
    mic.add_argument('--permission-only', action='store_true', help='Read microphone state without optional timing data')
    consent = mic.add_mutually_exclusive_group()
    consent.add_argument('--yes', action='store_true')
    consent.add_argument('--dry-run', action='store_true')
    digital = commands.add_parser('spdif', allow_abbrev=False, help='Digital output on the 3.5 mm jack, untested')
    digital.add_argument('value', nargs='?', choices=('on','off'))
    agree = digital.add_mutually_exclusive_group()
    agree.add_argument('--yes', action='store_true')
    agree.add_argument('--dry-run', action='store_true')
    uac = commands.add_parser('uac', allow_abbrev=False, help='Query or switch USB class on dual-class firmware')
    uac.add_argument('value', nargs='?', choices=('1.0','2.0'))
    confirm = uac.add_mutually_exclusive_group()
    confirm.add_argument('--yes', action='store_true', help='Allow USB disconnect and re-enumeration')
    confirm.add_argument('--dry-run', action='store_true')
    titles = dict(mute='Read or request mute. Use the host to unmute at a safe level.',
                  volume='Read or set requested attenuation in dB, preserving mute',
                  gain='Read or stage output range. Loudness stays the same and High leaves more room above.',
                  filter='Read or stage the converter filter if supported',
                  supply='Read or stage Class H (adaptive) or AB (fixed)',
                  dre='Read or store the DRE preference', led='Read or store indicator brightness')
    for name, (_, _, choices) in PREFS.items():
        p = commands.add_parser(name, allow_abbrev=False, help=titles[name], description=titles[name])
        p.add_argument('--expect', type=int, help='Current USER1 revision for a change')
        edit = p.add_mutually_exclusive_group()
        edit.add_argument('--yes', action='store_true', help='Confirm the change')
        edit.add_argument('--dry-run', action='store_true', help='Validate offline, assuming 120 volume steps')
        if name == 'volume':
            target = p.add_mutually_exclusive_group()
            target.add_argument('value', nargs='?', metavar='DB', help='−60 to 0, rounded toward quieter output')
            target.add_argument('--step', type=int, help='0 is −60 dB. The last step (60 or 120) is 0 dB.')
        else:
            p.add_argument('value', nargs='?', choices=choices)
    commands.add_parser('journal', allow_abbrev=False, help='Show whether the current settings are saved in the DAC')
    save = commands.add_parser('save', allow_abbrev=False, help='Save all settings in the DAC now')
    save.add_argument('--yes', action='store_true', help='Confirm writing while nothing plays')
    reset = commands.add_parser('factory-reset', allow_abbrev=False, help='Restore the default settings on an idle device')
    reset.add_argument('--expect', type=int, nargs=3, metavar=SLOTS)
    reset.add_argument('--before', help='Required new backup path when applying')
    match = commands.add_parser('match', allow_abbrev=False, help='Estimate matched trims from a profile backup')
    match.add_argument('file')
    match.add_argument('--audition', action='store_true', help='Compare off, natural and wide presets')
    match.add_argument('--music', help='Local stereo 48 kHz PCM16 WAV reference')
    for p in (reset, match):
        decision = p.add_mutually_exclusive_group()
        decision.add_argument('--yes', action='store_true', help='Apply and check readback')
        decision.add_argument('--dry-run', action='store_true', help='Preview without contacting hardware')


def requested(a, steps=120):
    if a.command == 'volume':
        return volume_loss(a.value, a.step, steps)
    if a.command == 'mute':
        return 1
    if a.command == 'led':
        return 25 if a.value == 'on' else 0
    return PREFS[a.command][2].index(a.value)


def setting(a):
    key, mask, choices = PREFS[a.command]
    change = a.value is not None or getattr(a, 'step', None) is not None
    if not change and (a.yes or a.dry_run or a.expect is not None):
        raise ValueError('Supply a value to edit, or omit edit flags to read')
    if a.dry_run:
        return dict(offline=True, field=key, value=requested(a), applied=False)
    # Validate dB syntax before opening the bridge. Step limits depend on
    # the live resolution and are checked again against the device.
    if change and a.command == 'volume':
        requested(a)
    if change and (not a.yes or a.expect is None or not 0 <= a.expect <= 0xffffffff):
        raise ValueError('Editing requires --yes and current USER1 revision via --expect')
    with device.session(write=change) as c:
        if not c.caps & 16:
            raise ValueError('Editor unavailable')
        rev = c.diag(1)['revision']
        state = c.settings()
        if key == 'gain' and not state.get('range_mask'):
            raise ValueError('Firmware does not report output ranges')
        if key == 'filter' and not state['available'] & mask:
            raise ValueError('This firmware does not advertise a converter filter')
        if key == 'loss' and (state['steps'] not in (60,120) or state['loss'] > 254):
            raise ValueError('Unknown volume resolution or level')
        if change:
            if rev != a.expect:
                raise ValueError('Profile revision conflict. Refresh first.')
            value = requested(a,state['steps'])
            if key == 'gain' and value:
                if state['range_mask'] != 3:
                    raise ValueError('High range is not qualified on this board')
            payload = bytes([mask]) + bytes(mask.bit_length()-1) + bytes([value])
            c.ask(14,1,rev,payload=payload)
            now = c.settings()
            if (now.get(key) != value or (key == 'loss' and now['steps'] != state['steps']) or
                    (key != 'mute' and now['mute'] != state['mute']) or
                    (key != 'loss' and now['loss'] != state['loss']) or
                    (key == 'gain' and now.get('range_mask') != state['range_mask']) or
                    (key == 'filter' and not now['available'] & mask)):
                raise ValueError('Preference or volume changed. Refresh before retrying.')
            state = now
        if key == 'mute':
            return dict(mute=bool(state['mute']), requested_db=-state['loss']/2,
                        user1_revision=rev)
        if key == 'loss':
            live = c.diag(1)
            steps, loss = state['steps'], state['loss']
            unit = 120 // steps
            step = steps - loss // unit if loss <= 120 and loss % unit == 0 else None
            # Before the first rendered span the DSP can still carry its
            # initialization attenuation. It is not an active output level.
            active = live['rate'] and not live['quiet']
            return dict(requested_db=-loss/2, mute=bool(state['mute']),
                        step=step, step_db=unit/2, steps=steps,
                        effective_db=-live['loss_db'] if active else None,
                        quiet=live['quiet'])
        value = state[key]
        if key == 'gain':
            active = state['active_range']
            return dict(preference=choices[value], field=key, value=value,
                        supported=[label for i,label in enumerate(choices) if state['range_mask'] & (1<<i)],
                        active=choices[active-1] if active else None,
                        verified_applied=active==1<<value)
        if key == 'brightness':
            if not 0 <= value <= 100:
                raise ValueError('Invalid brightness')
            display = 'on' if value else 'off'
        else:
            if value >= len(choices):
                raise ValueError('Invalid preference')
            display = choices[value]
        result = dict(preference=display, field=key, value=value,
                      available=bool(state['available'] & mask),
                      verified_applied=bool(state['verified_applied'] & mask))
        if key == 'dre' and result['available']:
            sent = state.get('commanded_dre')
            result['commanded'] = choices[sent] if sent is not None else None
        if key in ('filter', 'class_ab'):
            active = state.get('active_'+key)
            result['active'] = choices[active] if active is not None else None
        return result


def _idle(c):
    m = c.meters()
    if m['running'] or m['alternate'] or not m['mute'] or m['failure'] != 'none':
        raise ValueError('Requires an idle, muted device without faults')


def defaults(a):
    if a.dry_run:
        return dict(offline=True, applied=False, selected_slot='USER1', mute=True)
    if a.yes and (not a.before or not a.expect or any(not 0<=n<0xffffffff for n in a.expect)):
        raise ValueError('Supply --expect with all three revisions and a new --before path')
    with device.session(write=a.yes) as c:
        old = control_files.snapshot(c)
        revs = [old['user_slots'][k]['revision'] for k in SLOTS]
        if not a.yes:
            return dict(applied=False, revisions=revs)
        if revs != a.expect:
            raise ValueError('Revisions changed')
        _idle(c)
        control_files.backup(c,a.before,previous=old)
        saved = control_files.load(a.before)
        if any(saved[k] != v for k,v in old.items()):
            raise ValueError('Device changed during backup')
        _idle(c)
        c.ask(18,1,revs[0],payload=b'DEFAULTS'+struct.pack('<III', *revs))
        result = control_files.snapshot(c)
        prefs = c.settings()
        expected = dict(steps=120, balance=12, local_keys=0, speakers=1, width=100,
                        crossfeed=0, spatial=0, bypass=0, reference=0, brightness=25,
                        class_ab=0, dre=1)
        if 'filter' in prefs:
            expected['filter'] = 0
        if (prefs['loss'] < 80 or prefs['selected'] != 1
                or prefs.get('filter',0) or prefs.get('gain',0) or result['settings'] != expected):
            raise ValueError('Default preferences unconfirmed. Check the backup before retrying.')
        for slot,rev in zip(SLOTS,revs):
            b = result['user_slots'][slot]
            if (b['name'] != slot or b['revision'] != rev+1 or b['profile']['bands'] or
                    b['profile']['preamp_db'] or b['profile']['eq'] or
                    b['profile']['scene'] or b['profile']['spatial'] or b['profile']['crossfeed'] or
                    b['listening'] != dict(mode=0, strength=0, trim_tenths=0, eq=100, depth=0, room=0) or
                    'renderer' in b or 'personal' in b):
                raise ValueError('Default bank unconfirmed. Check the backup before retrying.')
        return dict(applied=True, backup=str(a.before), snapshot=result)


def matched(a):
    from .match import propose, write_trim
    doc = control_files.load(a.file)
    plan = propose(doc, a.music, a.audition)
    for i, slot in enumerate(SLOTS,1):
        if 'renderer' not in plan[slot]:
            validate_listening(i,plan[slot])
    result = dict(rate=48000, estimated=True, trims=plan, applied=False)
    if not a.yes:
        return result
    with device.session(write=True) as c:
        _idle(c)
        if c.settings().get('genre'):
            raise ValueError('Select a USER slot before matching levels')
        current = control_files.snapshot(c)
        doc['settings'] = control_files.restore_settings(doc['settings'], current['settings'])
        if any(doc[k] != v for k,v in current.items()):
            raise ValueError('Stale backup')
        try:
            for i, name in enumerate(SLOTS,1):
                _idle(c)
                write_trim(c, i, current['user_slots'][name], plan[name])
            if control_files.snapshot(c) != current:
                raise ValueError('Listening settings changed')
        except (OSError, RuntimeError, ValueError, EOFError) as e:
            raise ValueError(f'Match may be partial. Refresh before retrying. {e}') from e
        return dict(result,applied=True)


def capture_report(reply):
    if len(reply) != 64:
        raise ValueError('Wrong microphone report length')
    data = reply[26:60]
    rate, epoch, overruns, raw = struct.unpack_from('<4I', data, 12)
    if (data[0] != 1 or any(v>1 for v in data[1:6]+data[7:10]) or
            data[6]>2 or data[10]>16 or data[11]>3 or rate not in (44100,48000) or
            any(data[28:]) or (not data[2] and raw) or (data[8] and not data[7]) or
            (data[7] and (not all(data[1:4]) or data[4] or not data[5] or not data[6] or data[9]))):
        raise ValueError('Inconsistent microphone report')
    return dict(requested=bool(data[1]), valid=bool(data[2]), detected=bool(data[3]),
                checking=bool(data[4]), available=bool(data[5]), alternate=data[6],
                armed=bool(data[7]), packet_pending=bool(data[8]), exhausted=bool(data[9]),
                requested_gain_db=-1.5*data[10], key_band=data[11], rate_hz=rate,
                epoch=epoch, overruns=overruns, raw=raw if data[2] else None)


def microphone(args):
    gain = args.gain_db
    if gain is not None:
        if args.value is not None or gain not in tuple(-1.5*i for i in range(17)):
            raise ValueError('Use --gain-db alone with −24 to 0 dB in 1.5 dB steps')
        field, expected, payload = 'requested_gain_db', gain, b'MGL'+bytes([int(-gain/1.5)])
    else:
        field, expected = 'requested', args.value == 'on'
        payload = b'MIC'+bytes([expected])
    change = args.value is not None or gain is not None
    if args.permission_only and change:
        raise ValueError('Use --permission-only without edits')
    auto_off = args.value == 'off' and args.expect is None
    if not change and (args.yes or args.dry_run or args.expect is not None):
        raise ValueError('Supply on/off or --gain-db for a change or omit edit flags')
    if args.dry_run:
        return dict(offline=True, applied=False, **{field: expected})
    valid_epoch = args.expect is not None and 0 <= args.expect <= 0xffffffff
    if change and (not args.yes or not (auto_off or valid_epoch)):
        raise ValueError('Use mic off --yes to stop. Other changes require --yes and --expect EPOCH from timbre mic.')
    with device.session(write=change) as client:
        if not client.caps & 64:
            raise ValueError('The DAC offers no microphone. Plug in a headset that has one, then try again.')
        current = capture_report(client.ask(27))
        if not change:
            if args.permission_only:
                return current
            from .telemetry import read_capture
            details = read_capture(client, current['epoch'])
            if details is not None:
                current['diagnostics'] = details
            return current
        # For an explicit stop, bind the write to a fresh permission read.
        # Never retry a conflicting write or automatically re-enable a grant.
        epoch = current['epoch'] if auto_off else args.expect
        if current['epoch'] != epoch:
            raise ValueError('Capture epoch changed. Read timbre mic again.')
        if auto_off and not current['requested']:
            return current
        ack = capture_report(client.ask(27,rev=epoch,payload=payload))
        actual = capture_report(client.ask(27))
        other = 'requested' if gain is not None else 'requested_gain_db'
        if any(s[field] != expected or s[other] != current[other] for s in (ack, actual)):
            raise ValueError('Microphone readback mismatch')
        return actual
