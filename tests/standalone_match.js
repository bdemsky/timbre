// SPDX-License-Identifier: GPL-3.0-only
// Run against the exact embedded module. No USB connection or playback.
'use strict';
const fs=require('node:fs'), assert=require('node:assert/strict');
const {execFileSync}=require('node:child_process');
const script=fs.readFileSync('docs/index.html','utf8').split('<script>')[1].split('</script>')[0];
const src=script.split('const el = id')[0];
const {analysisInstance,backupSnapshot,firmwareLevelPlan,listeningSet,matchProbe,parseAutoEQ,planRestore,
  profileBackup,rendererNames,startupRecord,withMatchedTrims}=Function(src+
  '\nreturn {analysisInstance,backupSnapshot,firmwareLevelPlan,listeningSet,matchProbe,parseAutoEQ,planRestore,'+
  'profileBackup,rendererNames,startupRecord,withMatchedTrims}')();
const slots=['USER1','USER2','USER3'];
async function check(){
  const profile=parseAutoEQ('Preamp: -4 dB\nFilter 1: ON PK Fc 1200 Hz Gain 2 dB Q 1\n'+
    'Filter 2: ON LSC Fc 80 Hz Gain -3 dB Q 0.7\nFilter 3: ON HSC Fc 8000 Hz Gain 1 dB Q 1');
  const snapshot=await backupSnapshot(await listeningSet(profile,'USER2'));
  const engine=analysisInstance();
  assert.equal(engine.memory.buffer.byteLength,262144);
  assert.throws(()=>engine.memory.grow(1));
  const scratch=new Uint8Array(engine.memory.buffer,engine.energy_input(),4096);
  scratch.set(startupRecord(snapshot));
  scratch[16]^=4;
  assert.equal(engine.energy_begin(),1);
  assert.equal(engine.energy_push(4),5);
  for(const length of [0,1,5,4100,-1]){
    scratch.set(startupRecord(snapshot));
    assert.equal(engine.energy_begin(),0);
    assert.equal(engine.energy_push(length),5);
    assert.equal(engine.energy_push(4),5);
    assert.equal(engine.energy_total(),0);
  }
  const cases=[snapshot];
  for(let i=0;i<rendererNames.length;i++){
    const next=structuredClone(snapshot), b=next.profiles.USER3;
    b.renderer.selected=rendererNames[i];
    b.renderer.strength=i<2?0:100;
    if(i===0) b.listening={...b.listening,mode:2,strength:80,trim_tenths:13};
    if(b.renderer.selected==='lab24') b.personal[0]=[1200,10,-40];
    cases.push(next);
  }
  const backups=await Promise.all(cases.map(async x=>JSON.parse(await profileBackup(x))));
  const oracle=JSON.parse(execFileSync('python3',['-c',`
from host.match import propose
from host.omel import SLOTS
import sys,json
rows=[]
for doc in json.load(sys.stdin):
    p=propose(doc,None,False)
    rows.append([p[k]['trim_tenths'] for k in SLOTS])
print(json.dumps(rows))
`],{input:JSON.stringify(backups)}));
  const matched=await backupSnapshot(await listeningSet(profile,'USER2',true));
  assert.deepEqual(startupRecord(matched),startupRecord(withMatchedTrims(snapshot,oracle[0])));
  assert.deepEqual(await firmwareLevelPlan(matched),oracle[0]);
  // Exercise the bundled panel's preview, apply and cancellation handlers.
  const fields={};
  const el=id=>fields[id]??={files:[],replaceChildren(...rows){this.rows=rows;},
    append(...rows){this.rows.push(...rows);}};
  el('match').open=true;
  let applied=null;
  snapshot.discovery.timbre='0.3.0';
  const reset=Function('el','current','ticket','busy','bulkEdit','issue','row','connection',
    src+'\nconst settled=async()=>{}, steady=s=>s.discovery.timbre==="0.3.0";\n'+script.slice(script.indexOf('let matchPlan='),script.indexOf('// Sound transport for browsers'))+'\nreturn resetMatch;')(
      el,snapshot,true,false,async text=>{applied=text;},msg=>{throw Error(msg);},(k,v)=>[k,v],{sound:false});
  await reset();
  assert.equal(el('estimate').rows.length,3,el('estimate').textContent);
  assert(!el('applyMatch').hidden);
  await el('applyMatch').onclick();
  assert.deepEqual(startupRecord(await backupSnapshot(applied)),startupRecord(matched));
  applied=null;
  const late=reset();
  el('match').open=false;
  reset();
  await late;
  assert(el('applyMatch').hidden);
  await el('applyMatch').onclick();
  assert.equal(applied,null);
  // A file that arrives late or does not fit cannot leave a stale preview.
  el('match').open=true;
  const wav=require('./wav.js')(24000);
  let finish;
  el('matchFile').files=[{name:'late',size:1,arrayBuffer:()=>new Promise(r=>{finish=r;})}];
  const request=el('matchFile').onchange();
  el('matchFile').files=[{name:'current',size:wav.length,arrayBuffer:async()=>Uint8Array.from(wav).buffer}];
  await el('matchFile').onchange();
  const estimate=JSON.stringify(el('estimate').rows);
  assert(!el('applyMatch').hidden);
  finish(new ArrayBuffer(0));
  await request;
  assert.equal(JSON.stringify(el('estimate').rows),estimate);
  assert.match(el('matchSource').textContent,/^current/);
  el('matchFile').files=[{size:11*1024*1024,name:'too large'}];
  await el('matchFile').onchange();
  assert(el('applyMatch').hidden);
  assert.match(el('estimate').textContent,/10 MiB/);
  for(const [i,data] of cases.entries()){
    const before=startupRecord(data);
    const plan=await firmwareLevelPlan(data);
    assert.deepEqual(plan,oracle[i],data.profiles.USER3.renderer.selected);
    const next=withMatchedTrims(data,plan);
    assert.deepEqual(startupRecord(data),before);
    for(const [j,k] of slots.entries()){
      const b=data.profiles[k],owner=b.renderer.selected==='off'?'listening':'renderer';
      assert(plan[j]>=b[owner].trim_tenths);
      assert.deepEqual(next.profiles[k],{...b,[owner]:{...b[owner],trim_tenths:plan[j]}});
    }
    const ops=await planRestore(await profileBackup(next),data);
    assert(ops.every(([cmd,k])=>cmd===(data.profiles[k].renderer.selected==='off'?'listen':'renderer')));
  }
  assert.throws(()=>withMatchedTrims(snapshot,[0,0,0]),/attenuation/);
  const noSpeakers=structuredClone(snapshot);
  noSpeakers.settings.speakers=0;
  await assert.rejects(firmwareLevelPlan(noSpeakers),/disabled/);
  await assert.rejects(firmwareLevelPlan(snapshot,new Uint8Array(4800)),/non-silent/);
  assert.equal(await firmwareLevelPlan(snapshot,null,()=>false),null);
  const pcm=matchProbe();
  assert.equal(Buffer.from(pcm).toString('base64'),execFileSync('python3',['-c',
    'import base64;from host.match import probe;print(base64.b64encode(probe()).decode())'],
    {maxBuffer:1<<20}).toString().trim());
  assert.deepEqual(await firmwareLevelPlan(snapshot,pcm),oracle[0]);
  const loud=await backupSnapshot(await listeningSet(parseAutoEQ(
    'Preamp: 0 dB\nFilter 1: ON LSC Fc 15000 Hz Gain 18 dB Q 1'),'USER1'));
  // An EQ makes room for itself. Without one the soundstage has none.
  loud.profiles.USER1.wire[1]&=~1;
  Object.assign(loud.profiles.USER1.renderer,{selected:'panorama3d',strength:100});
  // Full scale, the two sides against each other
  for(let i=4000;i<pcm.length;i+=2) pcm.set((i>>10&1)===(i>>1&1)?[255,127]:[0,128],i);
  await assert.rejects(firmwareLevelPlan(loud,pcm),/clipped|limiter/);
  console.log('PASS: embedded DSP and Python trim parity for '+cases.length+' sets, bounds, cancellation and clipping');
}
check().catch(e=>{console.error(e);process.exitCode=1;});
