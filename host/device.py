# SPDX-License-Identifier: Apache-2.0
"""Native OMEL sessions for the local CLI."""
from contextlib import contextmanager
from contextvars import ContextVar
import sys
from datetime import datetime, timezone
import fcntl
import os
import select
import subprocess
import time

from . import control_files
from .omel import GENRES, Client, SLOTS, RENDERERS, GLOBALS, LIMITS, checked_label, validate_listening
from .open_hardware import read_hardware
from .profiles import ROOT, frame


verbose = ContextVar('omel_verbose', default=False)


def _exact(fd, size):
    deadline = time.monotonic() + 3
    data = b''
    while len(data) < size:
        if not select.select([fd], [], [], max(0, deadline - time.monotonic()))[0]:
            raise TimeoutError('OMEL HID timeout')
        part = os.read(fd, size - len(data))
        if not part:
            raise EOFError('No accessible Timbre HID or device disconnected')
        data += part
    return data


class BridgeUnavailable(EOFError):
    """HID bridge exited before any request could be sent."""


def _preference_request(q, uac=2):
    """Match the native bridge's single-field volatile allowlist."""
    if q[18] != 1 or q[19] or not q[17] or uac not in (1,2) or q[24] != uac:
        return False
    if q[8] == 18:
        return q[26:34] == b'DEFAULTS' and q[34:38] == q[20:24] and not any(q[46:60])
    if q[8] == 14 and q[26] == 2:
        return q[27:60] == b'\x00\x01' + bytes(31)
    fields = {1:(27,120), 4:(29,100), 8:(30,1), 16:(31,1), 32:(32,4), 64:(33,1)}
    if q[8] != 14 or q[26] not in fields:
        return False
    offset, limit = fields[q[26]]
    return q[offset] <= limit and not any(q[27:offset]) and not any(q[offset+1:60])


class Reader(Client):
    writable = False
    class_target = None
    spdif_target = None
    journal_mode = None
    save_sent = False

    def __init__(self, process, uac=2):
        if uac not in (1,2):
            raise ValueError('Unknown USB audio class')
        self.uac = uac
        self.process = process
        self.hello()
        if self.version != '0.1.0' or (self.caps not in (8, 24, 56, 88, 120) and
                                      not (uac == 1 and self.caps in (152, 184))):
            raise ValueError('Unsupported OMEL identity')

    def transfer(self, q):
        if len(q) != 64 or q[24] != (0 if q[8] == 1 else self.uac):
            raise ValueError('Wrong USB audio class')
        if q[8] in (10, 11):
            if (self.journal_mode is None or self.caps & 56 != 56 or q[9:17] != self.token or
                    not q[17] or not 1 <= q[18] <= 3 or q[19] or q[25] or
                    (q[8] == 11 and any(q[26:60])) or
                    (q[8] == 10 and (self.journal_mode is not True or self.save_sent or
                     q[17] != 5 or q[30] > 100 or any(q[31:60])))):
                raise ValueError('Journal request unavailable')
            if q[8] == 10:
                self.save_sent = True
        elif q[8] == 29:
            if (self.spdif_target is None or not self.caps & 16 or q[9:17] != self.token or
                    not q[17] or q[18:24] != bytes([1])+bytes(5) or q[25] or
                    q[26:38] != b'TIMBRE-SPDIF' or any(q[39:60]) or
                    (q[38] and (q[38] != self.spdif_target or q[17] != 1))):
                raise ValueError('Coaxial route request unavailable')
        elif q[8] == 28:
            if (self.class_target is None or not self.caps & 16 or q[9:17] != self.token or
                    not q[17] or q[18:24] != bytes([1])+bytes(5) or q[25] or
                    q[26:36] != b'TIMBRE-UAC' or any(q[37:60]) or
                    (q[36] and (q[36] != self.class_target or q[17] != 1))):
                raise ValueError('USB class request unavailable')
        elif q[8] == 27:
            read = not any(q[20:24]) and not any(q[26:60])
            edit = self.writable and not any(q[30:60]) and (
                (q[26:29] == b'MIC' and q[29] <= 1) or
                (q[26:29] == b'MGL' and q[29] <= 16))
            if (not self.caps & 64 or q[9:17] != self.token or not q[17] or
                    q[18:20] != bytes((1,0)) or q[25] or not (read or edit)):
                raise ValueError('Microphone control unavailable')
        elif self.writable and len(q)==64 and (q[8] in (3, 4, 12, 14, 18) or
                                              (q[8] in (15, 16, 19, 21, 23) and any(q[26:60]))):
            if (not self.caps & 16 or q[9:17] != self.token or q[25] or
                    (q[8] in (14, 18) and not _preference_request(q, self.uac)) or
                    (q[8] == 16 and int.from_bytes(q[26:28], 'little') not in (1,2,4,8,16,32,64,128,256,512)) or
                    (q[8]==16 and q[27]==2 and (q[18]!=1 or any(q[28:37]) or q[37]>7 or any(q[38:60])))):
                raise ValueError('Edit unavailable')
        elif len(q) == 64 and q[8] == 15 and q[25:60] == b'\0\2KEEP'+bytes(28):
            pass
        elif (len(q) != 64 or q[8] not in (1, 2, 6, 8, 9, 13, 15, 16, 17, 19, 20, 21, 23, 24)
                or any(q[25:60]) or (q[8] == 24 and (q[19] in (3, 4) or q[19] > 120
                    or (q[19] >= 96 and (q[18] != 1 or any(q[20:24])))))):
            raise ValueError('Not a read-only request')
        if verbose.get():
            print('OMEL op', q[8], 'seq', q[17], 'slot', q[18], 'page', q[19], file=sys.stderr)
        tx, rx = self.process.stdin.fileno(), self.process.stdout.fileno()
        if os.write(tx, q) != 64:
            raise IOError('Incomplete HID request')
        try:
            a = _exact(rx, 64)
        except EOFError as exc:
            # A local protocol rejection occurs before SetReport.
            # Do not retry a write or confuse it with a lost DAC.
            try:
                code = self.process.wait(timeout=1)
            except subprocess.TimeoutExpired:
                raise exc
            if code == 4:
                raise ValueError(f'Mac HID bridge rejected OMEL operation {q[8]}, page {q[19]}. '
                                 'Run make cli again and check command support.') from exc
            if code == 5:
                raise OSError('Mac HID output report failed. Check the USB connection.') from exc
            if code == 6:
                raise TimeoutError('Mac HID bridge received no matching OMEL reply. '
                                   'Read back device state before retrying changes.') from exc
            raise
        if (not a or a != frame(a[1:60]) or a[:8] != q[:8] or a[8] != q[8]+128
                or a[9:17] != q[9:17]):
            raise ValueError('Invalid OMEL response')
        return a

    def send(self, q):
        return self.transfer(q)

    def discovery(self):
        return dict(version=self.version, capabilities=self.caps, simulated=False, uac=self.uac)

    def diagnostics(self):
        # Older firmware returns PROFILE_RANGE. Do not mask transport or CRC errors.
        def available(page):
            try:
                self.ask(24, page=page)
            except ValueError as exc:
                if str(exc) != 'range':
                    raise
                return False
            return True
        extended = available(44)
        history = extended and available(46)
        extra = history and available(48)
        # The legacy page decoder starts a fresh OMEL transaction. Finish all
        # reads on this token before handing over the transport.
        evidence = None
        if extra and available(52):
            from .open_hardware import session_evidence
            evidence = session_evidence(self.ask, uac=self.uac)
            from .telemetry import read_accessory
            evidence['boot_accessory'] = read_accessory(self)
            if self.caps & 32:
                from .telemetry import read_saved_settings
                evidence['saved_settings'] = read_saved_settings(self)
        result = read_hardware(self.transfer, uac=self.uac, extra=extra, publication=True, clocks=True, timing=True,
                             tree=True, edges=True, follow=True, cadence=True,
                             gates=True, start_domains=extended, history=history)
        if evidence is not None:
            result['session'] = evidence
        return result

    def profile(self, i):
        info = self.read(i, bool(self.caps & 16))
        if self.caps & 16:
            info['renderer'] = self.renderer(i, rev=info['revision'])
        return info

    def profiles(self):
        return {s: self.profile(i) for i, s in enumerate(SLOTS, 1)}

    def backup(self):
        body = control_files.stable_snapshot(self)
        body.update(version=control_files.backup_version(body), time=datetime.now(timezone.utc).isoformat())
        return dict(body, sha256=control_files.digest(body))


@contextmanager
def session(*, write=False, download=False, port=None, class_target=None, spdif=None, journal=None):
    build = ROOT / 'build'
    command = [build/'timbre-hid']
    if journal is not None:
        if (write or download or class_target is not None or port is not None or
                spdif is not None or type(journal) is not bool):
            raise ValueError('Journal needs a dedicated session')
        command.append('--save' if journal else '--journal')
    if spdif is not None:
        if (write or download or class_target is not None or port is not None or
                type(spdif) is not int or spdif not in (0,1,2)):
            raise ValueError('S/PDIF needs a dedicated session')
        command.append('--spdif-'+str(spdif))
    if class_target is not None:
        if write or download or class_target not in (0,1,2) or not port:
            raise ValueError('USB class selection needs a dedicated port-bound session')
        command.extend(['--uac-'+str(class_target), str(port)])
    if download:
        if write:
            raise ValueError('ROM entry needs a dedicated physical session')
        command.append('--enter-rom')
        if port is not None:
            command.append(str(port))
    if write:
        command.append('--volatile')
    if not command[0].is_file():
        raise RuntimeError('Run make cli on macOS first')
    with (build / 'timbre.lock').open('a') as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise RuntimeError('Melody busy with another local request. Retry shortly.') from None
        with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              bufsize=0) as p:
            try:
                uac = 2
                try:
                    ready = _exact(p.stdout.fileno(), 6)
                except EOFError as exc:
                    if p.wait(timeout=2) in (1, 3):
                        raise BridgeUnavailable(str(exc)) from exc
                    raise
                if ready == b'uac-1\n':
                    uac = 1
                elif ready != b'ready\n':
                    raise ValueError('HID bridge unavailable')
                reader = Reader(p, uac)
                reader.writable = write
                reader.class_target = class_target
                reader.spdif_target = spdif
                reader.journal_mode = journal
                yield reader
                if write:
                    reader.settle()
            finally:
                p.stdin.close()
                try:
                    p.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    p.kill()


def _check_entry(c):
    if getattr(c, 'uac', 2) != 2 and not (c.uac == 1 and c.caps in (152, 184)):
        raise ValueError('Select UAC2 mode before updating')
    # Avoid a full profile/trace dump while racing automatic host playback.
    # Keep all observations on the same open device. Final check is in firmware.
    h = c.meters()
    d = c.hardware()
    if (d.get('shutdown') in ('complete','incomplete') and not h['running'] and
            not h['alternate'] and h['mute'] and not d['released'] and
            not d['high_pads'] and not d['pair_fault'] and not d['disable_requested']):
        stop = c.ask(24, page=52)[26:60]
        rails = c.ask(24, page=89)[26:60]
        quiet = c.ask(24, page=86)[26:60]
        parked = d['shutdown'] == 'incomplete'
        if (rails[:2] == bytes([1,89]) and stop[:2] == bytes([1,52]) and
                rails[2:6] == stop[2:6] and stop[14] == 255 and not any(stop[18:20]) and
                stop[32:] == bytes([3 if parked else 2,0]) and
                rails[14:16] == bytes([int(parked),1]) and
                # Bytes 19..30 retain observations from the last rate change.
                not any(rails[16:19]) and not any(rails[31:]) and
                (not parked or stop[15] == 10) and quiet[:2] == bytes([1,86]) and
                quiet[30:] == (400).to_bytes(2,'little') * 2):
            return 'serial parked' if parked else 'shutdown complete'
    if h['running'] or h['alternate']:
        raise ValueError("USB playback is still open. Close audio apps or select another "
                         "Mac output, wait for shutdown, then retry.")
    if d.get('shutdown') != 'none':
        raise ValueError(f"Shutdown {d.get('shutdown', 'unknown')}, pads {d['high_pads']:#x}. "
                         "Reset blocked. Use cold recovery.")
    if h['frames'] or d['blocks']:
        raise ValueError(f"Host already streamed audio (alt {h['alternate']}, {h['frames']} frames, "
                         f"{d['blocks']} DMA blocks). Use cold recovery.")
    if not h['mute'] or d['released'] or d['high_pads'] or d['pair_fault']:
        raise ValueError('Requires muted, inhibited startup with no active pads or converter fault')
    stream = c.ask(24, page=85)[26:60]
    stop = c.ask(24, page=52)[26:60]
    if (stream[:2] != bytes([1,85]) or any(stream[2:6]) or
            stop[:2] != bytes([1,52]) or stop[32] or stop[19] or stop[33]):
        raise ValueError('Not a fresh Session boot. Use cold recovery.')
    return 'fresh boot'


def check_rom_entry():
    # Read-only HID bridge. No downloader permission and no reset request.
    with session() as client:
        state = _check_entry(client)
    return dict(host_checks='passed', state=state, reset_requested=False)


def enter_rom(port=None, *, expected_uac=None, restart=False):
    """Explicit one-shot download request. A reply never proves ROM entry."""
    from .downloader import request
    with session(download=True, port=port) as c:
        if expected_uac is not None and c.uac != expected_uac:
            raise ValueError('USB class changed before ROM entry')
        _check_entry(c)

        def send(packet):
            if os.write(c.process.stdin.fileno(), packet) != 64:
                raise IOError('Incomplete ROM request')
            return _exact(c.process.stdout.fileno(), 64)
        request(send, uac=c.uac, restart=restart)
        saves = c.caps & 32
    if restart:
        return {'request': 'accepted', 'next': 'The DAC starts again. ' + (
            'Changes it had not saved yet are lost' if saves else
            'Changes that are not built into its firmware are lost')}
    return {'request': 'accepted', 'next': 'Verify ACTT USB20 at the expected USB location'}


def snapshot():
    with session() as c:
        result = dict(discovery=c.discovery(), health=c.meters() if c.caps & 16 else c.diag(1),
                      settings=c.settings() if c.caps & 16 else {}, profiles=c.profiles())
        try:
            result['diagnostics'] = c.diagnostics()
        except (OSError, ValueError, EOFError) as exc:
            result.update(diagnostics={}, diagnostics_error=str(exc))
        return result


def query(command, *, slot='USER1'):
    if command == 'snapshot':
        return snapshot()
    with session() as c:
        if command == 'protocol':
            now = c.keep() if c.caps & 16 else None
            return dict(api=1, timbre=now and now['timbre'], protocol=c.version, capabilities=c.caps, simulated=False, uac=c.uac)
        if command in ('info','read','eq-show','compare'):
            settings = c.settings()
            if not 1 <= settings['selected'] <= len(SLOTS):
                raise ValueError('Invalid selected slot')
            selection = slot or SLOTS[settings['selected']-1]
            banks = c.profiles() if command == 'compare' or selection == 'all' else {
                selection:c.profile(SLOTS.index(selection)+1)}
            if command == 'eq-show':
                return {name:{key:b['profile'][key] for key in ('eq','bands','preamp_db')}
                        for name,b in banks.items()}
            return dict(settings=settings, banks=banks, live=c.meters())
        if command == 'discover':
            return c.discovery()
        if command in ('health','meters'):
            return c.meters() if c.caps & 16 else c.diag(1)
        if command == 'bank-check':
            from .open_hardware import bank_evidence
            return bank_evidence(c.ask)
        if command == 'diagnostics':
            return c.diagnostics()
        if command == 'profile':
            return c.profile(SLOTS.index(slot)+1)
        if command == 'backup':
            return c.backup()
        raise ValueError('Unknown query')


def edit(command, *, slot, revision, value=None, select_after=False, label=None, preview=False):
    """Verified edit. Optional rename and selection follow EQ commit in order."""
    if type(select_after) is not bool or (select_after and command not in ('autoeq', 'eq-reset')):
        raise ValueError('Expected optional selection after an EQ import or reset')
    if label is not None:
        if command != 'autoeq' or type(label) is not str or len(label) > 8:
            raise ValueError('AutoEQ name must fit eight ASCII characters')
        label = checked_label(label)
    if slot not in SLOTS or type(revision) is not int or not 0 <= revision <= 0xffffffff:
        raise ValueError('Expected USER slot and unsigned profile revision')
    i = SLOTS.index(slot) + 1
    global_edit = command in GLOBALS
    if global_edit and i != 1:
        raise ValueError('Use USER1 revision for global edits')
    if command == 'genre':
        if i!=1 or value not in GENRES:
            raise ValueError('Expected genre and USER1 revision')
    elif command == 'balance':
        if type(value) is not int or not -12 <= value <= 12:
            raise ValueError('Expected -12 to 12 signed half dB steps')
    elif command == 'bypass':
        if type(value) is not bool:
            raise ValueError('Expected true or false')
    elif global_edit:
        if (type(value) is not int or not 0 <= value <= LIMITS[GLOBALS.index(command)]
                or (command == 'steps' and value not in (60,120))):
            raise ValueError('Invalid global setting')
    elif command == 'name':
        if type(value) is not str or len(value) > 8:
            raise ValueError('Name must fit eight ASCII characters')
        value = checked_label(value)
    elif command == 'personal':
        if type(value) is not list or len(value) != 6:
            raise ValueError('Expected six personal bands')
        from .omel import pack_personal
        for band in value:
            pack_personal(band)
    elif command == 'renderer':
        if (type(value) is not list or len(value) != 7
                or any(type(x) is not int or x < 0 for x in value)):
            raise ValueError('Invalid renderer fields')
        bank, mode, strength, trim, *gains = value
        if (bank != 1 or mode >= len(RENDERERS) or strength not in range(0,101,20)
                or (mode <= 1) != (strength == 0) or trim > 120 or max(gains) > 100
                or ((2 <= mode <= 4 or mode >= 15) and strength != 100)):
            raise ValueError('Invalid measured renderer choice')
    elif command == 'listen':
        validate_listening(i, value)
    elif command == 'emulation':
        if type(value) is not dict or set(value) != {'eq','depth','room'}:
            raise ValueError('Expected EQ, depth and room percentages')
        validate_listening(i, dict(value, mode=0, strength=0, trim_tenths=0))
    elif command == 'mode':
        if type(value) is not dict or set(value) != {'mode', 'strength', 'trim_tenths'}:
            raise ValueError('Expected mode, strength and trim')
        validate_listening(i, dict(value, eq=100, depth=0, room=0))
    elif command == 'preamp':
        if type(value) not in (int, float) or not -60 <= value <= 0:
            raise ValueError('Preamp range is -60 to 0 dB')
    elif command == 'scene':
        if value is not None:
            from .scene import encode
            encode(value)
    elif command == 'eq-reset' and value is None:
        pass
    elif command == 'autoeq':
        if type(value) is not str or not 1 <= len(value) <= 65536:
            raise ValueError('Expected AutoEQ text up to 64 KiB')
        value = control_files.imported(value)
    elif command == 'eq':
        if type(value) is not dict:
            raise ValueError('Expected a complete EQ profile')
    elif command != 'select' or value is not None:
        raise ValueError('Unsupported edit')

    if preview:
        return dict(command=command, slot=slot, expected_revision=revision, value=value,
                    select_after=select_after, label=label, offline=True, applied=False)
    with session(write=True) as c:
        if not c.caps & 16:
            raise ValueError('Firmware does not offer editing')
        old = c.read(i, True)
        if old['revision'] != revision:
            raise ValueError('Profile revision conflict. Refresh before editing.')
        renderer_off = command == 'mode' and not value['mode']
        if command in ('mode', 'emulation'):
            command, value = 'listen', dict(old['listening'], **value)
        elif command == 'preamp':
            command, value = 'eq', dict(old['profile'], preamp_db=value)
        elif command == 'eq-reset':
            command, value = 'eq', dict(old['profile'], eq=False, bands=[], preamp_db=0)
        if command == 'scene':
            if revision == 0xffffffff:
                raise ValueError('Exhausted revision')
            value = dict(old['profile'], scene=value)
            revision = c.commit(i, revision, value)
        elif command in ('eq', 'autoeq'):
            if revision == 0xffffffff:
                raise ValueError('Exhausted revision')
            for key in ('scene', 'spatial', 'crossfeed'):
                if command == 'eq' and value.get(key) != old['profile'][key]:
                    raise ValueError('EQ edits must preserve spatial settings')
                value = dict(value, **{key: old['profile'][key]})
            revision = c.commit(i, revision, value)
            # Selection can raise playback level. Keep it opt-in and last.
            try:
                if label is not None:
                    c.name(i, revision, label)
                if select_after:
                    c.load(i, revision)
            except (OSError, ValueError, RuntimeError, EOFError) as exc:
                raise ValueError(f'EQ committed at revision {revision}. '
                                 f'Follow-up edit unconfirmed. Refresh before retrying. {exc}') from exc
        elif command == 'name':
            c.name(i, revision, value)
        elif command == 'personal':
            c.personal(i, value, rev=revision)
        elif command == 'renderer':
            c.renderer(i, value, rev=revision)
        elif command == 'listen':
            c.listening(i, revision, value)
            if renderer_off and c.renderer(i, rev=revision)['selected'] != 'off':
                c.renderer(i, [1,0,0,0,100,100,100], rev=revision)
        elif command == 'genre':
            c.genre(value,revision)
        elif command == 'select':
            c.load(i, revision)
            revision = c.diag(i)['revision']
        elif global_edit:
            if command == 'steps':
                before = c.settings()
            index = GLOBALS.index(command)
            setting = value+12 if command == 'balance' else int(value)
            payload = (1 << index).to_bytes(2,'little') + bytes(index) + bytes([setting])
            c.ask(16, 1, revision, payload=payload)
        else:
            raise ValueError('Unsupported operation')

        result, settings = c.profile(i), c.settings()
        if command == 'steps':
            loss = before['loss']
            if settings['mute'] != before['mute'] or settings['loss'] != loss + (loss % 2 if setting == 60 else 0):
                raise ValueError('Volume changed during resolution edit. Refresh before retrying.')
        if command == 'renderer':
            current = result['renderer']
            if [current['bank'], RENDERERS.index(current['selected']), current['strength'],
                    current['trim_tenths'], current['direct'], current['early'], current['late']] != value:
                raise ValueError('Renderer readback mismatch')
        if command == 'personal':
            result['personal'] = c.personal(i, rev=revision)
            if result['personal'] != value:
                raise ValueError('Personal EQ readback mismatch')
        if (result['revision'] != revision or
                (command == 'name' and result['name'] != value) or
                (command == 'genre' and settings.get('genre') != value) or
                (global_edit and settings[command] != setting) or
                (label is not None and result['name'] != label) or
                ((command == 'select' or select_after) and
                 (settings['selected'] != i or settings['bypass'] or settings.get('genre'))) or
                (command == 'listen' and result['listening'] != value) or
                (command in ('eq','autoeq','scene') and result['profile'] != value)):
            raise ValueError('Edit readback mismatch. Refresh before retrying.')
        active = settings['selected'] if global_edit or command=='genre' else i
        expected = revision if active == i else c.diag(active)['revision']
        for attempt in range(10):
            health = c.diag(active)
            meters = c.ask(17, active, expected)[26:60]
            health.update(running=bool(meters[21]), pending=bool(meters[22]))
            dsp = health.get('live_dsp')
            transitioning = dsp and (dsp['pending'] or dsp['eq_transition'] or dsp['spatial_transition'])
            applied = (health['running'] and not health['pending'] and not transitioning and
                       health['active_slot'] == active and health['active_revision'] == expected)
            if applied and command == 'renderer':
                current = c.renderer(i, rev=revision)
                result['renderer'] = current
                applied = current['status'] == 'ready' and current['rendering'] == current['selected']
            if applied or active != settings['selected'] or health['state'] != 2:
                break
            time.sleep(0.01)
        if command == 'listen' and (result['renderer']['selected'] != 'off' or
                                    (i == 1 and settings['reference'])):
            applied = False
        if command == 'scene':
            overrides = []
            if result['renderer']['selected'] != 'off': overrides.append('renderer')
            if i == 1 and settings['reference']: overrides.append('reference')
            if result['listening']['mode']: overrides.append('listening preset')
            if settings['width'] != 100: overrides.append('global width')
            if settings['crossfeed']: overrides.append('global crossfeed')
            if settings['spatial'] == i: overrides.append('global spatial slot')
            if not settings['speakers']: overrides.append('speakers disabled')
            if result['listening']['depth'] or result['listening']['room']:
                overrides.append('listening depth or room')
            return dict(profile=result, health=health, settings=settings,
                        applied=applied and not overrides, overrides=overrides)
        return dict(profile=result, health=health, settings=settings, applied=applied)


def restore_profiles(filename, expected=None, before=None, *, apply=False):
    """Restore. Staged filter changes require advertised support. The DAC saves the result itself once idle."""
    doc = control_files.load(filename)
    with session(write=apply) as client:
        if not client.caps & 16:
            raise ValueError('Profile editing unavailable')
        old = control_files.snapshot(client)
        revisions = [old['user_slots'][k]['revision'] for k in SLOTS]
        settings = control_files.restore_settings(doc['settings'], old['settings'])
        globals_changed = [k for k in GLOBALS if old['settings'][k] != settings[k]]
        filter_changed = old['settings'].get('filter') != settings.get('filter')
        if filter_changed:
            globals_changed.append('filter')
        # These three OMEL preferences are stored even on builds without
        # the associated hardware binding. Never write gain or mute.
        preferences = [k for k in ('brightness', 'class_ab', 'dre')
                       if old['settings'][k] != settings[k]]
        prefs = client.settings()
        deferred = [k for k, mask in (('brightness',4), ('class_ab',8), ('dre',16))
                    if k in preferences and not prefs['available'] & mask]
        changed = {k: [field for field in ('profile','name','listening','personal','renderer')
                       if old['user_slots'][k].get(field) != doc['user_slots'][k].get(field)]
                   for k in SLOTS}
        plan = dict(current_revisions=revisions, changes=changed, settings=globals_changed+preferences,
                    select=doc['selected_slot'], unsupported_changes=[], applied=False,
                    preference_only=deferred)
        if prefs.get('genre'):
            plan['clear_temporary_genre'] = prefs['genre']
        if 'filter' in doc['settings'] and 'filter' not in settings:
            plan['unavailable_defaults'] = ['filter']
        if not apply:
            return plan
        if expected != revisions or not before:
            raise ValueError('Supply current USER1 USER2 USER3 revisions with --expect and a new --before path')
        for i,k in enumerate(SLOTS):
            if 'profile' in changed[k] and revisions[i] == 0xffffffff:
                raise ValueError('Exhausted revision')
        if 'steps' in globals_changed and doc['settings']['steps'] == 60 and prefs['loss'] % 2:
            raise ValueError('Step change would alter volume')
        def check_idle():
            h = client.meters()
            if (h['running'] or h['alternate'] or h['ownership'] or
                                 h.get('pair_fault') or h['phase'] != 'control' or
                                 not h['mute'] or h['failure'] != 'none'):
                raise ValueError('Restore needs an idle DAC without faults. Stop playback first.')
        check_idle()
        control_files.backup(client, before, previous=old)
        original = control_files.load(before)
        if any(original[k] != v for k,v in old.items()):
            raise ValueError('Device changed during backup')
        try:
            for i,k in enumerate(SLOTS,1):
                check_idle()
                target, fields, rev = doc['user_slots'][k], changed[k], revisions[i-1]
                if 'profile' in fields:
                    rev = client.commit(i, rev, target['profile'])
                if 'name' in fields:
                    client.name(i, rev, target['name'])
                if 'listening' in fields:
                    client.listening(i, rev, target['listening'])
                if 'personal' in fields:
                    client.personal(i, target.get('personal', [[0,0,0]]*6), rev=rev)
                if 'renderer' in fields:
                    client.renderer(i, target.get('renderer',[1,0,0,0,0,0,0]), rev=rev)
            check_idle()
            if old['selected_slot'] != doc['selected_slot'] or prefs.get('genre'):
                client.select(SLOTS.index(doc['selected_slot'])+1)
            # Selection can clear bypass. Use separate one-bit writes so the
            # same native allowlist applies as for ordinary individual edits.
            now = client.settings()
            if any(now[k] != prefs[k] for k in ('loss','mute','brightness','class_ab','dre')):
                raise ValueError('Volume or preferences changed during restore')
            for key in GLOBALS:
                if now[key] != doc['settings'][key]:
                    now = client.settings(**{key:doc['settings'][key]})
            for key in preferences:
                check_idle()
                current = client.settings()
                if any(current[k] != now[k] for k in ('brightness','class_ab','dre')) or any(
                        current[k] != prefs[k] for k in ('loss','mute')):
                    raise ValueError('Volume or preferences changed during restore')
                now = client.settings(**{key:settings[key]})
                if any(now[k] != current[k] for k in ('loss','mute','brightness','class_ab','dre')
                       if k != key):
                    raise ValueError('Unexpected preference change during restore')
            if filter_changed:
                check_idle()
                rev = revisions[0]+int('profile' in changed['USER1'])
                control_files.write_filter(client, rev, old['settings']['filter'], settings['filter'])
                now = client.settings()
            after = control_files.snapshot(client)
            if (after['settings'] != settings or after['selected_slot'] != doc['selected_slot']
                    or any(now[k] != prefs[k] for k in ('loss','mute'))):
                raise ValueError('Settings mismatch')
            for i,k in enumerate(SLOTS):
                wanted = dict(doc['user_slots'][k],revision=revisions[i]+int('profile' in changed[k]))
                if after['user_slots'][k] != wanted:
                    raise ValueError(k+' readback mismatch')
        except (OSError, RuntimeError, ValueError, EOFError) as exc:
            raise RuntimeError(f'Restore may be partial. Inspect current settings and {before}. {exc}') from exc
        plan.update(applied=True, backup=str(before),
                    revisions=[after['user_slots'][k]['revision'] for k in SLOTS])
        return plan
