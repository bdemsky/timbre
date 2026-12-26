// SPDX-License-Identifier: GPL-3.0-only
// Run from project root with node tests/standalone_eq.js. Only the independent Python
// controller is used as the oracle. No device or connection is needed.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const {execFileSync} = require('node:child_process');
const {parseAutoEQ,decodeEQ,encodeEQ,encodeProfile,eqCurves,dryLevelPlan} = Function(fs.readFileSync('web/eq.js','utf8')+
  '\nreturn {parseAutoEQ,decodeEQ,encodeEQ,encodeProfile,eqCurves,dryLevelPlan};')();
{ // Ten bands of a profile and three of a preset
  const code=fs.readFileSync('docs/index.html','utf8').match(/<script>([\s\S]*?)<\/script>/)[1].split('const el = id')[0];
  const live=Function(code+'\nreturn liveDSP;')(), report=new Uint8Array(64);
  report[27]=1;
  report.set([1,13],56);
  assert.equal(live(report).bands,13);
  report[57]=14;
  assert.throws(()=>live(report),/Invalid live DSP/);
}
const base = new Uint8Array(102);
base.set([0,2,0,0,210,4,1,0]);
base.set([1,100,130,20,10,0,15,12,30,60,95,50,25,50,10,3,3,2,1,245,2,0,15,24,232],68);
const original = new Uint8Array(base);
const sample = 'Filter 1: ON PK Fc 1200 Hz Gain 5 dB Q 2';
// About +6.22 dB at 44.1 kHz versus +5.44 dB at 48 kHz.
const dualRate = 'Filter 1: ON PK Fc 12000 Hz Gain -12 dB Q 1\nFilter 2: ON PK Fc 18000 Hz Gain 8 dB Q 1';
assert.equal(parseAutoEQ(dualRate).preamp_db,-6.5);
const resonant='Filter 1: ON HSC Fc 18672 Hz Gain 3.96 dB Q 20\nFilter 2: ON HSC Fc 18820 Hz Gain 0.48 dB Q 20';
assert.equal(parseAutoEQ(resonant).preamp_db,-25);
const [resonantPlot]=eqCurves([parseAutoEQ(resonant)],44100);
assert(Math.abs(Math.max(...resonantPlot.map(([,db])=>db))+0.303)<0.001);
const inputs = [sample,dualRate,resonant,'Preamp: -5.005 dB\nFilter 003: ON PEQ Fc 25.5 Hz Gain -2.005 dB Q 0.1005',
  ' # SHELVES\r\nFilter 1: OFF NONE\nFilter 3: ON LS Fc 180 Hz Gain 4.6 dB Q 0.7\nFilter 17: ON HSQ Fc 8200 Hz Gain -3.4 dB Q 0.8',
  ...['PK','LS','LSQ','LSC','HS','HSQ','HSC'].map((type,i)=>Array.from({length:10},(_,k)=>
    'Filter '+(k+1)+': ON '+type+' Fc '+(21+k*2059)+' Hz Gain '+((k+i)%6-3)+' dB Q '+(k+1)).join('\n'))];
const records = JSON.parse(execFileSync('python3',['-c',`
import json,sys
from host import control_files,profiles
data=json.load(sys.stdin)
base=profiles.describe(bytes(data['base']))
out=[]
for text in data['inputs']:
    p=control_files.imported(text)
    p.update({k:base[k] for k in ('crossfeed','spatial','scene')})
    out.append([p,list(profiles.pack(p))])
print(json.dumps(out))
`],{input:JSON.stringify({inputs,base:[...base]}),encoding:'utf8'}));
for (const [i,text] of inputs.entries()) {
  const [model, bytes] = records[i];
  const out = encodeEQ(base,parseAutoEQ(text));
  assert.deepEqual([...out],bytes);
  assert.deepEqual(decodeEQ(out),model);
  assert.deepEqual(encodeEQ(out,decodeEQ(out)),out);
  assert.deepEqual(encodeEQ(out,{eq:false,preamp_db:0,bands:[]}),base);
  assert.deepEqual(base,original);
}
for (const text of ['',sample+'\n'+sample,'Filter 1: OFF PK',sample.replace('PK','BP'),
                    sample.replace('5 dB','19 dB'),sample.replace('1200','20001'),sample.replace('Q 2','Q 0'),
                    sample+'\nPreamp: 1 dB',Array.from({length:11},(_,i)=>sample.replace('1:',i+':')).join('\n'),
                    Array.from({length:4},(_,i)=>sample.replace('1:',i+':').replace('5 dB','18 dB')).join('\n')])
  assert.throws(()=>parseAutoEQ(text));
for (const idx of [7,9,67,76,95,101]) {
  const bad = new Uint8Array(base);
  bad[idx]=255;
  assert.throws(()=>decodeEQ(bad));
}
assert.throws(()=>decodeEQ(base.subarray(1)));
assert.throws(()=>encodeEQ(base,{eq:true,preamp_db:0,bands:Array(3)}));
assert.throws(()=>encodeEQ(base,{eq:true,preamp_db:-0.001,bands:[]}));
assert.throws(()=>encodeEQ(base,{eq:true,preamp_db:-1,bands:[{kind:'PK',hz:200,q:NaN,db:1}]}));
console.log('PASS: browser EQ bytes match Python for '+records.length+' imports, with scene preservation and rejection checks');
const banks=Object.fromEntries(['USER1','USER2','USER3'].map((name,i)=>[name,{
  name,revision:i,profile:decodeEQ(base),listening:{mode:0},personal:Array(6).fill([0,0,0]),
  renderer:{selected:'off',status:i?'inactive':'ready',clips:i}
}]));
banks.USER2.profile.bands.push({kind:'PK',hz:2000,q:1,db:-4});
banks.USER3.listening.mode=11;
banks.USER3.personal[3]=[900,12,-37];
banks.USER2.renderer.selected='studio';
banks.USER2.profile.scene.angle=75;
console.log('PASS: direct three-slot comparison ignores live counters');

// The plotted model includes preamp and every imported center frequency.
for (const rate of [44100,48000,88200,96000,176400,192000,352800,384000]) {
  const profile=parseAutoEQ(sample);
  const [curve,bypass]=eqCurves([profile,{...profile,eq:false}],rate);
  assert.equal(curve[0][0],20);
  assert.equal(curve.at(-1)[0],20000);
  assert(curve.every(([f,v],i)=>Number.isFinite(v) && (i===0 || curve[i-1][0]<f)));
  assert(Math.abs(curve.find(([f])=>f===1200)[1])<1e-9);
  assert(bypass.every(([f,v],i)=>curve[i][0]===f && v===0));
  for(const [kind,edge] of [['LS',0],['HS',-1]]) {
    const [shelf]=eqCurves([parseAutoEQ(sample.replace('PK',kind))],rate);
    assert(shelf.at(edge)[1]>shelf.at(edge===0?-1:0)[1]);
  }
}
console.log('PASS: modeled peak, shelf and bypass overlays at eight rates');

const dry={
  settings:{width:100,balance:12},
  profiles:Object.fromEntries([0,-4,-6].map((db,i)=>['USER'+(i+1),{
    profile:{eq:true,bands:[],preamp_db:db},renderer:{selected:'off'},
    listening:{mode:1,trim_tenths:i*5,eq:100}
  }]))
};
assert.deepEqual(dryLevelPlan(dry),[70,30,10]);
dry.profiles.USER1.listening.trim_tenths=120;
assert.deepEqual(dryLevelPlan(dry),[120,80,60]);
dry.profiles.USER3.renderer.selected='lab01';
assert.throws(()=>dryLevelPlan(dry));
console.log('PASS: 48 kHz dry matching never raises level and excludes measured renderers');

const scenes=JSON.parse(execFileSync('python3',['-c',`
import json,subprocess
from host import scene,profiles
out=[]
tables=[subprocess.check_output(['build/test_space',v],timeout=5) for v in ('presets','matched')]
assert all(len(t)==34*len(scene.NAMES) for t in tables)
for i,name in enumerate(scene.NAMES):
    for matched in (0,1):
        raw=tables[matched][34*i:34*i+34]
        assert scene.decode(raw)==scene.preset(name,matched)
        p=profiles.describe(scene.attach(bytes(68),raw))
        p.update(spatial=True,crossfeed=0.2517)
        out.append([p,list(profiles.pack(p))])
print(json.dumps(out))
`],{encoding:'utf8'}));
for(const [p,wire] of scenes) assert.deepEqual([...encodeProfile(p)],wire);
const full=decodeEQ(base);
assert.deepEqual(encodeProfile(full),base);
assert.deepEqual(encodeProfile(decodeEQ(new Uint8Array(102))),new Uint8Array(102));
for(const patch of [{angle:17},{quality:[0,2,2,256]},{width_low:256},{feed_high:51},
    {correction_half_db:[0,0,-25]},{target_half_db:[0,0,0,0]},{unknown:7}]){
  assert.throws(()=>encodeProfile({...full,scene:{...full.scene,...patch}}));
}
console.log('PASS: full-bank encoding matches all eight scene presets, matched and original');

{
  const script=fs.readFileSync('docs/index.html','utf8').split('<script>')[1].split('</script>')[0];
  const src=script.split('const el = id')[0];
  const {stereoWav,wavLevel,plan}=Function(src+'\nreturn {stereoWav,wavLevel,plan:dryLevelPlan};')();
  // A numeric impulse at the end of a WASM chunk must carry its tail into
  // the next chunk. Compare with integrated power from the frequency model.
  const frames=48001, wav=Buffer.alloc(54+frames*4);
  wav.write('RIFF'); wav.writeUInt32LE(wav.length-8,4);
  wav.write('WAVEJUNK',8); wav.writeUInt32LE(1,16);
  wav.write('fmt ',22); wav.writeUInt32LE(16,26);
  wav.writeUInt16LE(1,30); wav.writeUInt16LE(2,32);
  wav.writeUInt32LE(48000,34); wav.writeUInt32LE(192000,38);
  wav.writeUInt16LE(4,42); wav.writeUInt16LE(16,44);
  wav.write('data',46); wav.writeUInt32LE(frames*4,50);
  const banks=structuredClone(dry);
  banks.profiles.USER3.renderer.selected='off';
  banks.profiles.USER1.listening.trim_tenths=0;
  assert.throws(()=>plan(banks,stereoWav(wav)),/silent/);
  wav.writeInt16LE(-32768,54+8191*4+2);
  const pcm=stereoWav(wav);
  const flat=banks.profiles.USER1.profile;
  const level=wavLevel(flat,pcm);
  assert(Math.abs(level+10*Math.log10(2*frames))<1e-9);
  assert.deepEqual(plan(banks,pcm),[70,30,10]);
  for(const kind of ['PK','HSC','LSC']){
    const prof={...flat,bands:[{kind,hz:2500,q:1.5,db:12}]};
    const response=Function(src+'\nreturn eqMagnitude;')()(prof.bands,48000);
    let energy=0;
    for(let i=0;i<65536;i++) energy+=response((i+.5)*24000/65536)**2;
    assert(Math.abs(wavLevel(prof,pcm)-level-10*Math.log10(energy/65536))<1e-7);
  }
  for(const i of [0,4,8,16,22,26,30,32,34,38,42,44,46,50]){
    const bad=Buffer.from(wav);
    bad[i]^=1;
    assert.throws(()=>stereoWav(bad),/intact/);
  }
  // Halfway through a preview, a failed replacement must invalidate Apply.
  const ui={};
  const el=id=>ui[id]??=( {files:[]} );
  const start=script.indexOf('let matchPlan=');
  const end=script.indexOf("el('applyMatch').onclick",start);
  const init=Function('el','current','ticket',src+'\n'+script.slice(start,end)+'\nreturn resetMatch;');
  el('match').open=true;
  const reset=init(el,banks,true);
  reset();
  assert.equal(ui.applyMatch.hidden,false);
  ui.matchFile.files=[{size:11*1024*1024,name:'too large'}];
  ui.matchFile.onchange();
  assert.equal(ui.applyMatch.hidden,true);
  assert.match(ui.estimate.textContent,/10 MiB/);
  const fractional=structuredClone(banks);
  fractional.profiles.USER1.profile.preamp_db=-.04;
  const trims=plan(fractional,pcm);
  assert.deepEqual(trims,[69,30,10]);
  trims.forEach((t,i)=>fractional.profiles['USER'+(i+1)].listening.trim_tenths=t);
  assert.deepEqual(plan(fractional,pcm),trims);
  fractional.profiles.USER1.listening.mode=0;
  fractional.profiles.USER1.listening.room=50;
  assert.throws(()=>plan(fractional,pcm),/Dry/);
  (async()=>{
    let finish;
    ui.matchFile.files=[{name:'late',size:1,arrayBuffer:()=>new Promise(r=>{finish=r;})}];
    const request=ui.matchFile.onchange();
    ui.matchFile.files=[{name:'current',size:wav.length,arrayBuffer:async()=>Uint8Array.from(wav).buffer}];
    await ui.matchFile.onchange();
    assert.equal(ui.applyMatch.hidden,false);
    const estimate=ui.estimate.textContent;
    assert.equal(estimate,'USER1 -7 dB · USER2 -3 dB · USER3 -1 dB');
    finish(new ArrayBuffer(0));
    await request;
    assert.equal(ui.estimate.textContent,estimate);
    assert.match(ui.matchSource.textContent,/^current/);
    console.log('PASS: late WAV reads cannot replace the current trim preview');
  })().catch(e=>{console.error(e);process.exitCode=1;});
  console.log('PASS: WAV chunk bounds, impulse energy, both shelves, peak EQ, stereo trims and invalidation');
}

// The fit of two headphone corrections agrees with the Python tool.
{
  const src=fs.readFileSync('docs/index.html','utf8').split('<script>')[1].split('</script>')[0].split('const el = id')[0];
  const {headphoneTarget}=Function(src+'\nreturn {headphoneTarget};')();
  const curve=start=>Array.from({length:10},(_,j)=>
    'Filter '+(j+1)+': ON PK Fc '+(start*2**j)+' Hz Gain '+((-1)**j*2)+' dB Q 1.1').join('\n');
  assert.throws(()=>headphoneTarget(curve(24),curve(30)),/20 bands/);
  const got=headphoneTarget(curve(24),curve(30),true), oracle=JSON.parse(execFileSync('python3',['-c',
    'import sys,json;from host.target_eq import transfer; print(json.dumps(transfer(*sys.argv[1:],fit=True)))',curve(24),curve(30)]));
  assert.deepEqual(got.profile.bands,oracle.bands);
  assert.equal(got.profile.preamp_db,oracle.preamp_db);
  assert.equal(got.ideal.bands.length,20);
  assert.equal(got.rms.toFixed(2),oracle.rms_db.toFixed(2));
  assert.equal(got.peak.toFixed(2),oracle.peak_db.toFixed(2));
  assert.equal(headphoneTarget(curve(24),curve(24)).profile.bands[0].db,0);
  console.log('PASS: headphone fit and exact cancellation agree with Python');
}

// Every ? marker in the page has an explanation, and none is left unused.
{
  const help=Function(fs.readFileSync('web/help.js','utf8')+'\nreturn {helpTopics,helpKey};')();
  const page=fs.readFileSync('web/index.html','utf8'), app=fs.readFileSync('web/app.js','utf8');
  const marks=[...page.matchAll(/data-help="([^"]+)"/g)].map(m=>m[1]);
  assert(marks.length>=10);
  for(const m of marks) assert(help.helpTopics[m],m);
  for(const key of Object.keys(help.helpTopics)) assert(marks.includes(key) || app.includes("'"+key),key);
  assert.equal(help.helpKey('Output range · Low'),'Output range');
  assert.equal(help.helpKey('Preamp (dB)'),'Preamp');
  console.log('PASS: '+marks.length+' page help markers and '+Object.keys(help.helpTopics).length+' explanations');
}
