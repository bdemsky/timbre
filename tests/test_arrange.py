# SPDX-License-Identifier: Apache-2.0
from pathlib import Path
from tempfile import TemporaryDirectory

import pytest

from host import control_files as files, device, factory
from host.timbre import main
from host.profiles import ROOT


@pytest.fixture
def paths(monkeypatch):
    monkeypatch.setattr(device, 'session', lambda *a, **kw: pytest.fail('unexpected device access'))
    with TemporaryDirectory(dir=ROOT/'build') as d:
        folder = Path(d)
        curve = folder/'curve.txt'
        curve.write_text('Filter 1: ON PK Fc 700 Hz Gain -2 dB Q 2')
        files.listening_set(curve, folder/'base.json', 'USER2')
        donor = files.load(folder/'base.json')
        donor['settings'].update(brightness=12, filter=3)
        slot = donor['user_slots']['USER2']
        slot['profile'].update(crossfeed=0.1, spatial=True)
        slot['revision'] = 57
        slot['personal'] = [[100, 10, -5]] + [[0, 0, 0]]*5
        files.write_backup(donor, folder/'extra.json')
        curve.write_text('Filter 1: ON PK Fc 2500 Hz Gain 3 dB Q 1')
        yield folder


def run(folder, *options):
    return main(['arrange', str(folder/'base.json'), str(folder/'out.json'), *options])


def test_swap_and_replace_eq(paths):
    base, extra = paths/'base.json', paths/'extra.json'
    before = files.load(base)
    assert run(paths, '--copy', 'USER1', str(extra), 'USER2',
               '--copy', 'USER2', str(base), 'USER1',
               '--name', 'USER1', 'revised', '--start', 'USER3',
               '--eq', 'USER1', str(paths/'curve.txt')) == 0
    result = files.load(paths/'out.json')
    first, second, third = (result['user_slots'][k] for k in files.SLOTS)
    donor = files.load(extra)['user_slots']['USER2']
    assert first['name'] == 'REVISED' and first['revision'] == 0
    assert first['personal'] == donor['personal'] and first['renderer'] == donor['renderer']
    assert first['profile']['crossfeed'] == .1 and first['profile']['spatial']
    assert first['profile']['preamp_db'] == -3 and first['profile']['bands'][0]['hz'] == 2500
    assert second == before['user_slots']['USER1'] and third == before['user_slots']['USER3']
    assert result['settings'] == before['settings'] and result['selected_slot'] == 'USER3'
    assert files.load(base) == before and donor['revision'] == 57
    assert len(factory.encode(result)) == 488
    assert run(paths) == 1 and files.load(paths/'out.json') == result


def test_duplicate_independent(paths):
    assert run(paths, '--copy', 'USER3', str(paths/'base.json'), 'USER1',
               '--eq', 'USER3', str(paths/'curve.txt')) == 0
    result = files.load(paths/'out.json')
    assert result['selected_slot'] == 'USER2'
    assert result['user_slots']['USER1']['profile']['bands'][0]['hz'] == 700
    assert result['user_slots']['USER3']['profile']['bands'][0]['hz'] == 2500


@pytest.mark.parametrize('args', [
    ('--name', 'USER4', 'A'), ('--name', 'USER1', '123456789'),
    ('--name', 'USER1', 'A', '--name', 'USER1', 'B'), ('--name', 'USER2', ' '),
    ('--name', 'USER1', 'ß'), ('--eq', 'USER1', 'bad.txt')])
def test_invalid(paths, args):
    assert run(paths, *args) == 1 and not (paths/'out.json').exists()


@pytest.mark.parametrize('variant', ['renderer','listening','corrupt'])
def test_incompatible(paths, variant):
    doc = files.load(paths/'extra.json')
    slot = doc['user_slots']['USER3']
    if variant == 'renderer':
        slot['renderer'][1] = 14
    elif variant == 'listening':
        slot['listening'].update(mode=4, strength=100)
    donor = paths/'third.json'
    files.write_backup(doc, donor)
    if variant == 'corrupt':
        donor.write_text(donor.read_text().replace('USER3','USER9'))
    else:
        files.load(donor)
    assert run(paths, '--copy', 'USER1', str(donor), 'USER3') == 1
    assert not (paths/'out.json').exists()
