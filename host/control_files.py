# SPDX-License-Identifier: Apache-2.0
"""Profile import and backup for the independent controller."""
import datetime
import hashlib
import json
import math
import os
import re
import tempfile
from pathlib import Path
from .omel import GLOBALS, LABEL, LIMITS, RENDERERS, SLOTS, pack_personal, checked_label, validate_listening
from .profiles import ROOT, autoeq, describe, pack

def local(path, inside=False):
    p=(Path(os.environ.get('TIMBRE_CWD') or '.')/path).resolve()
    if inside and ROOT not in p.parents:
        raise ValueError(f'Move the file into {ROOT} first')
    return p

def _shape(band,rate):
    # Same bilinear state-variable transfer evaluated on the unit circle.
    a=10**(band['db']/40)
    q=band['q']
    g=math.tan(math.pi*band['hz']/rate)
    high=band['kind']=='HSC'
    if band['kind']=='PK':
        k=1/(q*a)
        dry,mix,low=1,k*(a*a-1),0
    else:
        g*=math.sqrt(a) if high else 1/math.sqrt(a)
        k=1/q
        dry=a*a if high else 1
        mix=k*(a-dry)
        low=(1 if high else a*a)-dry
    return g,k,dry,mix,low


def response(band,f,rate=48000):
    g,k,dry,mix,low=_shape(band,rate)
    x=1j*math.tan(math.pi*f/rate)/g
    return abs(dry+(mix*x+low)/(x*x+k*x+1))


def peak_power(bands,rate):
    """Squared peak estimate. Keep the editor's grid, then refine local maxima."""
    shapes=[_shape(b,rate) for b in bands]
    # For t = (tan(pi*f/rate)/g)^2 the denominator is (1-t)^2+k^2*t.
    # Work in squared magnitude to avoid a complex division per section.
    coeffs=[(1/(g*g),k*k,dry,low,(dry*k+mix)**2) for g,k,dry,mix,low in shapes]
    def power(hz):
        w=math.tan(math.pi*hz/rate)
        w2=w*w
        gain=1.
        for inv,k2,dry,low,b2 in coeffs:
            t=w2*inv
            re=1-t
            a=dry*re+low
            gain *= (a*a+b2*t)/(re*re+k2*t)
        return gain

    # The actual shelf pole can lie well away from the labeled corner.
    # Include it even when the warped resonance is narrow near Nyquist.
    grid=[0,rate/2]+[10*(rate/20)**(i/4096) for i in range(4096)]
    grid.extend(b['hz'] for b in bands)
    grid.extend(rate*math.atan(g)/math.pi for g,*_ in shapes)
    grid=sorted(set(grid))
    values=[power(f) for f in grid]
    peak=max(1.,max(values))
    for i in range(1,len(grid)-1):
        v=values[i]
        if (v<=1+1e-12 or v<values[i-1] or v<=values[i+1]):
            continue
        lo,hi=grid[i-1],grid[i+1]
        for _ in range(20):
            delta=(hi-lo)/3
            x,y=power(lo+delta),power(hi-delta)
            peak=max(peak,x,y)
            if x<y:
                lo+=delta
            else:
                hi-=delta
    return peak


def eq_draft(text):
    """Quantize editable filters before computing the final preamp."""
    filters=[]
    pre=None
    indices=set()
    alias={'PK':'PK','PEQ':'PK','LS':'LSC','LSQ':'LSC','LSC':'LSC',
           'HS':'HSC','HSQ':'HSC','HSC':'HSC'}
    for line in text.splitlines():
        line=' '.join(line.split('#')[0].split())
        if not line:
            continue
        if line.startswith('Preamp:') and pre is None:
            pre=line
            continue
        row=re.fullmatch(r'Filter (\d+): (ON|OFF) (\S+)(.*)',line)
        if not row or int(row[1]) in indices:
            raise ValueError('Malformed or duplicate line: '+line)
        indices.add(int(row[1]))
        if row[2]=='OFF':
            continue
        if row[3] not in alias:
            raise ValueError('Unrepresentable filter: '+row[3])
        filters.append(f'Filter {len(filters)+1}: ON '+alias[row[3]]+row[4])
    return describe(autoeq('\n'.join([pre or 'Preamp: 0 dB',*filters])))


def imported(text):
    v=eq_draft(text)
    rates=(44100,48000,88200,96000,176400,192000,352800,384000)
    peak=max(peak_power(v['bands'],rate) for rate in rates)
    loss=max(-v['preamp_db'],10*math.log10(peak))
    v['preamp_db']=-math.ceil(loss*2-1e-9)/2
    if v['preamp_db'] < -60:
        raise ValueError('Insufficient preamp headroom')
    return v

def digest(body):
    return hashlib.sha256(json.dumps(body,sort_keys=True,allow_nan=False).encode()).hexdigest()

def snapshot(client):
    settings=client.settings()
    slots={}
    for i,k in enumerate(SLOTS,1):
        result=client.read(i,True)
        slots[k]={j:result[j] for j in ('name','revision','profile','listening')}
        personal=client.personal(i)
        if any(any(band) for band in personal):
            slots[k]['personal']=personal
        selected=client.renderer(i)
        if selected['selected']!='off':
            slots[k]['renderer']=[selected['bank'],RENDERERS.index(selected['selected']),
                selected['strength'],selected['trim_tenths'],selected['direct'],selected['early'],selected['late']]
    stored = {k:settings[k] for k in GLOBALS+('class_ab','dre','brightness')}
    if settings.get('available',0) & 32:
        if type(settings.get('filter')) is not int or not 0 <= settings['filter'] <= 4:
            raise ValueError('Missing or invalid converter filter')
        stored['filter'] = settings['filter']
    return dict(device=LABEL,selected_slot=SLOTS[settings['selected']-1],
                settings=stored,user_slots=slots)


def advanced(body):
    return any('renderer' in b or 'personal' in b for b in body['user_slots'].values())


def backup_version(body):
    if 'filter' in body['settings']:
        return 3
    return 2 if advanced(body) else 1


def restore_settings(saved, current):
    # v1/v2 have no filter preference. Preserve what is already selected.
    target = dict(saved)
    if 'filter' not in current:
        if target.pop('filter', 0):
            raise ValueError('Backup requires a converter filter unavailable on this firmware')
    elif 'filter' not in target:
        target['filter'] = current['filter']
    return target


def write_filter(client, revision, expected, target):
    current = client.settings()
    if current.get('filter') != expected or not current.get('available',0) & 32:
        raise ValueError('Filter capability or selection changed')
    client.ask(14,1,revision,payload=bytes([32,0,0,0,0,0,target]))
    if client.settings().get('filter') != target:
        raise ValueError('Filter readback mismatch')


def listening_set(source, filename, selected='USER1', *, match_levels=False):
    """Create an offline three-slot comparison from one checked AutoEQ input."""
    path=local(source)
    if selected not in SLOTS or path.stat().st_size>65536:
        raise ValueError('Choose a USER slot and an AutoEQ export up to 64 KiB')
    profile=imported(path.read_text(encoding='utf-8-sig'))
    if not profile['eq'] or not profile['bands']:
        raise ValueError('Include at least one enabled EQ filter')
    recipe=json.loads(Path(__file__).with_name('listening_set.json').read_text(encoding='utf8'))
    slots={k:dict(recipe['slots'][k],revision=0,profile=profile,
                  listening=recipe['listening']) for k in SLOTS}
    body=dict(device=LABEL,selected_slot=selected,settings=recipe['settings'],user_slots=slots)
    if match_levels:
        from .match import propose
        plan=propose(body,None,False)
        for key in SLOTS:
            slots[key]['renderer']=plan[key]['renderer']
    write_backup(body,filename)
    saved=load(filename)
    return dict(offline=True, output=str(filename), selected_slot=selected,
                matched=match_levels, trim_db={k:-b['renderer'][3]/10 for k,b in slots.items()},
                bands=len(profile['bands']), preamp_db=profile['preamp_db'],
                renderers={k:RENDERERS[b['renderer'][1]] for k,b in saved['user_slots'].items()})


def stable_snapshot(client, previous=None):
    """Reject torn multi-report exports, including edits without a revision bump."""
    first = snapshot(client) if previous is None else previous
    fingerprint = digest(first)
    current = snapshot(client)
    if digest(current) != fingerprint:
        raise ValueError('Settings changed during backup. Refresh and retry.')
    return current


def backup(client,filename, *, previous=None):
    return write_backup(stable_snapshot(client, previous),filename)


def write_backup(body,filename):
    body.update(version=backup_version(body),time=datetime.datetime.now(datetime.timezone.utc).isoformat())
    document=dict(body,sha256=digest(body))
    publish_backup(document, filename)
    return document


def publish_backup(document, filename):
    """Publish only a complete, synced backup without replacing an existing file."""
    target = local(filename)
    payload = (json.dumps(document, indent=2, allow_nan=False)+'\n').encode()
    with tempfile.NamedTemporaryFile(dir=target.parent, prefix='.timbre-') as stage:
        stage.write(payload)
        stage.flush()
        os.fsync(stage.fileno())
        stage.seek(0)
        if stage.read() != payload:
            raise OSError('Backup readback mismatch')
        # Same filesystem. A competing export winning the name raises
        # FileExistsError, leaving the original and its permissions intact.
        os.link(stage.name, target)
    # A synced file alone need not have a durable directory entry. Do not
    # allow a reset or restore to follow an unconfirmed publication.
    directory = os.open(target.parent, os.O_RDONLY | getattr(os, 'O_DIRECTORY', 0))
    try:
        os.fsync(directory)
    finally:
        os.close(directory)


def load(filename):
    def unique(items):
        if len(dict(items))!=len(items):
            raise ValueError('Duplicate backup field')
        return dict(items)
    doc=json.loads(local(filename).read_text(encoding='utf8'),object_pairs_hook=unique)
    if not isinstance(doc,dict) or doc.pop('sha256',None)!=digest(doc):
        raise ValueError('Backup integrity failure')
    return validate_body(doc)


def validate_body(doc):
    if (set(doc)!={'version','time','device','selected_slot','settings','user_slots'} or
        type(doc['version'])!=int or doc['version'] not in (1,2,3) or doc['device']!=LABEL or doc['selected_slot'] not in SLOTS or
        not isinstance(doc['time'],str) or not isinstance(doc['user_slots'],dict) or
        set(doc['user_slots'])!=set(SLOTS)):
        raise ValueError('Unsupported backup, identity or selection')
    settings=doc['settings']
    keys=GLOBALS+('class_ab','dre','brightness')
    if doc['version'] == 3:
        keys += ('filter',)
    if (not isinstance(settings,dict) or set(settings)!=set(keys) or
        any(type(settings[k])!=int or not 0<=settings[k]<=limit
            for k,limit in zip(keys,LIMITS+(1,1,100,4))) or settings['steps'] not in (60,120)):
        raise ValueError('Unsupported backup preferences')
    for i,k in enumerate(SLOTS,1):
        bank=doc['user_slots'][k]
        fields={'name','revision','profile','listening'}
        if isinstance(bank,dict) and 'personal' in bank and doc['version']>=2:
            fields.add('personal')
            if not isinstance(bank['personal'],list) or len(bank['personal'])!=6 or not any(bank['personal']):
                raise ValueError('Invalid personal settings')
            if not any(b''.join(pack_personal(x) for x in bank['personal'])):
                raise ValueError('Noncanonical empty personal bank')
        if isinstance(bank,dict) and 'renderer' in bank and doc['version']>=2:
            fields.add('renderer')
            params=bank['renderer']
            if (not isinstance(params,list) or len(params)!=7 or any(type(v)!=int or v<0 for v in params)):
                raise ValueError('Invalid renderer fields')
            version,mode,strength,trim,*gains=params
            if (version!=1 or not 1<=mode<len(RENDERERS) or strength not in range(0,101,20)
                    or (mode==1)!=(strength==0) or ((2<=mode<=4 or mode>=15) and strength!=100)
                    or (mode==14 and i!=3) or trim>120 or max(gains)>100):
                raise ValueError('Invalid renderer configuration')
        if (not isinstance(bank,dict) or set(bank)!=fields or
            type(bank['revision'])!=int or not 0<=bank['revision']<=0xffffffff or
            checked_label(bank['name'])!=bank['name']):
            raise ValueError('Invalid bank metadata')
        validate_listening(i,bank['listening'])
        pack(bank['profile'])
    return doc

def compare_backups(before, after):
    """Compare configuration independently of export time and revision counters."""
    left, right = load(before), load(after)
    changes = []
    revisions = {}
    if left['selected_slot'] != right['selected_slot']:
        changes.append('selected_slot')
    for key in sorted(left['settings'].keys() | right['settings'].keys()):
        if left['settings'].get(key) != right['settings'].get(key):
            changes.append('settings.'+key)
    for slot in SLOTS:
        a, b = left['user_slots'][slot], right['user_slots'][slot]
        revisions[slot] = [a['revision'], b['revision']]
        for key in sorted((a.keys() | b.keys()) - {'revision'}):
            if a.get(key) != b.get(key):
                changes.append(slot+'.'+key)
    return dict(same_configuration=not changes, changes=changes, revisions=revisions)


def restore(client,doc):
    current=snapshot(client)
    settings = restore_settings(doc['settings'], current['settings'])
    slots=doc['user_slots']
    if any(v['revision']==0xffffffff for v in current['user_slots'].values()):
        raise ValueError('Exhausted revision')
    if doc['settings']['steps']==60 and client.settings()['loss']%2:
        raise ValueError('Cannot change steps without altering volume')
    for i,k in enumerate(SLOTS,1):
        v=slots[k]
        rev=client.commit(i,current['user_slots'][k]['revision'],v['profile'])
        client.name(i,rev,v['name'])
        client.listening(i,rev,v['listening'])
        client.personal(i,v.get('personal',[[0,0,0]]*6))
        client.renderer(i,v.get('renderer',[1,0,0,0,0,0,0]))
    client.select(SLOTS.index(doc['selected_slot'])+1)
    client.settings(**{k:v for k,v in settings.items() if k != 'filter'})
    if settings.get('filter') != current['settings'].get('filter'):
        write_filter(client, current['user_slots']['USER1']['revision']+1,
                     current['settings']['filter'], settings['filter'])
    after=snapshot(client)
    if after['settings'] != settings or after['selected_slot'] != doc['selected_slot']:
        raise ValueError('Restore verification failed')
    for k in SLOTS:
        if after['user_slots'][k].get('personal')!=slots[k].get('personal'):
            raise ValueError('Personal verification failed')
        if after['user_slots'][k].get('renderer')!=slots[k].get('renderer'):
            raise ValueError('Renderer verification failed')
        if any(after['user_slots'][k][j]!=slots[k][j] for j in ('name','profile','listening')):
            raise ValueError('Bank verification failed')
    return after
