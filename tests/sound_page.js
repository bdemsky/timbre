// SPDX-License-Identifier: Apache-2.0
// Every change the page can send by sound: page code, tones, the DAC's own
// decoder, then the settings it reports. PATH_TO_TEST_PHONE
'use strict';
const fs=require('fs'), os=require('os'), path=require('path'), assert=require('assert');
const {spawnSync}=require('child_process'), {webcrypto}=require('crypto');
globalThis.crypto??=webcrypto;
const html=fs.readFileSync('docs/index.html','utf8');
const from=html.lastIndexOf('<script>')+8, to=html.lastIndexOf('</script>'), script=html.slice(from,to);
const app=script.indexOf('const el = id =>'), sound=script.indexOf('// Sound transport for browsers');
assert(app>0 && sound>app);
const presets=fs.readFileSync('host/scene_presets.json','utf8');
const page=Function('el','navigator','busy',script.slice(0,app)+script.slice(sound)+
  '\nfunction scenePreset(name,matched) {const raw=new Uint8Array(102);raw[6]=1;raw.set(('+presets+')[name][matched],68);return decodeEQ(raw).scene;}'+
  '\nreturn {SoundLink,phoneSound,phoneSeconds,replyState,soundRestore,soundTrims,withMatchedTrims,profileBackup,rendererNames,listeningFields,playingSlot,scenePreset};')(
  ()=>({}),{hid:{}},false);
const {SoundLink,phoneSound,phoneSeconds,replyState,rendererNames}=page;
let seed=11;
const random=()=>(seed=Math.imul(seed,1103515245)+12345>>>0)/2**32;
// Broadband noise with cymbal-like bursts at the level of ordinary music.
function mix(x,level) {
  const out=new Float32Array(x.length+4800);
  let low=0;
  for(let i=0;i<out.length;i++) {
    const white=random()*2-1;
    low+=(white-low)*.05;
    out[i]=(x[i]??0)+level*(3*low+white*.05*Math.exp(-(i%24000)/4000));
  }
  return out;
}
function dacRecord(frames,{repeats=1,level=.12}={}) {
  const x=mix(phoneSound(frames,48000,.05,repeats),level), pcm=Buffer.alloc(2*x.length);
  x.forEach((v,i)=>pcm.writeInt16LE(Math.round(Math.max(-1,Math.min(1,v))*32767),2*i));
  const run=spawnSync(process.argv[2],['record','48000'],{input:pcm,maxBuffer:1<<20});
  assert.equal(run.status,0,run.stderr.toString());
  return run.stdout;
}
const dac=(...all)=>replyState(new Uint8Array(dacRecord(...all)));
// What both the page and the DAC know.
function view(s) {
  const profiles={};
  for(const [k,p] of Object.entries(s.profiles)) {
    const {bank,selected,strength,trim_tenths,direct,early,late}=p.renderer, off=selected==='off';
    profiles[k]={name:p.name,profile:p.profile,listening:p.listening,personal:p.personal,
      renderer:off?selected:{bank,selected,strength,trim_tenths,direct,early,late}};
  }
  const {genre,filter,gain,microphone:m}=s.health;
  return {settings:s.settings,profiles,health:{genre,filter,gain,mic:[m.requested,Math.abs(m.requested_gain_db)],changed:s.health.changed}};
}
const fresh=()=>new SoundLink(); // the test program starts from the same defaults
const bands=[['LSC',105,.7,5.5],['PK',61,1.41,-2.1],['PK',200,.5,-3.2],['PK',850,2,1.3],['PK',1900,1.7,-1.4],
  ['PK',3100,2.5,2.2],['PK',5200,4,-4.6],['PK',6800,3.1,3.4],['PK',9000,1.2,1.1],['HSC',10000,.7,-3.5]].map(([kind,hz,q,db])=>({kind,hz,q,db}));
const eq={eq:true,preamp_db:-6.5,bands};
// Compare as text, one line per setting, so that a failure is readable.
const sorted=(k,v)=>v && typeof v==='object' && !Array.isArray(v)?Object.fromEntries(Object.entries(v).sort()):v;
const lines=v=>JSON.stringify(v,sorted,1).split('\n');
function same(a,b,name) {
  const x=lines(a), y=lines(b), i=x.findIndex((v,k)=>v!==y[k]);
  assert(i<0 && x.length===y.length,name+': DAC '+x.slice(i-1,i+4).join('')+' page '+y.slice(i-1,i+4).join(''));
}
let checks=0;
const cost=[];
function check(name,ops,setup=[]) {
  const link=fresh();
  let frames=[];
  if(setup.length) {const p=link.plan(setup);link.state=p.next;frames=p.frames;}
  const {next,frames:sent}=link.plan(ops);
  assert(sent.length && sent.every(f=>f.length<=32),name);
  same(view(dac([...frames,...sent])),view(next),name);
  ++checks;
  cost.push([name,phoneSeconds(sent)]);
}
const flat={direct:100,early:100,late:100};
for(let id=0;id<rendererNames.length;id++) {
  const scaled=id>=5 && id<=14;
  check('Soundstage '+rendererNames[id],[['renderer','USER'+(1+id%3),[1,id,id<2?0:scaled?20*(1+id%5):100,id,100-id,90,80]]]);
}
for(const [key,values] of Object.entries({steps:[60,120],balance:[-12,-1,12],local_keys:[1],speakers:[0],width:[0,137,200],
  crossfeed:[1,2,3],spatial:[1,2,3],bypass:[true],reference:[1,2],brightness:[0,100],class_ab:[1],dre:[0],filter:[1,2,3,4],
  gain:[1],genre:[1,2,3,4,5,6,7],mic:[false],'mic-gain':[-1.5,-24]}))
  for(const v of values) check(key+' '+v,[[key,'USER1',v]]);
check('EQ preset ends bypass',[['genre','USER1',3]],[['bypass','USER1',true]]);
check('back to low range',[['gain','USER1',0]],[['gain','USER1',1]]);
check('microphone on again',[['mic','USER1',true]],[['mic','USER1',false]]);
for(const k of ['USER1','USER2','USER3']) {
  check('Load '+k,[['select',k,null]],[['genre','USER1',3]]);
  check('Load drops changes '+k,[['select',k,null]],[['eq','USER1',eq],['listen','USER1',{mode:5,strength:60,trim_tenths:0,eq:80,depth:0,room:0}]]);
  check('Save as '+k,[['save',k,null]],[['name',k,'KEEP'],['select','USER2',null],['renderer','USER2',[1,9,60,5,100,90,80]],['eq','USER2',eq]]);
  check('Save as '+k+' and load',[['save',k,null],['eq',k,{...eq,eq:false}],['select','USER1',null],['select','USER3',null]],[['personal','USER1',[[80,7,60],[0,0,0],[0,0,0],[1000,10,-5],[0,0,0],[0,0,0]]]]);
  check('EQ, 10 bands, '+k,[['eq',k,eq]]);
  check('EQ off '+k,[['eq',k,{...eq,eq:false}]],[['eq',k,eq]]);
  check('Reset EQ '+k,[['eq',k,{eq:false,preamp_db:0,bands:[]}]],[['eq',k,eq]]);
  check('Name '+k,[['name',k,'LATE 9']]);
  check('Personal EQ '+k,[['personal',k,[[80,7,60],[0,0,0],[20000,200,-120],[1000,10,-5],[0,0,0],[0,0,0]]]]);
}
for(let mode=0;mode<=14;mode++) check('Listening mode '+mode,[['listen','USER2',
  {mode,strength:mode<2?0:mode>=12?100:60,trim_tenths:mode,eq:80,depth:20,room:40}]]);
const scenes=JSON.parse(fs.readFileSync('host/scene_presets.json'));
for(const name of Object.keys(scenes)) for(const matched of [0,1]) {
  const scene=page.scenePreset(name,matched);
  if(scene) check('Scene '+name+' '+matched,[['profile','USER2',{eq:false,spatial:false,preamp_db:0,crossfeed:0,bands:[],scene}]]);
}
const custom={...page.scenePreset(Object.keys(scenes).at(-1),0),correction_half_db:[-24,3,24],target_half_db:[5,-6,7]};
check('Custom scene keeps the EQ',[['profile','USER1',{...eq,spatial:false,crossfeed:0,scene:custom}]],[['eq','USER1',eq]]);
check('Clear scene',[['profile','USER1',{...eq,spatial:false,crossfeed:0,scene:null}]],[['profile','USER1',{...eq,spatial:true,crossfeed:.1,scene:custom}]]);
check('Several at once',[['autoeq','USER3','Preamp: -4 dB\nFilter 1: ON PK Fc 1000 Hz Gain 3 dB Q 1'],['name','USER3','NEW'],['select','USER3',null]]);
check('Reset',[['reset','USER1',null]],[['eq','USER2',eq],['name','USER1','X'],['width','USER1',30],['filter','USER1',3],['select','USER3',null]]);

// Values that the DAC would refuse never leave the page.
for(const [cmd,value] of [['width',201],['balance',13],['steps',61],['filter',5],['gain',2],['genre',8],['brightness',101],['dre',2],
  ['renderer',[1,11,50,0,100,100,100]],['renderer',[1,3,100,121,100,100,100]],['renderer',[1,42,100,0,100,100,100]],
  ['name','low'],['name',''],['name','NINELONGX'],['personal',[[10,10,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0],[0,0,0]]],
  ['eq',{...eq,preamp_db:-1}],['mic-gain',-1],['loss',10],['mute',1],['journal',0]])
  assert.throws(()=>fresh().plan([[cmd,'USER1',value]]),undefined,cmd+' '+JSON.stringify(value));

// Lost messages. Whatever arrives, a profile is the old or a new one, never a mixture.
for(let i=0;i<120;i++) {
  const link=fresh(), a=link.plan([['profile','USER1',{...eq,spatial:false,crossfeed:0,scene:custom}]]);
  link.state=a.next;
  const b=link.plan([['profile','USER1',{eq:true,preamp_db:-3,bands:bands.map(x=>({...x,hz:x.hz+1,db:-1})),spatial:true,crossfeed:.2,scene:page.scenePreset(Object.keys(scenes)[1],0)}]]);
  const got=dac([...a.frames,...b.frames,...a.frames,...b.frames].filter(()=>random()<.6)).profiles.USER1.profile;
  const parts=p=>[{eq:p.eq,preamp_db:p.preamp_db,bands:p.bands},{spatial:p.spatial,crossfeed:p.crossfeed},{scene:p.scene}];
  const old=parts(fresh().state.profiles.USER1.profile), one=parts(a.next.profiles.USER1.profile), two=parts(b.next.profiles.USER1.profile);
  parts(got).forEach((p,k)=>assert([old,one,two].some(s=>{try{assert.deepEqual(p,s[k]);return true;}catch{return false;}}),'mixed transfer '+i));
}
async function backups() {
  // A backup built from an answer, loaded into a DAC with other settings.
  const link=fresh();
  link.state=link.plan([['profile','USER1',{...eq,spatial:true,crossfeed:.1,scene:custom}],['eq','USER2',{...eq,eq:false}],['name','USER3','NIGHT'],
    ['renderer','USER3',[1,38,100,30,100,100,100]],['personal','USER3',[[80,7,60],[0,0,0],[0,0,0],[1000,10,-5],[0,0,0],[0,0,0]]],
    ['listen','USER2',{mode:5,strength:60,trim_tenths:9,eq:80,depth:20,room:0}],['select','USER2',null],['balance','USER1',-3],['bypass','USER1',true],['filter','USER1',2]]).next;
  const text=await page.profileBackup(dac(link.plan([['reset','USER1',null]]).frames.concat(planned(link.state))));
  const other=fresh(), start=other.plan([['eq','USER3',eq],['width','USER1',50],['class_ab','USER1',1],['genre','USER1',2]]);
  other.state=start.next;
  const blind=other.plan(await page.soundRestore(text,other.state));
  same(view(dac([...start.frames,...blind.frames])).profiles,view(link.state).profiles,'restore');
  same(view(dac([...start.frames,...blind.frames],{repeats:2})),view(blind.next),'restore twice');
  other.state.discovery.read='now';
  const known=other.plan(await page.soundRestore(text,other.state));
  same(view(dac([...start.frames,...known.frames])),view(blind.next),'restore differences');
  assert(known.frames.length<=blind.frames.length);
  link.state.discovery.read='now';
  assert.equal(link.plan(await page.soundRestore(text,link.state)).frames.length,0);
  cost.push(['Restore, everything',phoneSeconds(blind.frames)],['Restore after Read',phoneSeconds(known.frames)]);
  // Level matching sends only the trims.
  const before=link.state, plan=[0,20,40], ops=page.soundTrims(before,page.withMatchedTrims(before,plan));
  assert.deepEqual(ops.map(o=>[o[0],o[1]]),[['listen','USER2'],['renderer','USER3']]);
  function planned(state) {
    const l=fresh();
    return l.plan(Object.entries(state.profiles).flatMap(([k,p])=>[['profile',k,p.profile,true],['name',k,p.name],['personal',k,p.personal],
      ['listen',k,p.listening],['renderer',k,p.renderer.selected==='off'?[1,0,0,0,100,100,100]:[1,rendererNames.indexOf(p.renderer.selected),p.renderer.strength,p.renderer.trim_tenths,100,100,100]]])
      .concat([['select','USER'+state.settings.selected,null],['balance','USER1',state.settings.balance-12],['bypass','USER1',state.settings.bypass],['filter','USER1',state.health.filter]])).frames;
  }
}
// Older firmware reports no features. The page falls back to its commands.
{
  const link=fresh();
  link.state.discovery.features=0;
  assert(link.old);
  assert.deepEqual(link.plan([['renderer','USER2',[1,3,100,0,100,100,100]]]).frames,[[0xa1,3,2,1]]);
  assert.throws(()=>link.plan([['renderer','USER2',[1,5,100,0,100,100,100]]]),/newer/);
}
for(const f of [[[1,2,3]],[Array(32).fill(1),[4]]]) assert(Math.abs(phoneSound(f,48000).length/48000-phoneSeconds(f))<.001);
// The real page in Chrome, without WebHID and with a silent stand-in for
// audio. Presses the buttons and hands back what they would play.
function browser() {
  const chrome=process.env.CHROME || ['/Applications/Google Chrome.app/Contents/MacOS/Google Chrome','/usr/bin/google-chrome','/usr/bin/chromium'].find(fs.existsSync);
  if(!chrome) return console.log('SKIP: no Chrome for the page check. Set CHROME.');
  const dir=fs.mkdtempSync(path.join(os.tmpdir(),'timbre-page-'));
  try {
    const record=dacRecord(fresh().plan([['balance','USER1',5],['select','USER2',null]]).frames);
    const driver=fs.readFileSync(path.join(__dirname,'sound_page_driver.js'),'utf8').replace('__RECORD__',record.toString('base64')).split('// --- after the page ---');
    const copy=html.slice(0,from-8).replace(/<meta http-equiv="Content-Security-Policy"[^>]*>/,'')+'<script>'+driver[0]+'</script><script>'+
      script+'</script><script>'+driver[1]+'</script>'+html.slice(to+9);
    fs.writeFileSync(path.join(dir,'page.html'),copy);
    const run=spawnSync(chrome,['--headless=new','--disable-gpu','--mute-audio','--no-first-run','--user-data-dir='+path.join(dir,'profile'),
      '--virtual-time-budget=600000','--dump-dom','file://'+path.join(dir,'page.html')],{maxBuffer:1<<28,timeout:120000});
    const text=run.stdout.toString(), at=text.indexOf('<pre id="driven">');
    assert(at>0,'The page did not finish. '+run.stderr.toString().slice(-500));
    const steps=JSON.parse(text.slice(at+17,text.indexOf('</pre>',at)).replace(/&lt;/g,'<').replace(/&gt;/g,'>').replace(/&amp;/g,'&'));
    if(steps.error) throw Error('In the page: '+steps.error);
    for(const s of steps.sent) {
      const got=view(dac(s.frames)), want=view(s.state);
      if(!s.plain) got.health.changed=want.health.changed;
      same(got,want,s.name);
      assert(s.contexts===1 && s.asked===(/^(Reset|Restore)/.test(s.name)?1:0),s.name+' with several audio contexts or a question');
    }
    console.log('PASS: '+steps.sent.length+' buttons of the page in Chrome, each confirmed by the DAC code, '+steps.checked+' other page checks');
  } finally { fs.rmSync(dir,{recursive:true,force:true}); }
}
backups().then(()=>{
  console.log('PASS: '+checks+' changes from page code to DAC settings under music, refused values, lost messages, backup and restore');
  if(process.argv[3]==='--cost') for(const [name,s] of cost) console.log(name.padEnd(36),s.toFixed(1)+' s');
  browser();
}).catch(e=>{console.error(e);process.exitCode=1;});
