// SPDX-License-Identifier: Apache-2.0
// The real control page in Chrome with a simulated USB connection. No device
// access: WebHID is a stand-in that never offers a device.
'use strict';
const fs=require('fs'), os=require('os'), path=require('path');
const {spawnSync}=require('child_process');
const html=fs.readFileSync('docs/index.html','utf8');
const from=html.lastIndexOf('<script>')+8, to=html.lastIndexOf('</script>');
const chrome=process.env.CHROME || ['/Applications/Google Chrome.app/Contents/MacOS/Google Chrome','/usr/bin/google-chrome','/usr/bin/chromium'].find(fs.existsSync);
if(!chrome) { console.log('SKIP: no Chrome for the USB page. Set CHROME.'); process.exit(); }
function before() {
  window.hidEvents={};
  Object.defineProperty(Navigator.prototype,'hid',{value:{getDevices:async()=>[],requestDevice:async()=>[],
    addEventListener:(name,f)=>{hidEvents[name]=f;}}});
  window.asked=[];
  window.confirm=text=>{asked.push(text);return true;};
}
async function drive() {
  const result={checked:0};
  const ok=(v,why)=>{if(!v) throw Error(why+' | '+el('state').textContent+' | '+el('notice').textContent);++result.checked;};
  const pause=ms=>new Promise(r=>setTimeout(r,ms));
  const until=async(test,why)=>{for(let t=0;!test();t+=20) {if(t>60000) throw Error(why);await pause(20);}};
  // The same settings model as the sound transport, answered like USB.
  class FakeLink extends SoundLink {
    constructor() {
      super();
      this.sound=false;this.caps=88;this.uac=2;this.edits=[];this.delay=20;
      this.device={productName:'SNOWSKY MELODY'};
      Object.assign(this.state.discovery,{capabilities:88,sound:false});
      this.state.health.host_loss=80;
    }
    async close() {this.closed=true;}
    async wait() {await pause(this.delay);if(this.closed) throw Error('Disconnected');}
    async snapshot() {await this.wait();return structuredClone(this.state);}
    async edit(_,command,slot,value) {
      this.edits.push([command,slot,value]);
      await this.wait();
      if(this.refuse) throw Error('Refused');
      if(command==='loss') this.state.health.host_loss=value;
      else this.state=this.plan([[command,slot,value]]).next;
      return this.snapshot();
    }
    async glance() {
      const {health:h,settings:s,profiles}=this.state, p=profiles[playingSlot(this.state)];
      return {selected:s.selected,revision:p.revision,rate:h.rate,host_loss:h.host_loss,host_muted:h.host_muted,genre:h.genre,
        bypass:s.bypass,soundstage:p.renderer.selected,changed:h.changed};
    }
    async watchControls() {
      ++this.polls;
      await this.wait();
      const {health:h,settings:s}=this.state;
      return {...h,selected:s.selected,mode:0,renderer:0,bypass:false,peaks_dbfs:[null,null],running:false,active_slot:0};
    }
  }
  const attach=async(change=()=>{})=>{
    if(connection) await detach();
    issue('');asked.length=0;
    const link=connection=new FakeLink();
    link.polls=0;
    change(link.state);
    link.state.saved=profileCopy(link.state);
    show(await link.snapshot());
    el('refresh').hidden=false;
    return link;
  };
  const peak=db=>({kind:'PK',hz:1000,q:1,db});
  const button=(name,within=document)=>[...within.querySelectorAll('button')].find(b=>b.textContent===name && !b.closest('[hidden]'));
  const line=name=>document.querySelector('.choice[aria-label="'+name+'"]') ?? [...document.querySelectorAll('.choice')].find(n=>n.firstChild.textContent.startsWith(name));
  const mode=id=>el('soundstage').querySelector('[data-mode="'+id+'"]');
  const profile=(n,name)=>button(name,el('slots').children[n-1]);
  const quiet=()=>until(()=>!busy && !queue.size && !eqTimer,'hangs');
  const lit=within=>[...within.querySelectorAll('[aria-pressed=true]')].map(b=>b.textContent).join();
  const unplug=()=>hidEvents.disconnect({device:connection.device});
  const steps=__STEPS__;
  const failed=[];
  for(const [name,step] of Object.entries(steps)) try {await step();} catch(e) {failed.push(name+': '+e.message+(e instanceof TypeError?e.stack:''));}
  if(failed.length) result.error=failed.join('\n');
  const out=document.createElement('pre');
  out.id='driven';out.textContent=JSON.stringify(result);document.body.append(out);
}
const steps=`{
  async 'a click takes effect without questions'() {
    const link=await attach();
    ok(lit(el('soundstage').querySelector('.stages'))==='Off' && profile(1,'Load').disabled && profile(1,'Save').disabled,'at first');
    mode(3).click();
    ok(lit(el('soundstage').querySelector('.stages'))==='Normal · 30°','colored at once');
    await quiet();
    ok(!asked.length && link.edits.length===1 && link.edits[0].join()==='renderer,USER1,1,3,100,2,100,100,100','sent '+JSON.stringify(link.edits));
    ok(el('slots').textContent.includes('Playing · changed') && !profile(1,'Load').disabled && !profile(1,'Save').disabled,'shown as changed');
    profile(1,'Load').click();await quiet();
    ok(link.state.profiles.USER1.renderer.selected==='off' && lit(el('soundstage').querySelector('.stages'))==='Off' && !el('slots').textContent.includes('changed'),'load brings the saved version back');
  },
  async 'save into another profile and load'() {
    const link=await attach(s=>{s.profiles.USER3.name='PARTY';});
    mode(11).click();await quiet();
    profile(3,'Save').click();await quiet();
    ok(link.state.settings.selected===3 && link.state.profiles.USER3.name==='PARTY' && link.state.profiles.USER3.renderer.selected==='panorama3d' &&
      link.state.profiles.USER1.renderer.selected==='off','saved '+JSON.stringify(link.edits));
    ok(el('transport').textContent.includes('PARTY') && el('slots').children[2].classList.contains('playing'),'plays the saved profile');
    profile(1,'Load').click();await quiet();
    ok(link.state.settings.selected===1 && lit(el('soundstage').querySelector('.stages'))==='Off' && !asked.length,'load');
  },
  async 'only the newest choice waits'() {
    const link=await attach();
    link.delay=200;
    mode(3).click();await pause(50);
    for(const id of [5,7,10]) mode(id).click();
    ok(lit(el('soundstage').querySelector('.stages'))==='XL','newest colored');
    await quiet();
    ok(link.edits.map(e=>e[2][1]).join()==='3,10','sent '+JSON.stringify(link.edits));
  },
  async 'a soundstage replaces older effects'() {
    const link=await attach(s=>{Object.assign(s.settings,{speakers:0,width:140});s.profiles.USER1.listening={mode:7,strength:80,trim_tenths:10,eq:60,depth:20,room:40};});
    ok(el('soundstage').textContent.includes('older listening mode') && !lit(el('soundstage').querySelector('.stages')),'older effect named');
    mode(3).click();await quiet();
    const {settings:s,profiles}=link.state, l=profiles.USER1.listening;
    ok(s.speakers===1 && s.width===100 && l.mode===0 && l.eq===60 && !l.room,'cleared '+JSON.stringify([s,l]));
    ok(!el('soundstage').textContent.includes('older'),'no longer named');
    button('Use full strength').click();await quiet();
    ok(link.state.profiles.USER1.listening.eq===100,'EQ strength');
  },
  async 'the equalizer sends when it stops moving'() {
    const link=await attach();
    link.delay=100;
    const gain=bandList.children[0].querySelectorAll('input')[1];
    for(const db of [-1,-2,-3]) {gain.value=db;gain.oninput();await pause(50);}
    ok(!link.edits.length,'sent too early');
    await quiet();
    const p=link.state.profiles.USER1.profile;
    ok(link.edits.length===1 && p.eq && p.bands[0].db===-3 && lit(line('EQ')).startsWith('On'),'sent '+JSON.stringify(link.edits));
    button('Off',line('EQ')).click();await quiet();
    ok(!link.state.profiles.USER1.profile.eq && link.state.profiles.USER1.profile.bands.length===1 && bandList.children.length===1,'off keeps the bands');
    button('On',line('EQ')).click();await quiet();
    ok(link.state.profiles.USER1.profile.eq,'on again');
    gain.value=99;gain.oninput();await pause(600);
    ok(link.edits.length===3 && el('eqStatus').className==='error','an invalid value stays here');
  },
  async 'dragging a point sends on release'() {
    const link=await attach(s=>Object.assign(s.profiles.USER1.profile,{eq:true,preamp_db:-6,bands:[peak(3)]}));
    const svg=el('eqPlot').querySelector('svg'), point=svg.querySelector('[data-band]'), box=point.getBoundingClientRect();
    svg.setPointerCapture=()=>{};
    const at=(type,dy)=>(type==='pointerdown'?point:svg).dispatchEvent(new PointerEvent(type,{bubbles:true,pointerId:5,clientX:box.x+box.width/2,clientY:box.y+box.height/2+dy}));
    at('pointerdown',0);at('pointermove',20);await pause(600);
    ok(!link.edits.length && preview.bands[0].db<3,'sent while dragging');
    at('pointerup',20);await quiet();
    ok(link.edits.length===1 && link.state.profiles.USER1.profile.bands[0].db===preview.bands[0].db,'after release '+JSON.stringify(link.edits));
  },
  async 'the equalizer designer'() {
    const link=await attach(), row=()=>[...bandList.children[0].querySelectorAll('input')], put=(f,v)=>{f.value=String(v);f.oninput();};
    const [hz,gain,q,slide]=row();
    button('High',bandList.children[0]).click();put(hz,6250);put(q,.707);put(slide,6);
    ok(preview.bands[0].kind==='HSC' && preview.bands[0].db===6 && preview.preamp_db===-6 && autoEQText(preview)==='Preamp: -6 dB\\nFilter 1: ON HSC Fc 6250 Hz Gain 6 dB Q 0.707\\n','draft '+JSON.stringify([draftText,preview,hz.value,gain.value,q.value,slide.value,el('eqStatus').textContent]));
    put(gain,-3);ok(preview.preamp_db===0,'no headroom needed');
    await quiet();
    ok(link.state.profiles.USER1.profile.bands[0].hz===6250,'sent');
    const sent=link.edits.length;
    for(const [field,bad] of [[hz,20.5],[q,0],[gain,''],[gain,18.01]]) {
      const old=field.value;
      put(field,bad);
      ok(!preview && el('eqExport').disabled && el('setSave').disabled,'accepts '+bad);
      put(field,old);
    }
    await quiet();
    ok(link.edits.length===sent,'sent without a change');
    el('eqImportOpen').click();el('eqText').value='bad';el('eqText').oninput();
    ok(el('eqUse').disabled && el('eqImportStatus').className==='error','bad import');
    el('eqExample').click();ok(!el('eqUse').disabled && preview.bands.length===1,'kept until used');
    el('eqUse').click();await quiet();
    ok(!el('eqImport').open && link.state.profiles.USER1.profile.bands.length===5 && !asked.length,'import plays');
    el('eqFlat').click();await quiet();
    ok(!link.state.profiles.USER1.profile.bands.some(b=>b.db),'flat');
    for(let i=0;i<11;i++) el('eqAdd').click();
    ok(bandList.children.length===10 && el('eqAdd').disabled,'ten bands');
  },
  async 'presets play on top of the own EQ'() {
    const link=await attach(s=>Object.assign(s.profiles.USER1.profile,{eq:true,preamp_db:-3,bands:[peak(3)]}));
    const own=JSON.stringify(link.state.profiles.USER1.profile), line1=()=>el('eqPlot').querySelector('path').getAttribute('d'), before=line1();
    button('Rock').click();await quiet();
    ok(link.state.health.genre===3 && JSON.stringify(link.state.profiles.USER1.profile)===own && line1()!==before &&
      el('eqLegend').textContent.includes('with Rock') && !el('eqDesigner').classList.contains('unused'),'preset');
    const gain=bandList.children[0].querySelectorAll('input')[1];
    gain.value=2;gain.oninput();await quiet();
    ok(link.state.health.genre===3 && link.state.profiles.USER1.profile.bands[0].db===2,'editing keeps the preset');
    button('Off',line('EQ')).click();await quiet();
    ok(link.state.health.genre===3 && !link.state.profiles.USER1.profile.eq && line1()!==before,'preset alone');
    profile(1,'Load').click();await quiet();
    ok(!link.state.health.genre && line1()===before,'load turns it off');
    await attach(s=>{Object.assign(s.profiles.USER1.profile,{eq:true,preamp_db:-6,bands:Array(8).fill(peak(1))});s.health.rate=384000;s.health.genre=3;});
    ok(el('eqSwitch').textContent.includes('Not playing') && heard(current).bands.length===8,'no time at 384 kHz');
    const old=await attach(s=>{Object.assign(s.profiles.USER1.profile,{eq:true,preamp_db:-3,bands:[peak(3)]});s.discovery.features=1;s.health.changed=null;s.health.genre=3;});
    ok(el('eqSwitch').textContent.includes('instead of the equalizer') && el('eqDesigner').classList.contains('unused'),'older firmware');
    bandList.children[0].querySelectorAll('input')[1].value=1;bandList.children[0].querySelectorAll('input')[1].oninput();await quiet();
    ok(!old.state.health.genre,'older firmware returns to the own EQ');
  },
  async 'the DAC keeps the loudness'() {
    const link=await attach(s=>{Object.assign(s.profiles.USER1.profile,{eq:true,preamp_db:-20,bands:[peak(-1)]});s.discovery.timbre='0.3.0';
      Object.assign(s.health,{host_loss:14,host_muted:false,volume_top_db:8});});
    ok(el('transport').textContent.includes('at maximum for this EQ') && !el('eqStatus').textContent.includes('preamp'),'limit '+el('transport').textContent);
    button('Off',line('EQ')).click();await quiet();
    ok(link.edits.length===1 && link.edits[0][0]==='eq','no volume change '+JSON.stringify(link.edits));
    await attach(s=>{s.discovery.timbre='0.3.0';Object.assign(s.health,{host_loss:18,host_muted:false,volume_top_db:8});});
    ok(!el('transport').textContent.includes('at maximum'),'below the limit');
  },
  async 'older firmware: the volume drops before something much louder'() {
    const link=await attach(s=>{Object.assign(s.profiles.USER1.profile,{eq:true,preamp_db:-20,bands:[peak(-1)]});s.discovery.timbre='0.2.2';});
    button('Off',line('EQ')).click();await quiet();
    ok(link.edits[0][0]==='loss' && link.edits[0][2]===120 && link.edits[1][0]==='eq' && el('result').textContent.includes('Volume lowered'),'order '+JSON.stringify(link.edits));
    ok(!asked.length,'asked');
  },
  async 'a profile chosen on the DAC'() {
    const link=await attach(s=>{s.profiles.USER2.name='NIGHT';s.profiles.USER2.renderer={...s.profiles.USER2.renderer,selected:'studio',strength:60};});
    link.state=link.plan([['select','USER2',null]]).next;
    await until(()=>current.settings.selected===2,'not noticed');
    ok(el('transport').textContent.includes('NIGHT') && lit(el('soundstage')).includes('Studio,60%'),'shown '+lit(el('soundstage')));
    link.state=link.plan([['select','USER1',null]]).next;
    mode(3).click();await quiet();
    ok(!link.edits.length && link.state.profiles.USER1.renderer.selected==='off' && el('result').textContent.includes('USER1 plays now'),'a change for the other profile is dropped');
  },
  async 'older firmware has no Save'() {
    const link=await attach(s=>{s.discovery.features=1;s.health.changed=null;});
    ok(!profile(1,'Save') && !el('oldFirmware').hidden && mode(14).hidden && el('version').textContent==='Older Timbre firmware','controls');
    mode(3).click();await quiet();
    ok(link.edits.length===1 && !el('slots').textContent.includes('changed'),'edit');
  },
  async 'a refused change shows what the DAC uses'() {
    const link=await attach();
    link.refuse=true;
    mode(3).click();await quiet();
    ok(el('notice').textContent==='Refused' && lit(el('soundstage').querySelector('.stages'))==='Off','state');
    mode(1).click();
  },
  async 'every setting is a button or a slider'() {
    const link=await attach();
    for(const [name,choice,test] of [['Output range','High',s=>s.health.gain===1],['DAC filter','SLOW-LL',s=>s.health.filter===2],
      ['Supply','Class AB',s=>s.settings.class_ab===1],['DRE','Off',s=>s.settings.dre===0],['Playback indicator','Bright',s=>s.settings.brightness===100],
      ['Volume keys','The DAC',s=>s.settings.local_keys===1],['Volume steps','60',s=>s.settings.steps===60]]) {
      button(choice,line(name)).click();await quiet();
      ok(test(link.state) && lit(line(name))===choice,name);
    }
    for(const [name,value,test] of [['Balance',-2.5,s=>s.settings.balance===7],['Microphone gain',-6,s=>s.health.microphone.requested_gain_db===-6]]) {
      const f=line(name).querySelector('input');
      f.value=value;f.oninput();f.onchange();await quiet();
      ok(test(link.state),name);
    }
    ok(!document.querySelector('#profiles select,#autoeq select,#stage select,#output select,#device select') && !asked.length,'a pulldown is left');
  },
  async 'rename'() {
    const link=await attach(), field=el('slots').children[0].querySelector('input');
    field.value='late 9';field.onchange();await quiet();
    ok(link.state.profiles.USER1.name==='LATE 9' && el('transport').textContent.includes('LATE 9'),'name');
    field.value='é';field.onchange();
    ok(!field.validity.valid && link.edits.length===1,'refused');
  },
  async 'an edit waits for a meter reading'() {
    const link=await attach();
    link.delay=200;
    el('watch').click();
    await until(()=>link.polls,'no polling');
    mode(3).click();
    await quiet();
    ok(link.edits.length===1 && monitorTimer,'the edit was dropped');
    el('watch').click();
  },
  async 'requests to the DAC never overlap'() {
    const link=Object.create(TimbreLink.prototype), order=[];
    let open=false;
    link.ask=async op=>{
      ok(!open,'overlap');
      open=true;order.push(op);await pause(10);open=false;
      if(op===6) throw Error('stop here');
      const a=new Uint8Array(64);
      a.set([0,1,0,88],17);
      return a;
    };
    const watching=[link.watchControls(true),link.watchControls(true)].map(p=>p.catch(e=>e.message));
    await pause(1);
    await link.begin();
    ok((await Promise.all(watching)).join()==='stop here,stop here' && order.length===5,'order '+order);
  },
  async 'a DAC with the original firmware is sent to the installer'() {
    if(connection) await detach();
    const hid=Object.getPrototypeOf(navigator).hid, ask=hid.requestDevice;
    let filters;
    hid.requestDevice=async o=>{filters=o.filters;
      return [{vendorId:0x2972,productId:0x0126,collections:[{usagePage:12,usage:1,inputReports:[],outputReports:[{reportId:0x4b,items:[]}]}]}];};
    el('connect').click();
    await until(()=>!el('notice').hidden,'no notice');
    ok(filters.length===2 && filters.every(f=>f.usagePage===undefined),'hidden from the list');
    ok(el('notice').querySelector('a')?.getAttribute('href')==='flash.html' && !connection,'link');
    hid.requestDevice=async()=>[];
    el('connect').click();
    await until(()=>el('notice').textContent.includes('Select one'),'nothing chosen');
    hid.requestDevice=ask;issue('');
  },
  async 'the digital output is off until asked for'() {
    const link=await attach(), usb=Object.create(TimbreLink.prototype), sent=[];
    let on=0, streaming=0;
    usb.uac=2;usb.token=new Uint8Array(8);
    usb.begin=async()=>{usb.caps=88;usb.seq=0;usb.token=crypto.getRandomValues(new Uint8Array(8));};
    usb.ask=async(op,slot,revision,page,payload)=>{
      const action=payload[12], a=new Uint8Array(64);
      ok(op===29 && payload.length===13,'request');
      sent.push(action);
      if(action) on=action-1;
      a.set([1,on,0,0,1,streaming],26);
      if(streaming) view(a).setUint32(32,48000,true);
      return a;
    };
    link.changeSpdif=enable=>usb.changeSpdif(enable);
    const output=name=>button(name,line('Digital output'));
    ok(line('Digital output').textContent.includes('Untested') && !sent.length,'label');
    output('On').click();
    await until(()=>!busy && sent.length,'nothing sent');
    ok(lit(line('Digital output'))==='On' && on===1 && sent.join()==='0,2,0' && asked.length===1 && asked[0].includes('untested'),'on '+sent);
    streaming=1;output('Off').click();
    await until(()=>!busy && sent.length>3,'no check');
    ok(on===1 && document.body.textContent.includes('Stop playback before changing the digital output.'),'refused');
    streaming=0;output('Off').click();
    await until(()=>!busy && !on,'still on');
  },
  async 'unplugged while a change is sent'() {
    const link=await attach();
    link.delay=500;
    mode(3).click();
    await pause(100);
    unplug();
    await until(()=>!busy,'hangs');
    ok(el('state').textContent==='No device connected' && !el('notice').hidden,'state after unplugging');
    ok(!queue.size && !el('welcome').hidden && !el('connect').disabled && el('live').hidden,'after unplugging');
  },
  async 'a refresh keeps the focus'() {
    const link=await attach();
    link.delay=200;
    el('refresh').focus();el('refresh').click();
    await until(()=>busy,'no refresh');
    await until(()=>!busy,'hangs');
    ok(document.activeElement===el('refresh'),'focus after a refresh');
  },
  async 'a profile with its EQ off'() {
    await attach(s=>{
      Object.assign(s.profiles.USER1.profile,{eq:true,preamp_db:0,bands:Array(10).fill(peak(-1))});
      Object.assign(s.profiles.USER2.profile,{eq:false,bands:[peak(-1)]});});
    ok(el('eqAdd').disabled,'ten bands');
    profile(2,'Load').click();await quiet();
    ok(bandList.children.length===1 && !el('eqAdd').disabled && lit(line('EQ')).startsWith('Off') && el('eqDesigner').classList.contains('unused'),'bands '+el('eqCount').textContent);
  },
  async 'every control has a name'() {
    await attach();
    for(const d of document.querySelectorAll('details')) d.open=true;
    const bare=[...document.querySelectorAll('input:not([type=hidden]),select,textarea,button')].filter(n=>!n.hidden && 
      !(n.labels?.length || n.getAttribute('aria-label') || n.textContent.trim()));
    ok(!bare.length,bare.map(n=>n.outerHTML.slice(0,90)).join(' '));
  },
  async 'unplugged while a backup is restored'() {
    const link=await attach();
    link.checkIdle=async()=>link.wait();
    link.delay=300;
    const text=await profileBackup(link.state);
    restoreText=text;
    el('restore').onclick();
    await pause(100);
    unplug();
    await until(()=>!busy,'hangs');
    ok(el('state').textContent==='No device connected' && el('notice').textContent.includes('Reconnect') && !el('connectNow').disabled,'after unplugging');
    await attach();
    ok(!el('live').hidden && !el('live').inert && mode(3),'after connecting again');
  },
  async 'dialogs and sound mode fit'() {
    await attach();
    const fits=(n,why)=>ok(n.scrollWidth<=n.clientWidth && document.documentElement.scrollWidth<=innerWidth,why+' '+n.scrollWidth+' > '+n.clientWidth);
    el('eqImportOpen').focus();el('eqImportOpen').click();
    el('targetPanel').open=true;
    fits(el('eqImport'),'import');
    el('eqText').value='x'.repeat(300);el('eqText').oninput();
    ok(el('eqUse').disabled && el('eqImportStatus').textContent,'import error');
    fits(el('eqImport'),'import error');
    el('eqCancel').click();
    ok(document.activeElement===el('eqImportOpen'),'focus after the dialog');
    const base=await profileBackup(soundDefaults()), files=new DataTransfer();
    files.items.add(new File([base],'a-very-long-name-for-a-backup-file-from-some-headphones.json'));
    el('arrange').querySelector('details').open=true;
    el('baseProfile').files=files.files;el('baseProfile').onchange();
    await until(()=>!el('arrangeBoard').hidden,'no board '+el('arrangeStatus').textContent);
    fits(document.documentElement,'arrange');
    await detach();
    fits(document.documentElement,'welcome');
    await useSound();
    for(const d of document.querySelectorAll('details')) d.open=true;
    await pause(100);
    fits(document.documentElement,'sound');
    for(const d of document.querySelectorAll('details')) d.open=false;
    await detach();
    ok(!el('watch').disabled && !el('stack').disabled && !el('connect').disabled,'USB controls after sound');
  },
  async 'closing the page during a change'() {
    const asks=()=>!window.dispatchEvent(new Event('beforeunload',{cancelable:true}));
    await attach();
    ok(!asks(),'asked without a change');
    mode(3).click();
    ok(asks(),'closed without asking');
    await quiet();
    ok(!asks(),'asked afterwards');
  },
  async 'no sideways scrolling'() {
    await attach(s=>Object.assign(s.profiles.USER1.profile,{eq:true,preamp_db:-3,bands:Array.from({length:10},(_,i)=>({kind:'PK',hz:1000+i,q:1.234,db:-1.25}))}));
    document.body.classList.add('showTech');
    for(const d of document.querySelectorAll('details')) d.open=true;
    await pause(200);
    const wide=[...document.querySelectorAll('main *')].filter(n=>n.getBoundingClientRect().right>innerWidth+1 && !n.closest('pre,#bankDifferences,svg'));
    ok(document.documentElement.scrollWidth<=innerWidth,innerWidth+' < '+document.documentElement.scrollWidth+' '+wide.slice(0,5).map(n=>n.outerHTML.slice(0,120)).join(' '));
    for(const d of document.querySelectorAll('details')) d.open=false;
    document.body.classList.remove('showTech');
  },
}`;
const dir=fs.mkdtempSync(path.join(os.tmpdir(),'timbre-usb-'));
try {
  fs.writeFileSync(path.join(dir,'page.html'),html.slice(0,from-8).replace(/<meta http-equiv="Content-Security-Policy"[^>]*>/,'')+
    '<script>('+before+')();</script><script>'+html.slice(from,to)+'</script><script>('+drive.toString().replace('__STEPS__',()=>steps)+')();</script>'+html.slice(to+9));
  // An iPhone SE is 375 px wide, narrower than a browser window can be.
  fs.writeFileSync(path.join(dir,'phone.html'),'<!doctype html><iframe id="f" src="page.html" style="width:375px;height:800px;border:0"></iframe><script>'+
    'addEventListener("message",e=>{const p=document.createElement("pre");p.id="driven";p.textContent=e.data;document.body.append(p);});</script>');
  const page=path.join(dir,'page.html');
  fs.writeFileSync(page,fs.readFileSync(page,'utf8').replace("document.body.append(out);","document.body.append(out);parent.postMessage(out.textContent,'*');"));
  const run=spawnSync(chrome,['--headless=new','--disable-gpu','--mute-audio','--no-first-run','--user-data-dir='+path.join(dir,'profile'),
    '--virtual-time-budget=600000','--dump-dom','file://'+path.join(dir,'phone.html')],{maxBuffer:1<<28,timeout:120000});
  const text=run.stdout.toString(), at=text.indexOf('<pre id="driven">');
  if(at<0) throw Error('The page did not finish. '+run.stderr.toString().slice(-500));
  const result=JSON.parse(text.slice(at+17,text.indexOf('</pre>',at)).replace(/&lt;/g,'<').replace(/&gt;/g,'>').replace(/&amp;/g,'&'));
  if(result.error) throw Error('In the page: '+result.error);
  console.log('PASS: control page in Chrome with simulated USB at 375 px, '+result.checked+' checks');
} catch(e) { console.error(e.message); process.exitCode=1; }
finally { fs.rmSync(dir,{recursive:true,force:true,maxRetries:5}); }
