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
      this.state=this.plan([[command,slot,value]]).next;
      return this.snapshot();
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
    eqEdited=false;eqLoaded=null;issue('');asked.length=0;
    const link=connection=new FakeLink();
    link.polls=0;
    change(link.state);
    show(await link.snapshot());
    el('refresh').hidden=false;
    return link;
  };
  const unplug=()=>hidEvents.disconnect({device:connection.device});
  const steps=__STEPS__;
  const failed=[];
  for(const [name,step] of Object.entries(steps)) try {await step();} catch(e) {failed.push(name+': '+e.message+(e instanceof TypeError?e.stack:''));}
  if(failed.length) result.error=failed.join('\n');
  const out=document.createElement('pre');
  out.id='driven';out.textContent=JSON.stringify(result);document.body.append(out);
}
const steps=`{
  async 'an edit waits for a meter reading'() {
    const link=await attach();
    link.delay=200;
    el('watch').click();
    await until(()=>link.polls,'no polling');
    designEQ({preamp_db:-3,bands:[{kind:'PK',hz:1000,q:1,db:3}]});
    el('eqSlot').value='USER2';previewResponse();
    el('eqApply').click();
    await until(()=>link.edits.length || !monitorTimer,'nothing happens');
    await pause(1500);
    ok(link.edits.length===1 && link.state.profiles.USER2.profile.bands.length===1,'the edit was dropped, asked '+asked.length);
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
    const button=name=>[...document.querySelectorAll('button')].find(b=>b.textContent===name);
    ok(document.body.textContent.includes('Digital output · Untested') && !sent.length,'label');
    button('Turn on').click();
    await until(()=>!busy && sent.length,'nothing sent');
    ok(on===1 && sent.join()==='0,2,0' && asked.length===1 && asked[0].includes('untested'),'on '+sent);
    streaming=1;button('Turn off').click();
    await until(()=>!busy && sent.length>3,'no check');
    ok(on===1 && document.body.textContent.includes('Stop playback before changing the digital output.'),'refused');
    streaming=0;button('Turn off').click();
    await until(()=>!busy && !on,'still on');
  },
  async 'unplugged while an edit is sent'() {
    const link=await attach();
    link.delay=500;
    designEQ({preamp_db:-3,bands:[{kind:'PK',hz:1000,q:1,db:3}]});
    el('eqApply').click();
    await until(()=>link.edits.length,'no edit');
    unplug();
    await until(()=>!busy,'hangs');
    ok(el('state').textContent==='No device connected' && !el('notice').hidden,'state after unplugging');
    ok(eqEdited && preview.bands.length===1 && !el('welcome').hidden && !el('connect').disabled,'the EQ survives');
  },
  async 'a refresh keeps the EQ destination'() {
    const link=await attach();
    link.delay=200;
    designEQ({preamp_db:-3,bands:[{kind:'PK',hz:1000,q:1,db:3}]});
    el('eqSlot').value='USER3';el('eqSlot').onchange();
    el('refresh').focus();el('refresh').click();
    await until(()=>!busy,'hangs');
    ok(document.activeElement===el('refresh'),'focus after a refresh');
    ok(eqEdited && el('eqSlot').value==='USER3','destination is '+el('eqSlot').value);
  },
  async 'a profile with its EQ off'() {
    const band={kind:'PK',hz:1000,q:1,db:-1};
    const link=await attach(s=>{
      Object.assign(s.profiles.USER1.profile,{eq:true,bands:Array(10).fill(band)});
      Object.assign(s.profiles.USER2.profile,{eq:false,bands:[band]});});
    ok(el('eqAdd').disabled,'ten bands');
    loadEQ('USER2');
    ok(!bandList.children.length && !el('eqAdd').disabled && el('eqCount').textContent==='0 / 10 bands','bands left over: '+el('eqCount').textContent);
  },
  async 'hidden soundstage values'() {
    const link=await attach(s=>Object.assign(s.profiles.USER1.renderer,{selected:'studio',strength:60,direct:40,early:30,late:20}));
    const stage=el('soundstage');
    stage.querySelector('[data-mode="3"]').click();
    [...stage.querySelectorAll('button')].find(b=>b.textContent.startsWith('Use ')).click();
    await until(()=>!busy,'hangs');
    ok(link.edits[0][2].slice(4).join()==='100,100,100','sent '+link.edits[0][2]);
  },
  async 'starting flat asks before it discards edits'() {
    await attach();
    designEQ({preamp_db:-3,bands:[{kind:'PK',hz:1000,q:1,db:3}]});
    window.confirm=()=>false;
    el('eqFlat').click();
    window.confirm=text=>{asked.push(text);return true;};
    ok(preview.bands[0].db===3,'the edits are gone');
    el('eqFlat').click();
    ok(preview.bands[0].db===0 && asked.length===1,'not flat');
  },
  async 'an invalid name in a closed section'() {
    const link=await attach();
    designEQ({preamp_db:-3,bands:[{kind:'PK',hz:1000,q:1,db:3}]});
    el('eqRename').value='é';el('options').open=false;
    el('eqApply').click();
    ok(el('options').open && !link.edits.length,'the reason stays hidden');
  },
  async 'saving gives the focus back'() {
    const link=await attach();
    link.delay=200;
    designEQ({preamp_db:-3,bands:[{kind:'PK',hz:1000,q:1,db:3}]});
    el('eqApply').focus();el('eqApply').click();
    await until(()=>!busy,'hangs');
    ok(document.activeElement===el('eqApply'),'focus is on '+document.activeElement.tagName);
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
    const next=await attach();
    ok(!el('editor').hidden && !el('defaults').hidden && !el('autoeq').inert,'after connecting again');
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
  async 'closing the page with edits'() {
    const asks=()=>!window.dispatchEvent(new Event('beforeunload',{cancelable:true}));
    await attach();
    eqEdited=false;
    ok(!asks(),'asked without edits');
    eqEdited=true;
    ok(asks(),'closed without asking');
    eqEdited=false;
    await detach();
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
