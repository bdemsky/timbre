# SPDX-License-Identifier: Apache-2.0
"""Synthetic route replies."""
from contextlib import contextmanager
import json

import pytest

from host import device, spdif
from host.omel import Client
from host.timbre import main
from host.profiles import frame


@pytest.mark.parametrize('fault', [
    'ok','query','same','busy','active','fault','unavailable','bad_version','unknown_rate',
    'unexpected_route','padding','lost','stale','verify','wrong_mode','bad_bit','late_start','contradictory'
])
def test_route_change(monkeypatch, capsys, fault):
    requests = []

    class Cable(Client):
        def __init__(self):
            self.hello()

        def discovery(self):
            return dict(uac=2)

        def send(self,q):
            if q[8]==1:
                if fault=='stale' and requests:
                    self.token=requests[0][9:17]
                return frame(q[1:8]+b'\x81'+self.token+bytes([0,1,0,24])+bytes(39))
            assert q[8]==29 and q[18:26]==bytes([1,0,0,0,0,0,2,0])
            assert q[26:38]==b'TIMBRE-SPDIF' and not any(q[39:60])
            requests.append(q)
            stage=len(requests)
            requested=int(fault=='same' or stage>=2)
            if stage==2:
                assert q[17]==1 and q[38]==2 and q[9:17]!=requests[0][9:17]
                if fault=='lost':
                    raise EOFError()
            else:
                assert not q[38]
            if stage==3 and fault=='verify':
                requested=0
            payload=bytearray(34)
            payload[:6]=bytes([1,requested,0,0,1,0])
            if fault in ('busy','active') or (fault=='late_start' and stage==3):
                payload[5]=1
                payload[6:10]=(48000).to_bytes(4,'little')
                if fault=='active':
                    payload[1]=payload[2]=1
            if fault=='fault':
                payload[3:5]=bytes([1,0])
            if fault=='contradictory':
                payload[3]=1
            if fault=='unavailable':
                payload[4]=0
            if fault=='bad_version':
                payload[0]=2
            if fault=='padding':
                payload[33]=1
            if fault=='bad_bit':
                payload[1]=2
            if fault=='wrong_mode':
                self.uac=1
            if fault=='unknown_rate':
                payload[5]=1
                payload[6]=3
            if fault=='unexpected_route':
                payload[2]=1
            return frame(q[1:8]+b'\x9d'+q[9:26]+payload)

    @contextmanager
    def session(*, spdif):
        assert spdif==(0 if fault in ('query','active') else 2)
        yield Cable()

    monkeypatch.setattr(device,'session',session)
    code=main(['spdif'] if fault in ('query','active') else ['spdif','on','--yes'])
    result=capsys.readouterr()
    if fault in ('ok','same','query','active'):
        assert code==0, result
        value=json.loads(result.out)
        assert value['applied']==(fault=='ok')
        assert value['coax_active']==(fault=='active')
        assert value['requested']==(fault!='query')
    else:
        assert code==1
    assert len(requests)==(3 if fault in ('ok','verify','late_start') else 2 if fault=='lost' else 1)


@pytest.mark.parametrize('index', [9,17,18,19,20,24,25,26,38,39,59])
def test_dedicated_route_guard(index):
    reader=device.Reader.__new__(device.Reader)
    reader.caps=24
    reader.token=b'12345678'
    reader.uac=2
    reader.spdif_target=2
    q=bytearray(64)
    q[8]=29
    q[9:17]=reader.token
    q[17]=q[18]=1
    q[24]=2
    q[26:38]=b'TIMBRE-SPDIF'
    q[38]=2
    q[index]^=1
    with pytest.raises(ValueError):
        reader.transfer(q)
