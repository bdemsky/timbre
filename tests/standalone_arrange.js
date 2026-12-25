// SPDX-License-Identifier: Apache-2.0
'use strict';
const fs=require('node:fs'), assert=require('node:assert/strict');
const {execFileSync}=require('node:child_process');
const script=fs.readFileSync('docs/index.html','utf8').split('<script>')[1].split('</script>')[0];
const src=script.split('const el = id')[0];
const {arrangeProfiles,backupSnapshot,parseAutoEQ,listeningSet,profileBackup,startupRecord}=Function(src+
  '\nreturn {arrangeProfiles,backupSnapshot,parseAutoEQ,listeningSet,profileBackup,startupRecord}')();
async function test(dir){
  const baseText=await listeningSet(parseAutoEQ('Filter 1: ON PK Fc 700 Hz Gain -2 dB Q 2'),'USER2');
  const base=await backupSnapshot(baseText);
  const extra=structuredClone(base);
  extra.health.filter=3;
  extra.settings.brightness=12;
  extra.profiles.USER2.personal[0]=[100,10,-5];
  extra.profiles.USER2.revision=57;
  extra.profiles.USER2.profile.crossfeed=.1;
  extra.profiles.USER2.profile.spatial=true;
  const extraText=await profileBackup(extra);
  const donor=await backupSnapshot(extraText);
  const curve='Filter 1: ON PK Fc 2500 Hz Gain 3 dB Q 1';
  const choices=[{source:donor,slot:'USER2',name:'revised',eqText:curve},
    {source:base,slot:'USER1',name:'DRY'},{source:base,slot:'USER3',name:'PANO 3D'}];
  const arranged=await arrangeProfiles(base,choices,'USER3');
  const doc=await backupSnapshot(arranged);
  assert.equal(doc.profiles.USER1.revision,0);
  assert.equal(doc.profiles.USER1.profile.crossfeed,.1);
  assert.equal(doc.profiles.USER1.profile.spatial,true);
  assert.equal(doc.profiles.USER1.profile.preamp_db,-3);
  assert.equal(doc.profiles.USER1.name,'REVISED');
  assert.equal(donor.profiles.USER2.revision,57);
  assert.equal(base.settings.selected,2);
  for(const [name,content] of Object.entries({base:baseText,extra:extraText,curve}))
    fs.writeFileSync(dir+'/'+name,content);
  execFileSync('python3',['-m','host.timbre','arrange',dir+'/base',dir+'/out',
    '--copy','USER1',dir+'/extra','USER2','--copy','USER2',dir+'/base','USER1',
    '--name','USER1','revised','--eq','USER1',dir+'/curve','--start','USER3']);
  const record=execFileSync('python3',['-c',
    'from host.factory import encode,load;import sys;sys.stdout.buffer.write(encode(load(sys.argv[1])))',dir+'/out']);
  assert.deepEqual(Buffer.from(startupRecord(doc)),record);
  assert.equal(record.length,488);
  for(const change of [{name:'ß'},{name:'123456789'},{name:' '},{slot:'USER4'},{eqText:'broken'}])
    await assert.rejects(arrangeProfiles(base,[{...choices[0],...change},...choices.slice(1)],'USER1'));
  const expansive=structuredClone(choices);
  expansive[0].source.profiles.USER2.renderer.selected='expansive';
  await assert.rejects(arrangeProfiles(base,expansive,'USER1'),/Expansive/);

  class Element{
    constructor(tag,text){this.tag=tag;this.textContent=text;this.children=[];}
    append(...args){this.children.push(...args);}
    replaceChildren(){this.children=[];}
    add(option){this.append(option);}
  }
  const ui={}, el=id=>ui[id]??=new Element(id), downloads=[];
  const handlers=script.slice(script.indexOf('function setupArrangement()'),script.indexOf('\nsetupArrangement();'));
  Function('el','node','Option','downloadProfiles','friendly','preview','draftText',src+'\n'+handlers+'\nsetupArrangement();')(
    el,(...args)=>new Element(...args),class {constructor(text,value){this.value=value;}},
    t=>downloads.push(t),id=>String(id),parseAutoEQ(curve),curve);
  const file=(text,name)=>({text:async()=>text,name,size:text.length});
  let finish;
  ui.baseProfile.files=[{text:()=>new Promise(done=>{finish=done;}),size:10}];
  const stale=ui.baseProfile.onchange();
  ui.baseProfile.files=[file(baseText,'base')];
  await ui.baseProfile.onchange();
  finish(extraText); await stale;
  assert.equal(ui.arrangeStart.value,'USER2');
  assert.equal(ui.arrangeSlots.children.length,3);
  ui.extraProfiles.files=[file(extraText,'extra'),file('{}','bad')];
  await ui.extraProfiles.onchange();
  const source=i=>ui.arrangeSlots.children[i].children[1].children[0];
  assert.equal(source(0).children.length,3);
  ui.extraProfiles.files=[file(extraText,'extra')];
  await ui.extraProfiles.onchange();
  assert.equal(source(0).children.length,6);
  source(0).value='4'; source(0).onchange();
  source(1).value='0'; source(1).onchange();
  ui.arrangeSlots.children[0].children[3].children[0].value='revised';
  ui.arrangeSlots.children[0].children[4].children[0].checked=true;
  ui.arrangeStart.value='USER3';
  const obsolete=ui.arrangeSave.onclick();
  ui.arrangeStart.onchange();
  await obsolete;
  assert.equal(downloads.length,0);
  await ui.arrangeSave.onclick();
  assert.equal(downloads.length,1,ui.arrangeStatus.textContent);
  assert.deepEqual(startupRecord(await backupSnapshot(downloads[0])),startupRecord(doc));
  console.log('PASS: arranged banks, stale file and save handling, identical Python and browser startup records');
}
const dir=fs.mkdtempSync('build/arrangement-');
test(dir).catch(e=>{console.error(e);process.exitCode=1;}).finally(()=>fs.rmSync(dir,{recursive:true}));
