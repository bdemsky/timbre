# SPDX-License-Identifier: GPL-3.0-only
"""Offline checks only. No IORegistry or physical HID access."""
from contextlib import contextmanager
import json

import pytest

from host import device, flash, usb_class
from host.omel import Client
from host.timbre import main
from host.profiles import frame


@pytest.mark.parametrize('old', [1,2])
@pytest.mark.parametrize('fault', ['none','busy','location','receipt','padding','absent','lost','same','query'])
def test_class_change(monkeypatch, capsys, old, fault):
    state = dict(current=old, switched=False, receipt=bytes(8))
    history = []
    target = old if fault=='same' else 3-old

    def inventory():
        if state['switched'] and fault=='absent':
            return []
        port = 2 if state['switched'] and fault=='location' else 1
        return [dict(idVendor=0x2972,idProduct=0x128-state['current'],locationID=port)]

    class Cable(Client):
        def __init__(self):
            self.uac = state['current']
            self.hello()

        def meters(self):
            return dict(running=fault=='busy',alternate=0,failure='none')

        def discovery(self):
            return dict(uac=self.uac)

        def send(self,q):
            if q[8]==1:
                history.append(('hello', self.uac, q[9:17]))
                return frame(q[1:8]+b'\x81'+q[9:17]+bytes([0,1,0,24])+bytes(39))
            assert q[8]==28 and q[17:26]==bytes([1,1,0,0,0,0,0,self.uac,0])
            assert q[26:36]==b'TIMBRE-UAC' and not any(q[37:60])
            new = q[36]
            history.append(('switch' if new else 'query',self.uac,q[9:17]))
            reply = bytes([self.uac,new,1,int(bool(new))])
            if new:
                assert not state['switched'] and new == target and new != self.uac
                state.update(switched=True,current=new,receipt=q[9:17])
                if fault=='lost':
                    raise EOFError('lost reply')
            else:
                reply += bytes(8) if fault=='receipt' else state['receipt']
            return frame(q[1:8]+b'\x9c'+q[9:26]+reply.ljust(33,b'\0')+bytes([fault=='padding']))

    @contextmanager
    def session(*, port, class_target):
        assert port == 1
        assert class_target == (0 if state['switched'] or fault=='query' else target)
        yield Cable()

    monkeypatch.setattr(device,'session',session)
    monkeypatch.setattr(flash,'inventory',inventory)
    if fault=='absent':
        from types import SimpleNamespace
        ticks = iter([0,1,11])
        monkeypatch.setattr(usb_class,'time',SimpleNamespace(monotonic=lambda:next(ticks),sleep=lambda n:None))
    rc=main(['uac'] if fault=='query' else ['uac',f'{target}.0','--yes'])
    assert rc == (0 if fault in ('none','same','query') else 1)
    if rc==0:
        result=json.loads(capsys.readouterr().out)
        assert result['applied']==state['switched']
        assert result['uac']==state['current']
    assert state['switched']==(fault not in ('busy','padding','same','query'))
    if state['switched']:
        assert history[1][0]=='query' and history[1][2]!=history[3][2]
        assert history[2][0]=='hello' and history[2][2]==history[3][2]
    if fault=='none':
        assert history[4][0]=='hello' and history[4][2]!=history[3][2]
        assert history[5][0]=='query'


def test_no_class_write_in_regular_editor():
    client=object.__new__(device.Reader)
    client.token=b'12345678'
    client.uac=2
    client.writable=True
    client.caps=24
    for client.class_target in (None,0,2):
        client.seq=0
        with pytest.raises(ValueError,match='USB class request unavailable'):
            usb_class._request(client,1)
