# SPDX-License-Identifier: GPL-3.0-only
"""Command line tool without a DAC."""
from contextlib import contextmanager
import json
import os
import subprocess
import sys
import threading
from types import SimpleNamespace

import pytest

from host import device, native
from host.monitor import request
from host.timbre import main
from host.profiles import frame


def test_every_command_has_help(capsys, monkeypatch):
    monkeypatch.setattr(device,'session',lambda *a, **kw: pytest.fail('Unexpected session'))
    names = {n for group in native.GROUPS.values() for n in group.split()}
    assert len(names) > 30
    for name in sorted(names):
        with pytest.raises(SystemExit) as exit:
            main([name,'--help'])
        assert exit.value.code == 0
        assert name in capsys.readouterr().out
    assert main(['capabilities']) == 0
    assert json.loads(capsys.readouterr().out)['identity'] is None


def test_previews_are_offline(monkeypatch,capsys):
    monkeypatch.setattr(device,'session',lambda *a,**kw:pytest.fail('Unexpected session'))
    for args, expected in ((['volume','-11.1'],23), (['volume','--step','110'],10),
                           (['led','on'],25), (['supply','fixed'],1), (['dre','off'],0),
                           (['gain','high'],1), (['filter','NON-OS'],4), (['width','80'],80)):
        assert main([*args,'--dry-run']) == 0
        plan = json.loads(capsys.readouterr().out)
        assert plan['offline'] and not plan['applied'] and plan['value'] == expected
    for args in (['volume','-61'],['volume','1'],['volume','NaN'],['volume','--step','121'],
                 ['volume'],['width','250'],['name','123456789','--slot','USER1']):
        assert main([*args,'--dry-run']) == 1
    assert main(['factory-reset','--yes']) == 1
    assert main(['supply','fixed','--yes']) == 1
    assert main(['volume','-18','--expect','0']) == 1


def test_bridge_rejects_extra_fields_and_unmute():
    def valid(op, data):
        q = request(bytes(range(8)), op, 1, revision=42)
        return device._preference_request(frame(q[1:26]+data.ljust(34,b'\x00')))
    for mask, maximum in ((1,120),(4,100),(8,1),(16,1),(32,4),(64,1)):
        payload = bytes([mask]) + bytes(mask.bit_length()-1)
        assert valid(14,payload+bytes([maximum]))
        assert not valid(14,payload+bytes([maximum+1]))
        assert not valid(14,payload+bytes([maximum,1]))
    assert valid(14,bytes([2,0,1]))
    for i in range(1,34):
        bad = bytearray([2,0,1])+bytes(31)
        bad[i] += 1
        assert not valid(14,bytes(bad))
    for mask in (0,2,3,5,7,12,255):
        assert not valid(14,bytes([mask]))
    assert valid(18,b'DEFAULTS*')
    assert not valid(18,b'DEFAULTS+')
    assert not valid(18,b'DEFAULTS*'+bytes(11)+b'!')


@pytest.mark.parametrize('code,kind,reason', [
    (4,ValueError,'make cli'), (5,OSError,'output report failed'),
    (6,TimeoutError,'no matching OMEL reply'), (3,EOFError,'disconnected')])
def test_native_bridge_exit_diagnosis(code,kind,reason):
    # Respond to the first HELLO by closing stdout, without opening HID.
    script = 'import sys; sys.stdin.buffer.read(64); sys.exit('+str(code)+')'
    with subprocess.Popen([sys.executable,'-c',script],stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE,bufsize=0) as helper:
        with pytest.raises(kind,match=reason):
            device.Reader(helper)


@pytest.mark.parametrize('caps', [24, 56, 88, 120])
@pytest.mark.parametrize('restart', [False, True])
@pytest.mark.parametrize('playing', [False, True])
def test_restart_request(monkeypatch, caps, restart, playing):
    """With and without settings saved in the DAC (capability 32)."""
    here, there = os.pipe(), os.pipe()
    seen = []

    def dac():
        for _ in range(2):
            q = os.read(here[0], 64)
            seen.append(q)
            if q[8] == 1:
                body = q[1:8]+b'\x81'+q[9:17]+bytes([0, 1, 0, caps])
            else:
                body = q[1:8]+b'\x99'+q[9:25]+(b'\x04' if playing else b'\0ACCEPTED')
            os.write(there[1], frame(body.ljust(59, b'\0')))

    @contextmanager
    def session(*, download, port):
        assert download and port is None
        pipe = lambda fd: SimpleNamespace(fileno=lambda: fd)
        yield SimpleNamespace(uac=2, caps=caps, process=SimpleNamespace(stdin=pipe(here[1]), stdout=pipe(there[0])))
    monkeypatch.setattr(device, 'session', session)
    monkeypatch.setattr(device, '_check_entry', lambda c: {})
    worker = threading.Thread(target=dac, daemon=True)
    worker.start()
    try:
        if playing:
            with pytest.raises(ValueError, match='Stop playback'):
                device.enter_rom(restart=restart)
        else:
            text = device.enter_rom(restart=restart)['next']
            assert ('not saved yet' in text) == (restart and bool(caps & 32))
        worker.join(3)
        assert len(seen) == 2 and seen[1][26:36] == (b'MELODY-RUN' if restart else b'MELODY-ROM')
    finally:
        for fd in here+there:
            os.close(fd)


def test_wrong_number_is_explained(capsys):
    from host.timbre import main
    assert main(['balance', 'abc', '--dry-run']) == 1
    assert 'Expected a number' in capsys.readouterr().err


@pytest.mark.parametrize('playing', [False, True])
def test_restore_needs_silence_not_a_mute_setting(monkeypatch, tmp_path, playing):
    """The DAC starts unmuted, so an idle one reports quiet output with mute off."""
    slot = dict(profile={}, name='A', listening={}, personal=[], renderer=[], revision=1)
    state = dict(settings={k: 0 for k in (*device.GLOBALS, 'brightness', 'class_ab', 'dre')},
                 selected_slot='USER1', user_slots={k: dict(slot) for k in device.SLOTS})
    live = dict(running=playing, alternate=0, ownership=0, phase='control', mute=not playing, failure='none')

    class Fake:
        caps = 16
        meters = staticmethod(lambda: live)
        settings = staticmethod(lambda: dict(state['settings'], mute=0, loss=53, available=0))

    @contextmanager
    def session(**_):
        yield Fake()
    files = device.control_files
    monkeypatch.setattr(device, 'session', session)
    monkeypatch.setattr(files, 'load', lambda _: state)
    monkeypatch.setattr(files, 'snapshot', lambda _: state)
    monkeypatch.setattr(files, 'backup', lambda *_, **__: None)
    monkeypatch.setattr(files, 'restore_settings', lambda wanted, _: wanted)
    def run():
        return device.restore_profiles('a.json', [1, 1, 1], 'b.json', apply=True)
    if playing:
        with pytest.raises(ValueError, match='idle'):
            run()
    else:
        assert run()['applied']


def test_files_belong_to_the_callers_folder(monkeypatch, tmp_path):
    files = device.control_files
    monkeypatch.setenv('TIMBRE_CWD', str(tmp_path))
    assert files.local('a.json') == (tmp_path/'a.json').resolve()
    with pytest.raises(ValueError, match='Move the file'):
        files.local('a.bin', inside=True)


def test_live_filter_count():
    """Ten bands of a profile and three of a preset."""
    from host.omel import live_dsp
    report = bytearray(64)
    report[27] = 1
    report[56:58] = bytes([1, 13])
    assert live_dsp(report)['bands'] == 13
    report[57] = 14
    with pytest.raises(ValueError, match='Invalid live DSP'):
        live_dsp(report)
