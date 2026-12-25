// SPDX-License-Identifier: GPL-3.0-only
// Run from project root with node tests/standalone_eq.js. Only the independent Python
// controller is used as the oracle. No device or connection is needed.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const {execFileSync} = require('node:child_process');
const {parseAutoEQ,decodeEQ,encodeEQ,encodeProfile,profileDifferences,eqCurves,dryLevelPlan} = Function(fs.readFileSync('web/eq.js','utf8')+
  '\nreturn {parseAutoEQ,decodeEQ,encodeEQ,encodeProfile,profileDifferences,eqCurves,dryLevelPlan};')();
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
assert.deepEqual(profileDifferences(banks),[]);
banks.USER2.profile.bands.push({kind:'PK',hz:2000,q:1,db:-4});
banks.USER3.listening.mode=11;
banks.USER3.personal[3]=[900,12,-37];
banks.USER2.renderer.selected='studio';
banks.USER2.profile.scene.angle=75;
const diff=Object.fromEntries(profileDifferences(banks).map(([label,...values])=>[label,values]));
assert.deepEqual(diff['Band 1'],['—','PK · 2000 Hz · Q 1 · -4 dB','—']);
assert.equal(diff['Listening mode'][2],'Panorama 3D');
assert.equal(diff.Renderer[1],'studio');
assert.equal(diff['Personal · R1'][2],'900 Hz · Q 1.2 · -3.7 dB');
assert.deepEqual(diff['Scene · angle'],['30','75','30']);
assert.equal(Object.keys(diff).length,5);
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

// Exercise the actual scene form callbacks embedded in the standalone page.
{
  const source=fs.readFileSync('docs/index.html','utf8').split('<script>')[1].split('const el = id')[0];
  const node=()=>({append(){},replaceChildren(){}});
  const editor=Function('node',source+'\nreturn sceneEditor;')(node);
  const fields={},buttons={};
  const input=(parent,label,value)=>fields[label]={value:String(value)};
  const button=(parent,label,callback)=>{buttons[label]=callback;};
  let pending;
  editor(node(),{profile:full,listening:{mode:0},renderer:{selected:'off'}},
    {width:100,speakers:1},'USER2',input,button,(cmd,label,value)=>{
      assert.equal(cmd,'profile');
      pending=value;
    });
  buttons['Apply scene']();
  assert.deepEqual(pending,full);
  let i=0;
  for(const name of ['Dry','Studio','Room','Panorama','Deep','Front','XL','Panorama 3D']){
    for(const matched of [0,1]){
      fields['Starting point'].value=name;
      fields['Preset level'].value=String(matched);
      fields['Starting point'].onchange();
      buttons['Apply scene']();
      assert.deepEqual(pending,{...full,scene:scenes[2*i+matched][0].scene});
    }
    i++;
  }
  fields['Trim (dB)'].value='-4.25';
  fields['Decay (ms)'].value='1510';
  fields['352.8–384 kHz'].value='0';
  buttons['Apply scene']();
  assert.equal(pending.scene.trim_quarter_db,17);
  assert.equal(pending.scene.decay_10ms,151);
  assert.equal(pending.scene.quality[3],0);
  buttons['Clear scene']();
  assert.deepEqual(pending,{...full,scene:null});
  console.log('PASS: standalone scene form, conversions, 16 preset variants and clearing');
}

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

// Run the local designer using the generated script, its real WASM validator
// and a small DOM fixture. No WebHID instance or USB session is available.
{
  const script=fs.readFileSync('docs/index.html','utf8').split('<script>')[1].split('</script>')[0];
  const src=script.split('const el = id')[0];
  const handlers=script.slice(script.indexOf('const demoEQ='),script.indexOf('function openPanel('));
  const ui={},downloads=[];
  class Element {
    constructor(tag,text){
      this.tag=tag;this.textContent=text;this.value='';this.children=[];
    }
    setAttribute(k,v){this[k]=v;}
    get childElementCount(){return this.children.length;}
    get valueAsNumber(){return this.value===''?NaN:Number(this.value);}
    append(...nodes){for(const n of nodes){n.parent=this;this.children.push(n);}}
    add(n){this.append(n);}
    querySelector(){return null;}
    remove(){this.parent.children=this.parent.children.filter(n=>n!==this);}
    replaceChildren(...nodes){this.children=[];this.append(...nodes);this.value=nodes[0]?.value??'';}
    focus(){}
    select(){}
    click(){}
    showModal(){this.open=true;}
    close(){this.open=false;}
  }
  const el=id=>ui[id]??=new Element();
  const current={settings:{selected:1},profiles:structuredClone(banks)};
  current.profiles.USER1.profile.bands=structuredClone(current.profiles.USER2.profile.bands);
  current.profiles.USER2.profile.eq=true;
  const before=structuredClone(current);
  const asked=[];
  let answer=true;
  const start=Function('el','node','Option','current','connection','ticket','busy','selected',
    'drawResponse','URL','setTimeout','submitEdit','window','document',src+'\n'+handlers+'\nreturn ()=>preview;');
  const preview=start(el,(...args)=>new Element(...args),class {
    constructor(text,value){this.value=value;}
  },current,{},true,false,'USER2',(p,prior,ideal)=>{ui.chart=p;ui.ideal=ideal;},
    {createObjectURL:b=>{downloads.push(b);return 'test';}},()=>{},()=>assert.fail('unexpected edit'),{confirm:text=>{asked.push(text);return answer;}},{querySelectorAll:()=>[]});
  assert.equal(ui.eqFrom.value,'USER2');
  ui.eqLoad.onclick();
  assert.equal(asked.length,0);
  assert.equal(ui.eqSlot.value,'USER2');
  assert.deepEqual(preview().bands,current.profiles.USER2.profile.bands);
  assert.equal(preview().eq,true);
  ui.eqSlot.value='USER3';
  ui.eqSlot.onchange();
  assert.equal(ui.eqApply.disabled,false);
  ui.eqFrom.value='USER1';
  ui.eqLoad.onclick();
  assert.match(ui.eqStatus.textContent,/EQ is off in USER1/);
  assert.equal(preview(),null);
  assert(ui.eqApply.disabled && ui.eqExport.disabled);
  ui.eqFlat.onclick();
  assert.equal(preview().preamp_db,0);
  const row=ui.eqBands.children[0];
  const [kind,hz,gain,q]=row.children.slice(1,5).map(label=>label.children[0]);
  const input=(field,v)=>{field.value=String(v);field.oninput();};
  input(kind,'HSC');input(hz,6250);input(q,.707);
  input(row.children[6],6);
  assert.equal(preview(),ui.chart);
  assert.equal(preview().bands[0].db,6);
  assert.equal(preview().preamp_db,-6);
  assert.equal(+ui.eqGain.value,0);
  ui.eqExport.onclick();
  downloads[0].text().then(t=>{
    assert.equal(t,'Preamp: -6 dB\nFilter 1: ON HSC Fc 6250 Hz Gain 6 dB Q 0.707\n');
  }).catch(e=>{console.error(e);process.exitCode=1;});
  input(gain,-3);
  assert.equal(preview().preamp_db,0);
  input(ui.eqGain,-4.25);
  assert.equal(preview().preamp_db,-4.5);
  for(const [field,bad] of [[ui.eqGain,1],[hz,20.5],[q,0],[gain,''],[gain,18.01]]){
    const old=field.value;
    input(field,bad);
    assert.equal(preview(),null);
    assert(ui.eqApply.disabled && ui.eqExport.disabled && ui.setSave.disabled);
    ui.eqExport.onclick();
    assert.equal(downloads.length,1);
    input(field,old);
  }
  row.children[5].onclick();
  assert.equal(preview(),null);
  for(let i=0;i<11;i++)ui.eqAdd.onclick();
  assert.equal(preview().bands.length,10);
  assert.equal(ui.eqAdd.disabled,true);
  // The pop-up leaves the equalizer alone until its filters are used, and
  // replacing unsaved edits needs a confirmation.
  const edited=preview();
  ui.eqImportOpen.onclick();
  assert(ui.eqImport.open);
  ui.eqText.value='bad';
  ui.eqText.oninput();
  assert(ui.eqUse.disabled);
  assert.equal(ui.eqImportStatus.className,'error');
  ui.eqUse.onclick();
  ui.eqExample.onclick();
  assert(!ui.eqUse.disabled);
  assert.equal(preview(),edited);
  answer=false;
  asked.length=0;
  ui.eqUse.onclick();
  ui.eqLoad.onclick();
  assert.equal(asked.length,2);
  assert.equal(preview(),edited);
  answer=true;
  ui.eqUse.onclick();
  assert(!ui.eqImport.open);
  assert.equal(preview().bands.length,5);
  assert.deepEqual(current,before);
  (async()=>{
    const curve=start=>Array.from({length:10},(_,j)=>
      'Filter '+(j+1)+': ON PK Fc '+(start*2**j)+' Hz Gain '+((-1)**j*2)+' dB Q 1.1').join('\n');
    ui.targetSource.files=[new Blob([curve(24)])];
    ui.targetGoal.files=[new Blob([curve(30)])];
    const prior=preview();
    await ui.targetPreview.onclick();
    assert.match(ui.targetStatus.textContent,/20 bands/);
    assert.equal(preview(),prior);
    ui.targetFit.checked=true;
    ui.targetFit.onchange();
    await ui.targetPreview.onclick();
    assert.equal(preview(),prior);
    ui.eqUse.onclick();
    const oracle=JSON.parse(execFileSync('python3',['-c',
      'import sys,json;from host.target_eq import transfer; print(json.dumps(transfer(*sys.argv[1:],fit=True)))',
      curve(24),curve(30)]));
    assert.deepEqual(preview().bands,oracle.bands);
    assert.equal(ui.ideal.bands.length,20);
    assert.equal(ui.ideal.preamp_db,preview().preamp_db);
    assert.equal(preview().preamp_db,oracle.preamp_db);
    assert(ui.targetStatus.textContent.includes(oracle.rms_db.toFixed(2)+' dB RMS'));
    assert(ui.targetStatus.textContent.includes(oracle.peak_db.toFixed(2)+' dB peak'));
    ui.targetGoal.files=ui.targetSource.files;
    await ui.targetPreview.onclick();
    ui.eqUse.onclick();
    assert.equal(preview().bands[0].db,0);
    assert.equal(ui.ideal,null);
    const pending=ui.targetPreview.onclick();
    ui.eqExample.onclick();
    await pending;
    ui.eqUse.onclick();
    assert.equal(preview().bands.length,5);
    assert.deepEqual(current,before);
    console.log('PASS: local headphone fit, exact cancellation, stale selection and Python agreement');
  })().catch(e=>{console.error(e);process.exitCode=1;});
  console.log('PASS: inline EQ draft, slot copy, text round-trip, headroom, slider, export and invalidation');
}

// Exercise the same profile view switch as the standalone page. No DOM
// package or device is required. Switching depth must preserve draft nodes.
{
  const ui=fs.readFileSync('web/app.js','utf8');
  const source=ui.slice(ui.indexOf('const profileViews='),ui.indexOf('function editView('));
  let focused=null;
  const node=(tag,text)=>({
    tag,text,attrs:{},children:[],
    append(child){this.children.push(child);},
    setAttribute(k,v){this.attrs[k]=v;},
    focus(){focused=this;}
  });
  const tabs=Function('node',source+'\nreturn profileTabs;')(node);
  const editor=node('div');
  const [basic,advanced]=tabs(editor,'USER1');
  const [first,last]=editor.children[0].children;
  assert.equal(basic.hidden,false);
  assert.equal(advanced.hidden,true);
  assert.equal(first.attrs['aria-controls'],basic.id);
  assert.equal(last.id,advanced.attrs['aria-labelledby']);
  assert.equal(first.tabIndex,0);
  assert.equal(last.tabIndex,-1);
  const draft={value:'-4.5'};
  basic.append(draft);
  let prevented=0;
  const key=(button,key)=>button.onkeydown({key,preventDefault(){++prevented;}});
  key(first,'ArrowRight');
  assert.equal(focused,last);
  assert.equal(last.attrs['aria-selected'],'true');
  assert(basic.hidden && !advanced.hidden);
  assert(!tabs(node('div'),'USER2')[0].hidden);
  assert(!tabs(node('div'),'USER1')[1].hidden);
  key(last,'Home');
  key(first,'End');
  key(last,'ArrowLeft');
  key(first,'Tab');
  assert.equal(prevented,4);
  assert.equal(focused,first);
  last.onclick();
  first.onclick();
  assert.equal(basic.children[0],draft);
  assert(!basic.hidden && advanced.hidden);
  console.log('PASS: Basic/Advanced keyboard controls, per-slot state and retained drafts');
}

// Draft checks include both tabs and all rows, even after a panel closes.
{
  const ui=fs.readFileSync('web/app.js','utf8');
  const source=ui.slice(ui.indexOf('function draftValues('),ui.indexOf('function editView('));
  const fields=[{type:'number',value:'-4',validity:{}},{type:'select-one',value:'studio'},
    {type:'checkbox',checked:false}];
  let notice,approved=false,prompts=[];
  const editor={
    hidden:false,
    querySelectorAll(selector){
      assert.equal(selector,'input,select,textarea');
      return fields;
    },
    querySelector(selector){
      assert.equal(selector,'.profileTabs');
      return {before(item){notice=item;}};
    }
  };
  const {trackEditor,allowDraftReset}=Function('node','el','ticket','selected','window',
    source+'\nreturn {trackEditor,allowDraftReset};')(
    ()=>({setAttribute(){}}),id=>{assert.equal(id,'editor'); return editor;},
    true,'USER2',{confirm(message){prompts.push(message);return approved;}});
  trackEditor(editor);
  assert(notice.hidden && allowDraftReset('Refresh'));
  assert.equal(prompts.length,0);
  fields[0].value='-5';
  editor.oninput();
  assert(!notice.hidden && !allowDraftReset('Switch to USER1'));
  assert.match(prompts[0],/USER1.*USER2/);
  assert.equal(fields[0].value,'-5');
  fields[0].value='-4';
  fields[1].value='deep';
  editor.onchange();
  assert(!notice.hidden && !allowDraftReset('Refresh'));
  fields[1].value='studio';
  fields[2].checked=true;
  assert(!allowDraftReset('Disconnect'));
  fields[2].checked=false;
  fields.push({type:'number',value:'0'});
  editor.onclick();
  assert(!notice.hidden && !allowDraftReset('Back up'));
  fields.pop();
  editor.onclick();
  assert(notice.hidden && allowDraftReset('Back up'));
  fields[0].validity.badInput=true;
  assert(!allowDraftReset('Refresh'));
  approved=true;
  assert(allowDraftReset('Refresh'));
  fields[0].validity.badInput=false;
  trackEditor(editor);
  assert(notice.hidden);
  console.log('PASS: draft reset cancellation, hidden controls, invalid entry, EQ rows and revert');
}

// Every ? marker in the page has an explanation, and none is left unused.
{
  const help=Function(fs.readFileSync('web/help.js','utf8')+'\nreturn {helpTopics,helpKey};')();
  const page=fs.readFileSync('web/index.html','utf8'), app=fs.readFileSync('web/app.js','utf8');
  const marks=[...page.matchAll(/data-help="([^"]+)"/g)].map(m=>m[1]);
  assert(marks.length>=10);
  for(const m of marks) assert(help.helpTopics[m],m);
  for(const key of Object.keys(help.helpTopics)) assert(marks.includes(key) || app.includes("'"+key),key);
  assert.equal(help.helpKey('Listening mode · USER2'),'Listening mode');
  assert.equal(help.helpKey('Trim (dB)'),'Trim');
  console.log('PASS: '+marks.length+' page help markers and '+Object.keys(help.helpTopics).length+' explanations');
}
