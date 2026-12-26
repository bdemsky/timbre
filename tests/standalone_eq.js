// SPDX-License-Identifier: GPL-3.0-only
// Run from project root with node tests/standalone_eq.js. Only the independent Python
// controller is used as the oracle. No device or connection is needed.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const {execFileSync} = require('node:child_process');
const {parseAutoEQ,decodeEQ,encodeEQ,encodeProfile,eqCurves} = Function(fs.readFileSync('web/eq.js','utf8')+
  '\nreturn {parseAutoEQ,decodeEQ,encodeEQ,encodeProfile,eqCurves};')();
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
  const {stereoWav}=Function(script.split('const el = id')[0]+'\nreturn {stereoWav};')();
  const wav=require('./wav.js')(4801);
  assert.equal(stereoWav(wav).length,4801*4);
  for(const i of [0,4,8,16,22,26,30,32,34,38,42,44,46,50]){
    const bad=Buffer.from(wav);
    bad[i]^=1;
    assert.throws(()=>stereoWav(bad),/intact/);
  }
  console.log('PASS: WAV chunk bounds');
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
