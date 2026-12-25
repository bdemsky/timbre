# SPDX-License-Identifier: Apache-2.0
"""Local editing, AutoEQ interchange and read-only simulated slot export."""
from contextlib import closing, contextmanager
import json
import math
from pathlib import Path
from tempfile import TemporaryDirectory

import pytest

from host import control_files, device
from host.timbre import main
from host.profiles import ROOT


@pytest.fixture
def folder(monkeypatch):
    monkeypatch.setattr(device,'session',lambda *a,**kw: pytest.fail('unexpected device access'))
    with TemporaryDirectory(dir=ROOT/'build') as directory:
        yield Path(directory)


def test_create_and_reimport(folder,capsys):
    path=folder/'draft.txt'
    assert main(['eq-edit','--add','PK','1000.5','3.257','1.2345',
                 '--preamp','-2','--output',str(path)])==0
    draft=json.loads(capsys.readouterr().out)
    assert not draft['applied'] and draft['preamp_db']==-3.5
    assert draft['bands']==[dict(kind='PK',hz=1001,db=3.26,q=1.235)]
    assert path.read_text()==draft['autoeq']
    assert main(['eq-load',str(path),'--dry-run'])==0
    plan=json.loads(capsys.readouterr().out)
    assert plan['value']['bands']==draft['bands'] and plan['value']['preamp_db']==-3.5
    assert main(['eq-edit','--file',str(path),'--output',str(path)])==1
    assert path.read_text()==draft['autoeq']


def test_edit_backup_and_aliases(folder,capsys):
    path=folder/'source.txt'
    path.write_text('Preamp: -8 dB\nFilter 1: ON LS Fc 100 Hz Gain 1 dB Q 1\n'
                    'Filter 2: OFF PK\nFilter 4: ON HS Fc 3000 Hz Gain 2 dB Q 0.7\n',
                    encoding='utf-8-sig')
    backup=folder/'banks.json'
    control_files.listening_set(path,backup,'USER2')
    outputs=[]
    for key,file in [('--file',path),('--backup',backup)]:
        assert main(['eq-edit',key,str(file),'--remove','1','--set','2','HSC','20000',
                     '-18','20','--add','LSC','20','0','0.1'])==0
        data=json.loads(capsys.readouterr().out)
        assert data['slot']==('USER2' if key=='--backup' else None)
        # Even a negative high shelf can have a resonant peak at high Q.
        assert data['requested_preamp_db']==-8 and data['preamp_db']<=-25
        assert [b['hz'] for b in data['bands']]==[20000,20]
        outputs.append(data['autoeq'])
    assert outputs[0]==outputs[1]
    saved=json.loads(backup.read_text())
    saved['selected_slot']='USER3'
    backup.write_text(json.dumps(saved))
    assert main(['eq-edit','--backup',str(backup)])==1
    assert 'integrity' in capsys.readouterr().err


@pytest.mark.parametrize('bad',[
    ['--add','LS','30','0','1'],['--add','PK','20001','0','1'],
    ['--add','PK','30','NaN','1'],['--add','PK','30','0','0'],
    ['--add','PK','30','0','1']*10,['--remove','1'],['--remove','2'],
    ['--set','1','PK','30','0','1','--remove','1'],['--preamp','1'],
    ['--slot','USER1']])
def test_reject_bad_edit(folder,bad):
    source=folder/'input.txt'
    source.write_text('Filter 1: ON PK Fc 100 Hz Gain 2 dB Q 1')
    out=folder/'out.txt'
    assert main(['eq-edit','--file',str(source),*bad,'--output',str(out)])==1
    assert not out.exists()


def test_recompute_correction_after_removing_boost(folder,capsys):
    source=folder/'boost.txt'
    source.write_text('Preamp: -1 dB\nFilter 1: ON PK Fc 100 Hz Gain 12 dB Q 1\n'
                      'Filter 2: ON PK Fc 500 Hz Gain -3 dB Q 1')
    assert main(['eq-edit','--file',str(source),'--remove','1'])==0
    data=json.loads(capsys.readouterr().out)
    assert data['preamp_db']==data['requested_preamp_db']==-1


def test_shelf_resonance_between_grid_points():
    text = ('Filter 1: ON HSC Fc 18672 Hz Gain 3.96 dB Q 20\n'
            'Filter 2: ON HSC Fc 18820 Hz Gain 0.48 dB Q 20')
    profile = control_files.imported(text)
    bands = profile['bands']
    dense = max(math.prod(control_files.response(b, i/2, 44100) for b in bands)
                for i in range(34000, 43001))
    db = 20 * math.log10(dense)
    assert 24.69 < db < 24.71
    assert 10 * math.log10(control_files.peak_power(bands, 44100)) == pytest.approx(db, abs=.001)
    assert profile['preamp_db'] == -25
    assert control_files.imported('Preamp: -30 dB\n' + text)['preamp_db'] == -30
    with pytest.raises(ValueError, match='headroom'):
        control_files.imported('\n'.join(
            f'Filter {i}: ON HSC Fc 18672 Hz Gain 3.96 dB Q 20' for i in range(1, 6)))


def test_headphone_target(folder,capsys):
    a,b,out = (folder/k for k in ('worn.txt','goal.txt','difference.txt'))
    a.write_text('Preamp: -8 dB\nFilter 1: ON LSC Fc 110 Hz Gain 3 dB Q 0.7\n'
                 'Filter 2: ON PK Fc 1500 Hz Gain -2 dB Q 1')
    b.write_text('Preamp: -12 dB\nFilter 1: ON HSC Fc 8000 Hz Gain -5 dB Q 1\n'
                 'Filter 2: ON PK Fc 1500 Hz Gain -2 dB Q 1')
    args=['eq-target',str(a),str(b),'--output',str(out)]
    assert main(args)==0
    result=json.loads(capsys.readouterr().out)
    assert result['required_bands']==2 and result['peak_db']<1e-10
    assert not result['applied'] and result['preamp_db']==-8
    assert [x['db'] for x in result['bands']]==[3,5]
    assert main(args)==1 and out.read_text()==result['autoeq']
    assert main(['eq-target',str(a),str(a)])==0
    flat=json.loads(capsys.readouterr().out)
    assert flat['required_bands']==0 and flat['bands'][0]['db']==0
    assert flat['preamp_db']==-8 and flat['peak_db']<1e-10


def test_target_approximation(folder,capsys):
    def curve(start):
        return '\n'.join(f'Filter {j+1}: ON PK Fc {start*2**j} Hz Gain {(-1)**j*2} dB Q 1.1'
                         for j in range(10))
    a,b,out=(folder/k for k in ('worn.txt','goal.txt','fit.txt'))
    a.write_text(curve(24))
    b.write_text(curve(30))
    args=['eq-target',str(a),str(b),'--output',str(out)]
    assert main(args)==1 and not out.exists()
    assert main(args+['--fit'])==0
    result=json.loads(capsys.readouterr().out)
    assert result['fitted'] and result['required_bands']==20
    assert result['rms_db']<1 and 0<result['peak_db']<4
    assert control_files.imported(out.read_text())['bands']==result['bands']
    for rate in (44100,48000,88200,96000,176400,192000,352800,384000):
        assert 10*math.log10(control_files.peak_power(result['bands'],rate))+result['preamp_db']<=1e-8
