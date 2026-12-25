# SPDX-License-Identifier: GPL-3.0-only
"""The page's own command code, a simulated phone, then the DAC's settings.
Usage: check_phone.py PATH_TO_TEST_PHONE"""
import json, struct, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import numpy as np
sys.path.insert(0, str(Path(__file__).parent))
import check_audio_link as link
root = link.root
sources = [str(root/'web'/n) for n in ('eq.js','link.js','phone.js')]
bands = [dict(kind=k,hz=h,q=q,db=d) for k,h,q,d in [
    ('LSC',105,.7,5.5),('PK',61,1.41,-2.1),('PK',200,.5,-3.2),('PK',850,2,1.3),('PK',1900,1.7,-1.4),
    ('PK',3100,2.5,2.2),('PK',5200,4,-4.6),('PK',6800,3.1,3.4),('PK',9000,1.2,1.1),('HSC',10000,.7,-3.5)]]
eq = dict(bands=bands, preamp_db=-6.5)
script = '''const fs=require("fs");const [s,rate,eq]=JSON.parse(process.argv[1]);
const run=Function(s.map(f=>fs.readFileSync(f,"utf8")).join("\\n")+";return {phoneCommands:phoneCommands,phoneSound:phoneSound}")();
const c=run.phoneCommands;
const frames=[...c.eq(2,eq,77),...c.listen(2,1),...c.eqEnable(false),...c.select(3),...c.listen(3,2),...c.eq(3,{...eq,bands:eq.bands.slice(0,3)},78)];
process.stdout.write(Buffer.from(run.phoneSound(frames,rate).buffer))'''
# One of each command from PHONE_EDIT on.
scene = dict(enabled=1,width_low=90,width_high=140,width_50hz=16,feed_low=12,feed_high=3,feed_50hz=14,bass_10hz=14,angle=30,
             depth=90,direct=85,early=36,late=37,decay_10ms=120,trim_quarter_db=6,quality=[3,3,2,1],
             correction_half_db=[-24,3,24],target_half_db=[5,-6,7])
personal = [[80,7,60],[0,0,0],[20000,200,-120],[1000,10,-5],[0,0,0],[0,0,0]]
newer = '''const fs=require("fs");const [s,rate,eq,scene,personal]=JSON.parse(process.argv[1]);
const run=Function(s.map(f=>fs.readFileSync(f,"utf8")).join("\\n")+";return {c:phoneCommands,phoneSound}")(), c=run.c;
const frames=[...c.reset(),...c.eq(1,{...eq,eq:false},5),...c.eqSlot(1,true),...c.scene(1,{spatial:true,crossfeed:.1,scene}),
  ...c.renderer(2,[1,38,100,30,90,80,70]),...c.personal(2,personal),...c.listening(3,[7,60,12,80,20,40]),...c.name(3,"NIGHT 1"),
  ...c.globals([[0,60],[1,9],[4,140],[8,2]]),...c.globals([[9,5]]),...c.preferences([[2,100],[3,1],[4,0]]),...c.preferences([[5,4]]),
  ...c.preferences([[6,1]]),...c.microphoneGain(4),...c.microphone(false)];
process.stdout.write(Buffer.from(run.phoneSound(frames,rate).buffer))'''
def encode(js, *values):
    raw = subprocess.run(['node','-e',js,json.dumps([sources,*values])],check=True,stdout=subprocess.PIPE).stdout
    return np.frombuffer(raw,'<f4').astype(float)
def settings(raw):
    d = subprocess.run([sys.argv[1],'record',str(raw[0])],input=raw[1],capture_output=True,check=True).stdout
    p, live = d[:488], d[488:]
    slot = lambda i: p[344+45*i:389+45*i]
    bank = lambda i: p[16+106*i:118+106*i]
    order = [v if isinstance(v,list) else [v] for v in scene.values()]
    return (p[8:10]==bytes([1,100]) and p[333:344]==bytes([60,9,0,1,140,0,0,0,2,1,0]) and p[479]==4 and
        bank(0)[:2]==bytes([10,3]) and struct.unpack('<hH',bank(0)[2:6])==(-650,1000) and
        bank(0)[68:102]==struct.pack('34B',*[v&255 for f in order for v in f],*[0]*9) and
        slot(1)[14:21]==bytes([1,38,100,30,90,80,70]) and slot(1)[21:45]==b''.join(struct.pack('<HBb',*b) for b in personal) and
        slot(2)[8:14]==bytes([7,60,12,80,20,40]) and slot(2)[:8]==b'NIGHT 1\0' and
        live[1:4]==bytes([31,0,1]) and live[5]==5 and live[6]==4 and live[16]==1 and not live[17]&1)
def sound(rate):
    raw = subprocess.run(['node','-e',script,json.dumps([sources,rate,eq])],check=True,stdout=subprocess.PIPE).stdout
    return np.frombuffer(raw,'<f4').astype(float)
def path(case, x):
    name, page, dac, level, volume = case
    if page != dac: x = link.resample(x,page,dac)
    seconds = len(x)/dac
    if level is not None: x = x+link.music(np.random.default_rng(page+dac),len(x),dac,level,-40)
    x = np.clip(x,-1,1)*10**(volume/20)
    return np.clip(np.round(x*32767),-32768,32767).astype('<i2').tobytes(), seconds
def run(case):
    name, page, dac = case[:3]
    raw, _ = path(case,encode(newer,page,eq,scene,personal))
    every = settings((dac,raw))
    raw, seconds = path(case,sound(page))
    d = json.loads(subprocess.run([sys.argv[1],str(dac)],input=raw,capture_output=True,check=True).stdout)
    kinds = ['PK','LSC','HSC']
    want = [[kinds.index(b['kind']),b['hz'],b['db'],b['q']] for b in bands]
    ok = (d['selected']==3 and not d['bypass'] and d['modes']==[0,3,11] and not d['refused'] and
          d['eq'][1]==dict(preamp=-6.5,bands=want) and d['eq'][2]==dict(preamp=-6.5,bands=want[:3]) and not d['eq'][0]['bands'] and every)
    return f"{name:34} {'PASS' if ok else 'FAIL'} accepted {d['accepted']} refused {d['refused']} in {seconds:.1f} s", ok
if __name__ == '__main__':
    cases = [('no music, 48 kHz',48000,48000,None,0),('no music, 44.1 kHz',44100,44100,None,0),
             ('music, page 48, DAC 44.1 kHz',48000,44100,-18,0),('music, page 44.1, DAC 48 kHz',44100,48000,-18,0),
             ('music, volume 20 dB down',48000,48000,-18,-20),('loud music',48000,48000,-12,0),
             ('music, DAC 88.2 kHz',44100,88200,-18,0),('music, DAC 96 kHz',48000,96000,-18,0),
             ('music, DAC 192 kHz',48000,192000,-18,0),('music, DAC 176.4 kHz',48000,176400,-18,0),
             ('music, DAC 384 kHz',48000,384000,-18,0)]
    with ThreadPoolExecutor(4) as pool: rows = list(pool.map(run,cases))
    for text, _ in rows: print(text)
    sys.exit(not all(ok for _, ok in rows))
