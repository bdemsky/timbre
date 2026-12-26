# SPDX-License-Identifier: Apache-2.0
"""Independent OMEL v1 client for the injected register cable only."""
import math
import secrets
import struct
from .open_hardware import decode
from .monitor import request
from .profiles import describe, frame, pack

FILTERS = ('FAST-LL', 'FAST-PC', 'SLOW-LL', 'SLOW-PC', 'NON-OS')


def converter_report(a):
    """Decode the same preference reply for settings and live monitoring."""
    if len(a) < 40 or a[27] > 254 or a[28] > 1 or a[29] > 100 or a[30] > 1 or a[31] > 1:
        raise ValueError('Invalid converter preferences')
    out = dict(selected=a[26], available=a[32], verified_applied=a[33])
    if any(a[40:59]):
        if (len(a) < 59 or bytes(a[40:42]) != b'S\x01' or a[42] > 16
                or any(a[43+a[42]:59]) or any(not 33 <= c <= 126 for c in a[43:43+a[42]])):
            raise ValueError('Invalid USB serial report')
        out['usb_serial'] = bytes(a[43:43+a[42]]).decode('ascii') or None
    if a[33] & ~a[32]:
        raise ValueError('Unadvertised applied preferences')
    if a[33] & 16:
        raise ValueError('Invalid DRE command report')
    if len(a) >= 60 and a[59]:
        if not a[32] & 16 or a[59] > 2:
            raise ValueError('Invalid DRE command report')
        out['commanded_dre'] = a[59]-1
    if a[32] & 32:
        if a[34] > 4:
            raise ValueError('Invalid converter filter')
        out['filter'] = a[34]
    for name, bit, current, requested, limit in (
            ('filter', 32, a[38], a[34], 5),
            ('class_ab', 8, a[39], a[30], 2)):
        if current:
            if (not a[32] & bit or current > limit or requested >= limit or
                    bool(a[33] & bit) != (current == requested + 1)):
                raise ValueError('Invalid active converter report')
            out['active_'+name] = current - 1
    ranges, gain, active = a[35:38]
    if ranges or gain or active:
        if (ranges not in (1,3) or gain>1 or active>2 or
                not ranges & (1<<gain) or active & ~ranges):
            raise ValueError('Invalid output range report')
        out.update(range_mask=ranges, gain=gain, active_range=active)
    return out


SLOTS = ('USER1', 'USER2', 'USER3')
MODES = ('off','dry','natural','wide','expansive','studio','room','panorama','deep',
         'front','xl','panorama3d','direct15','direct30','direct75')
RENDERERS = ('off','dry','direct15','direct30','direct75','studio','room','panorama',
             'deep','front','xl','panorama3d','natural','wide','expansive')+tuple(f'lab{i:02d}' for i in range(1,25))+('classic','split','virtual')
# The listening modes a screen or button offers all exist on the measured
# renderer. The synthetic versions stay readable and remain in backups.
MEASURED = {mode: RENDERERS.index(mode) for mode in MODES[1:]}
DIRECT_TRIMS = {15: 0, 30: 2, 75: 8}


def measured_params(slot, mode, strength, trim):
    """Measured choice for a listening mode, trim in tenths of a dB."""
    index = MEASURED[mode]
    if (not 0 <= trim <= 120 or strength not in range(0,101,20) or (index == 1) != (strength == 0)
            or (index <= 4 and index != 1 and strength != 100) or (mode == 'expansive' and slot != 3)):
        raise ValueError('Invalid listening selection')
    return [1, index, strength, trim, 100, 100, 100]


GENRES = ('Jazz','Pop','Rock','Dance','R&B','Classic','Hip-hop')


def live_dsp(report):
    """DIAG extensions are absent on earlier devices. Idle has no live stages.
    A preset adds three filters to the ten bands of a profile."""
    version, bands, flags, mode = report[56:60]
    if not any((version, bands, flags, mode)):
        return None
    measured = bool(flags & 1)
    if (version != 1 or bands > 13 or flags & 128 or mode >= len(RENDERERS) or
            (measured and flags & 6) or (mode and not measured) or
            (not report[27] and (bands or flags or mode))):
        raise ValueError('Invalid live DSP report')
    if not report[27]:
        return None
    return dict(bands=bands, measured=RENDERERS[mode] if measured else None,
                scene=bool(flags & 2), crossfeed=bool(flags & 4),
                eq_transition=bool(flags & 8), spatial_transition=bool(flags & 16),
                gain_ramp=bool(flags & 32), pending=bool(flags & 64))


def genre_name(page):
    if page[36] not in (0,len(GENRES)) or page[35]>page[36] or (page[35] and page[33]):
        raise ValueError('Invalid genre selection')
    return GENRES[page[35]-1] if page[35] else None


GLOBALS = ('steps','balance','local_keys','speakers','width','crossfeed','spatial','bypass','reference')
LIMITS = (120,24,1,1,200,3,3,1,2)
PREFS = ('loss','mute','brightness','class_ab','dre')
LISTEN = ('mode','strength','trim_tenths','eq','depth','room')
ERRORS = ('success','range','order','revision conflict','busy','unknown operation','storage')
# Backup schema identifier retained for compatibility with existing exports.
LABEL = 'Open Melody injected UAC2'

def number(data, offset):
    return struct.unpack_from('<I',data,offset)[0]

def checked_label(name):
    if not isinstance(name,str) or not name.isascii() or not name.isprintable() or not name.strip():
        raise ValueError('Expected printable ASCII label')
    return name.upper()[:8]

def validate_listening(slot,v):
    if not isinstance(v,dict) or set(v)!=set(LISTEN) or any(type(x)!=int for x in v.values()):
        raise ValueError('Invalid listening fields')
    mode,strength,trim,*levels=(v[k] for k in LISTEN)
    if (not 0<=mode<len(MODES) or not 0<=trim<=120 or
            any(x not in range(0,101,20) for x in [strength,*levels]) or
            (mode<=1)!=(strength==0) or (mode>=12 and strength!=100)):
        raise ValueError('Invalid listening selection')
    return bytes(v[k] for k in LISTEN)

def pack_personal(band):
    if (not isinstance(band,list) or len(band)!=3 or any(type(v)!=int for v in band)
            or (band!=[0,0,0] and not (20<=band[0]<=20000 and 1<=band[1]<=200 and -120<=band[2]<=120))):
        raise ValueError('Expected integer Hz, Q x10, gain dB x10 or three zeros')
    return struct.pack('<HBb',*band)

class Client:
    uac = 2
    edited=None

    def hello(self):
        self.token=secrets.token_bytes(8)
        a=self.send(request(self.token))
        self.caps=number(a,20)
        if not self.caps&8 or any(a[24:60]) or a[7]!=1:
            raise ValueError('Unsupported OMEL identity')
        self.version='.'.join(map(str,a[17:20]))
        self.seq=0

    def ask(self,op,slot=1,rev=0,page=0,payload=b''):
        if op not in (2,6,24) and not self.caps&16:
            raise ValueError('Editor unavailable')
        if op in (10,11) and not self.caps&32:
            raise ValueError('Journal unavailable')
        if self.seq>=255:
            self.hello()
        self.seq+=1
        q=request(self.token,op,self.seq,page,rev,slot,uac=self.uac)
        q=frame(q[1:26]+payload.ljust(34,b'\0'))
        a=self.send(q)
        if a[17:20]!=q[17:20] or a[24]!=self.uac:
            raise ValueError('Wrong sequence, mode or bank')
        if a[25]:
            raise ValueError(ERRORS[a[25]] if a[25]<len(ERRORS) else 'Invalid status')
        if op not in (6,18,24) and number(a,20)!=rev+(op==4):
            raise ValueError('Unexpected revision')
        if op==4 or op in (15,19,21,23) and payload[:1]==b'\1':
            self.edited=(self.edited or set())|{slot}
        return a

    def hardware(self):
        return decode([self.ask(24,page=i)[26:60] for i in range(3)])

    def personal(self,slot,bands=None,*,rev=None):
        raw=b''
        if bands is not None:
            if not isinstance(bands,list) or len(bands)!=6:
                raise ValueError('Expected three left and three right bands')
            raw=bytes([1])+b''.join(pack_personal(x) for x in bands)
        if rev is None:
            rev=self.diag(slot)['revision']
        data=self.ask(23,slot,rev,payload=raw)[26:50]
        return [list(x) for x in struct.iter_unpack('<HBb',data)]

    def renderer(self,slot,choice=None,*,rev=None):
        if rev is None:
            rev=self.diag(slot)['revision']
        a=self.ask(21,slot,rev,payload=b'' if choice is None else bytes([1,*choice]))[26:60]
        if a[0]!=1 or max(a[1],a[7])>=len(RENDERERS) or a[9]>5:
            raise ValueError('Unsupported renderer response')
        live_rate = a[1] and a[7] and a[9] in (0,4,5) and number(a,10)
        return dict(bank=a[0],selected=RENDERERS[a[1]],strength=a[2],trim_tenths=a[3],
                    direct=a[4],early=a[5],late=a[6],rendering=RENDERERS[a[7]],latency=a[8] if live_rate else None,
                    latency_ms=1000*a[8]/live_rate if live_rate else None,
                    status=('ready','inactive','pending','unsupported rate','transition','speakers disabled')[a[9]],
                    rate=number(a,10),limiter_attacks=number(a,14) if live_rate else None,clips=number(a,18))

    def diag(self,slot):
        a=self.ask(6,slot)
        return dict(slot=slot,revision=number(a,20),state=a[26],active_slot=a[27],
                    active_revision=number(a,30),rate=number(a,34),eq_bypassed=bool(a[28]),
                    live_dsp=live_dsp(a),
                    mute=bool(a[29]),quiet=bool(a[55]),loss_db=a[54]/2,
                    volume_top_db=(number(a,50)&0xffff)/100 if number(a,50)>>16==1 else None,clipped=number(a,38),
                    underruns=number(a,42),overruns=number(a,46))

    def read(self,slot,extended=False):
        result=self.diag(slot)
        rev=result['revision']
        raw=b''.join(self.ask(2,slot,rev,page)[26:60] for page in range(3))
        if not raw[6] and any(raw[68:]):
            raise ValueError('Unexpected scene data')
        result['profile']=describe(raw if raw[6] else raw[:68])
        if extended:
            result['name']=self.name(slot,rev)
            result['listening']=self.listening(slot,rev)
        return result

    def commit(self,slot,rev,profile):
        data=pack(profile)
        if self.seq>250:
            self.hello()
        for k in range(len(data)//34):
            self.ask(3,slot,rev,k,data[k*34:k*34+34])
        self.ask(4,slot,rev)
        r=self.read(slot)
        if r['revision']!=rev+1 or r['profile']!=profile:
            raise ValueError('Profile readback mismatch')
        return rev+1

    def name(self,slot,rev,value=None):
        if value is not None:
            value=checked_label(value)
            self.ask(15,slot,rev,payload=b'\1'+value.encode('ascii'))
        actual=self.ask(15,slot,rev)[26:34].rstrip(b'\0').decode('ascii')
        if value is not None and actual!=value:
            raise ValueError('Name readback mismatch')
        return actual

    def listening(self,slot,rev,values=None):
        if values is not None:
            self.ask(19,slot,rev,payload=b'\1'+validate_listening(slot,values))
        actual=dict(zip(LISTEN,self.ask(19,slot,rev)[26:32]))
        validate_listening(slot,actual)
        if values is not None and actual!=values:
            raise ValueError('Listening readback mismatch')
        return actual

    def settings(self,**changes):
        if set(changes)-set(GLOBALS+PREFS):
            raise ValueError('Unknown setting')
        rev=self.diag(1)['revision']
        out={}
        for names,op,width in ((GLOBALS,16,2),(PREFS,14,1)):
            mask=sum(1<<i for i,k in enumerate(names) if k in changes)
            if mask:
                payload=mask.to_bytes(width,'little')+bytes(changes.get(k,0) for k in names)
                self.ask(op,1,rev,payload=payload)
            a=self.ask(16 if op==16 else 13,1,rev)
            if op==14:
                out.update(converter_report(a))
            else:
                name = genre_name(a)
                if name:
                    out['genre'] = name
            out.update(zip(names,a[26 if op==16 else 27:]))
        if any(out[k]!=v for k,v in changes.items()):
            raise ValueError('Settings readback mismatch')
        return out

    def genre(self,name,rev):
        page=self.ask(16,1,rev)
        genre_name(page)
        if not page[36]:
            raise ValueError('Genre presets unavailable on this firmware')
        payload=bytes([0,2])+bytes(9)+bytes([GENRES.index(name)+1])
        self.ask(16,1,rev,payload=payload)
        if genre_name(self.ask(16,1,rev)) != name:
            raise ValueError('Genre readback mismatch')

    def keep(self,slot=None):
        """What plays and whether it was saved. With a slot, save it there.
        None from firmware without separate saved profiles."""
        try:
            a=self.ask(15,slot or 1,self.diag(slot or 1)['revision'],payload=b'\2KEEP'+bytes([slot is not None]))
        except ValueError as exc:
            if str(exc)!='range':
                raise
            return None
        if a[26]!=1 or a[27]>1 or not 1<=a[28]<=len(SLOTS):
            raise ValueError('Unsupported profile report')
        return dict(changed=bool(a[27]),selected=a[28],timbre='.'.join(map(str,a[29:32])))

    def settle(self):
        """The DAC tries out changes to the profile that plays until they are
        saved. A command that changes a profile means to save it."""
        edited,self.edited=self.edited,None
        if edited:
            now=self.keep()
            if now and now['changed'] and now['selected'] in edited:
                self.keep(now['selected'])

    def load(self,slot,rev=None):
        self.settle()
        self.ask(12,slot,self.diag(slot)['revision'] if rev is None else rev)

    def select(self,slot):
        self.load(slot)
        settings=self.settings()
        if settings['selected']!=slot or settings['bypass'] or settings.get('genre'):
            raise ValueError('Selection readback mismatch')
        return settings

    def meters(self):
        d=self.diag(1)
        data=self.ask(17,1,d['revision'])[26:]
        peak=[number(data,i) for i in (4,8)]
        db=[20*math.log10(x/2**31) if x else None for x in peak]
        d.update(frames=number(data,0),peaks_dbfs=db,malformed=number(data,12),
                 headroom_db=-max(x for x in db if x is not None) if any(peak) else None,
                 crossfades=number(data,16),route=data[20],running=bool(data[21]),
                 pending=bool(data[22]),load=None,packet_timing=None,limiter=None)
        health = self.ask(20, 1, d['revision'])[26:60]
        if health[0] == 2:
            d.update(pair_phase=health[24], pair_fault=health[25], pair_address=health[26],
                     last_address=health[27], last_register=number(health,28),
                     confirmed_operations=int.from_bytes(health[32:34], 'little'))
        elif health[0] != 1 or any(health[24:]):
            raise ValueError('Unsupported health format')
        d.update(configuration=health[1], alternate=health[2], ownership=health[3],
                 generation=number(health,4), uncertain_status=number(health,8),
                 lost_keys=number(health,12), feedback_busy=number(health,16),
                 feedback_invalid=number(health,20))
        phases = ('cold', 'control', 'preparing', 'digital', 'draining', 'inhibited')
        reasons = ('none', 'prerequisite', 'queue', 'converter', 'timeout',
                   'submission', 'engine', 'retirement', 'serial clock', 'serial DMA', 'serial progress', 'serial deadline','converter pair')
        if data[23] >= len(phases) or data[24] >= len(reasons):
            raise ValueError('Unsupported health record')
        d.update(phase=phases[data[23]], failure=reasons[data[24]], detail=data[25],
                 incidents=number(data,26), missed=number(data,30))
        if d['active_slot'] and not d['pending']:
            s=d['active_slot']
            rev=self.diag(s)['revision']
            advanced=self.renderer(s)
            if advanced['selected']!='off':
                d.update(renderer=advanced,limiter=advanced['limiter_attacks'])
                return d
            a=self.ask(9,s,rev)
            d.update(quality=a[58],estimated_ops=number(a,42),peak_ops=number(a,46),
                     fault=bool(a[59]),scene=self.ask(8,s,rev)[26:60].hex())
        return d
