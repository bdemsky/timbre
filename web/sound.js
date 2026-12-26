// SPDX-License-Identifier: Apache-2.0
// Sound transport for browsers without WebHID such as every iPhone browser.
// It takes the place of TimbreLink, so the page draws the same controls. The
// values are the DAC's power-up defaults plus what this page has sent, until
// read.js asks the DAC for the real ones. The page says which it shows.
const soundWait=ms=>new Promise(done=>setTimeout(done,ms));
const soundModes={0:0,1:0,3:1,11:2}; // soundstage -> PHONE_MODES, for older firmware
const soundDefaults=()=>({
  discovery:{version:'0.1.0',timbre:null,capabilities:24,simulated:false,uac:2,sound:true},
  settings:{selected:1,brightness:25,class_ab:0,dre:1,steps:120,balance:12,local_keys:0,speakers:1,
    width:100,crossfeed:0,spatial:0,bypass:0,reference:0},
  health:{live_dsp:null,active_slot:0,active_revision:0,rate:0,mute:false,loss_db:0,clipped:null,underruns:0,
    overruns:0,genre:0,filter:0,range_mask:3,gain:0,active_range:0,host_loss:null,host_muted:false,
    preference_available:0,preference_verified:0,running:false,failure:'none',changed:false,
    microphone:{requested:true,valid:true,detected:true,checking:false,available:true,exhausted:false,
      alternate:0,armed:false,packet_pending:false,key_band:0,overruns:0,raw:null,requested_gain_db:0}},
  profiles:Object.fromEntries([1,2,3].map(i=>['USER'+i,{name:'USER'+i,revision:0,
    profile:{eq:false,spatial:false,preamp_db:0,crossfeed:0,bands:[],scene:null},
    listening:{mode:0,strength:0,trim_tenths:0,eq:100,depth:0,room:0},
    personal:Array.from({length:6},()=>[0,0,0]),
    renderer:{bank:1,selected:'off',rendering:'off',status:'ready',strength:0,trim_tenths:0,direct:0,early:0,late:0}}])),
  diagnostics:{},
});
// What Load and Save move: everything in the profile that plays.
const playingSlot=state=>'USER'+state.settings.selected;
function profileCopy(state,slot=playingSlot(state)) {
  const {name,profile,listening,personal,renderer}=state.profiles[slot];
  return structuredClone({name,profile,listening,personal,renderer});
}
function sameProfile(a,b) {
  const plain=p=>{const {bank,rendering,status,...r}=p.renderer;return backupJSON({...p,renderer:r.selected==='off'?null:{...r}});};
  return plain(a)===plain(b);
}
class SoundLink {
  constructor() {
    this.sound=true;
    this.state=soundDefaults();
    this.state.saved=profileCopy(this.state);
    this.transfer=Math.floor(Math.random()*256);
  }
  async close() {}
  async snapshot() { return structuredClone(this.state); }
  // Firmware from before PHONE_FEATURES knows only the first commands. Until
  // read.js asks, features is undefined and the page assumes a current DAC.
  get old() { return this.state.discovery.features===0; }
  get keeps() { return !(this.state.discovery.features<2); }
  // Send every change as one sound. A second audio context would need a
  // second tap on iOS.
  async sendAll(ops,live=false) {
    const {next,frames}=this.plan(ops,live);
    await this.play(frames);
    this.state=next;
    return this.snapshot();
  }
  seconds(ops) { return Math.ceil(phoneSeconds(this.plan(ops).frames)); }
  // The messages for a list of changes and the state they lead to. Settings
  // shared by all profiles travel together.
  plan(ops,live=false) {
    const next=structuredClone(this.state), frames=[], shared=new Map(), device=new Map();
    next.discovery.read=false;
    for(const [command,slot,value,whole] of ops) {
      if(globals.includes(command)) {
        const bit=globals.indexOf(command), n=command==='balance'?value+12:Number(value);
        next.settings[command]=n;
        if(command==='bypass') next.health.genre=0;
        shared.set(bit,n);
      } else if(['brightness','class_ab','dre'].includes(command)) {
        next.settings[command]=value;
        device.set(preferenceBits[command],value);
      } else frames.push(...this.stage(next,command,slot,value,whole,live));
    }
    const fields=m=>[...m].sort((a,b)=>a[0]-b[0]);
    if(shared.size===1 && shared.has(7)) frames.push(...phoneCommands.eqEnable(!next.settings.bypass));
    else if(shared.size) frames.push(...phoneCommands.globals(fields(shared)));
    if(device.size) frames.push(...phoneCommands.preferences(fields(device)));
    if(this.keeps) next.health.changed=!next.saved || !sameProfile(profileCopy(next),next.saved);
    // The same limits as a startup record. The DAC cannot tell us it refused.
    startupRecord({...next,profiles:Object.fromEntries(Object.entries(next.profiles).map(([k,p])=>
      [k,{...p,wire:encodeProfile(p.profile)}]))});
    return {next,frames};
  }
  stage(next,command,slotName,value,whole=false,live=false) {
    const slot=Number(slotName.slice(-1)), record=next.profiles[slotName];
    // Edits that name no profile reach the one that plays.
    const to=this.keeps && live?0:slot;
    if(command==='select') {
      if(this.keeps) {
        // Changes that were not saved are gone.
        if(next.saved) Object.assign(next.profiles[playingSlot(next)],next.saved);
        next.saved=!next.saved && next.settings.selected===slot?null:profileCopy(next,slotName);
      }
      Object.assign(next.settings,{selected:slot,bypass:0});
      next.health.genre=0;
      return phoneCommands.select(slot);
    }
    if(command==='save') {
      requireOK(this.keeps,'This needs newer DAC firmware.');
      const playing=playingSlot(next);
      if(playing!==slotName) {
        const {name}=record;
        Object.assign(record,profileCopy(next),{name});
        if(next.saved) Object.assign(next.profiles[playing],next.saved);
        next.settings.selected=slot;
      }
      next.saved=profileCopy(next);
      return phoneCommands.save(slot);
    }
    if(command==='renderer') {
      const r=record.renderer, [,id,strength,trim_tenths,direct,early,late]=value;
      if(!this.old) {
        Object.assign(r,{bank:1,selected:rendererNames[id],strength,trim_tenths,direct,early,late});
        return phoneCommands.renderer(to,value);
      }
      requireOK(id in soundModes,'This needs newer DAC firmware.');
      // The DAC brings Panorama 3D back at the last strength used.
      const before=rendererNames.indexOf(r.selected);
      if(before>=5 && before<=14) record.lastStrength=r.strength;
      const mode=[1,3,11][soundModes[id]];
      Object.assign(r,{selected:rendererNames[mode],strength:mode===1?0:mode===11?record.lastStrength||100:100});
      return phoneCommands.listen(slot,soundModes[id]);
    }
    if(command==='eq' || command==='autoeq') {
      const profile=command==='autoeq'?parseAutoEQ(value):value, old=record.profile;
      const same=k=>backupJSON(old[k])===backupJSON(profile[k]);
      const on=this.old || profile.eq;
      const keep=!whole && command==='eq' && profile.bands.length && same('bands') && same('preamp_db');
      Object.assign(old,{eq:on,preamp_db:profile.preamp_db,bands:structuredClone(profile.bands)});
      if(keep && !this.old) {
        requireOK(!on || profile.bands.every(b=>b.db+profile.preamp_db<=0),'Lower the preamp to cover the largest boost.');
        return phoneCommands.eqSlot(to,on);
      }
      this.transfer=this.transfer+1&255;
      return phoneCommands.eq(to,{...profile,eq:on},this.transfer);
    }
    if(command==='profile') {
      const old=record.profile, frames=[], same=(...keys)=>keys.every(k=>backupJSON(old[k])===backupJSON(value[k]));
      if(whole || !same('eq','preamp_db','bands')) frames.push(...this.stage(next,'eq',slotName,value,whole));
      const stereo=same('spatial','crossfeed');
      if(whole || !stereo || !same('scene')) {
        Object.assign(old,{spatial:value.spatial,crossfeed:value.crossfeed,scene:value.scene?.enabled?structuredClone(value.scene):null});
        frames.push(...phoneCommands.scene(slot,value,stereo && !whole));
      }
      return frames;
    }
    if(command==='listen') {
      record.listening={...value};
      return phoneCommands.listening(to,listeningFields.map(k=>value[k]));
    }
    if(command==='personal') {
      record.personal=structuredClone(value);
      return phoneCommands.personal(slot,value);
    }
    if(command==='name') {
      record.name=value;
      return phoneCommands.name(to,value);
    }
    if(command==='genre') {
      requireOK(Number.isInteger(value) && value>=0 && value<genreNames.length,'Unknown EQ preset.');
      next.health.genre=value;
      next.settings.bypass=0;
      return phoneCommands.globals([[9,value]]);
    }
    if(command==='filter' || command==='gain') {
      requireOK(command==='filter' || value===0 || value===1,'Unknown output range.');
      next.health[command]=value;
      return phoneCommands.preferences([[preferenceBits[command],value]]);
    }
    if(command==='mic') {
      next.health.microphone.requested=value;
      return phoneCommands.microphone(value);
    }
    if(command==='mic-gain') {
      requireOK(value<=0 && value>=-24 && Number.isInteger(value/-1.5),'Invalid microphone setting.');
      next.health.microphone.requested_gain_db=value;
      return phoneCommands.microphoneGain(Math.abs(value/1.5));
    }
    if(command==='reset') {
      const clean=soundDefaults();
      Object.assign(next,{settings:clean.settings,profiles:clean.profiles});
      Object.assign(next.health,{genre:0,filter:0,gain:0});
      next.saved=profileCopy(next);
      return phoneCommands.reset();
    }
    throw Error('This change needs USB.');
  }
  // Safari starts audio only inside a tap, so open it there. The change
  // itself can follow a moment later.
  prepare() {
    if(this.ready) return;
    if(navigator.audioSession) navigator.audioSession.type='ambient';
    const context=this.ready=new AudioContext();
    context.resume().catch(()=>{});
    setTimeout(()=>{if(this.ready===context) {this.ready=null;context.close().catch(()=>{});}},8000);
  }
  async play(frames) {
    let context=null, clock=null, awake=null, stopped=false;
    try {
      // Mix with a music app. Ordinary playback would pause it on iOS.
      this.prepare();
      context=this.ready;
      this.ready=null;
      await Promise.race([context.resume(),soundWait(2000)]);
      requireOK(context.state==='running','The browser did not start audio. Try again.');
      const samples=phoneSound(frames,context.sampleRate,Number(el('soundLevel').value));
      const buffer=context.createBuffer(1,samples.length,context.sampleRate);
      buffer.copyToChannel(samples,0);
      const source=context.createBufferSource();
      source.buffer=buffer;
      source.connect(context.destination);
      const ended=new Promise(done=>{source.onended=()=>done(true);});
      const seconds=Math.ceil(buffer.duration), start=context.currentTime;
      source.start();
      el('state').textContent='Sending · about '+seconds+' second'+(seconds===1?'':'s');
      if(seconds>10) {
        // A locked iPhone would stop the page in the middle.
        navigator.wakeLock?.request('screen').then(w=>{if(context) awake=w;else w.release();}).catch(()=>{});
        el('soundStop').hidden=false;
        el('soundStop').onclick=()=>{stopped=true;source.stop();};
        clock=setInterval(()=>{
          el('state').textContent='Sending · '+Math.max(0,Math.ceil(buffer.duration-context.currentTime+start))+' seconds left';
        },1000);
      }
      requireOK(await Promise.race([ended,soundWait(buffer.duration*1000+5000)]) && !stopped,
        (stopped?'Stopped.':'Sending was interrupted.')+(seconds>10?' Some changes may have arrived.':'')+' Try again.');
    } finally {
      clearInterval(clock);
      el('soundStop').hidden=true;
      awake?.release().catch(()=>{});
      // Holding audio open between commands could keep a music app paused.
      try {
        const done=context;
        context=null;
        if(done) await Promise.race([done.close(),soundWait(1000)]);
        if(navigator.audioSession) navigator.audioSession.type='auto';
      } catch { /* The next command opens a new one. */ }
    }
  }
}
// Keep every control in place and disable the ones sound cannot carry. A
// data-usb attribute gives the reason. Older firmware knows only the choices
// marked data-sound and data-mode.
function soundLimits() {
  const on=!!connection?.sound;
  document.body.classList.toggle('bySound',on);
  for(const n of document.querySelectorAll('[data-off]')) {n.disabled=false;n.title='';delete n.dataset.off;}
  if(!on) return;
  const off=(n,why)=>{if(n.matches('.help-button')) return;n.disabled=true;n.title=why;n.dataset.off='';};
  for(const area of document.querySelectorAll('#live [data-usb]')) {
    for(const n of area.querySelectorAll('input,select,button')) off(n,area.dataset.usb);
    if(!area.querySelector('.soundReason')) area.append(node('small',area.dataset.usb,'soundReason'));
  }
  el('soundOld').hidden=!connection.old && connection.keeps;
  if(connection.old) for(const n of document.querySelectorAll('#live :is(input,select,button)'))
    if(!(n.dataset.mode in soundModes) && !n.closest('[data-sound]')) off(n,'Needs newer DAC firmware.');
  el('refresh').hidden=true;
  el('connect').disabled=!navigator.hid;
  el('connect').textContent=navigator.hid?'Use USB instead':'Using sound';
}
// What a control tells the listener before it sends.
const soundTime=seconds=>seconds<60?seconds+' second'+(seconds===1?'':'s'):(seconds/60).toFixed(1)+' minutes';
function soundCost(ops) { return ' Sending takes about '+soundTime(connection.seconds(ops))+'.'; }
const readFirst='Tap Read from DAC first.';
// Everything in a backup. A DAC that was just read needs only the differences.
async function soundRestore(text,before) {
  if(before.discovery.read) return planRestore(text,{...before,health:{...before.health,host_loss:0}});
  const {profiles,settings,health}=await backupSnapshot(text), ops=[];
  // Start from a known profile, whatever plays now.
  if(!(before.discovery.features<2)) ops.push(['select','USER1',null]);
  for(const [k,b] of Object.entries(profiles)) {
    const r=b.renderer;
    ops.push(['profile',k,b.profile,true],['name',k,b.name],['listen',k,b.listening],['personal',k,b.personal],
      ['renderer',k,[r.bank,rendererNames.indexOf(r.selected),r.strength,r.trim_tenths,r.direct,r.early,r.late]]);
  }
  if(!(before.discovery.features<2)) ops.push(['save','USER1',null]);
  ops.push(['select','USER'+settings.selected,null]);
  for(const key of globals) ops.push([key,'USER1',settings[key]-(key==='balance'?12:0)]);
  for(const key of ['brightness','class_ab','dre']) ops.push([key,'USER1',settings[key]]);
  if(health.filter!==undefined) ops.push(['filter','USER1',health.filter]);
  return ops;
}
// Only the trims that differ.
function soundTrims(before,target) {
  return userSlots.filter(k=>{const o=trimOwner(before.profiles[k]);return before.profiles[k][o].trim_tenths!==target.profiles[k][o].trim_tenths;}).map(k=>{
    const {renderer:r,listening}=target.profiles[k];
    return trimOwner(target.profiles[k])==='listening'?['listen',k,listening]:
      ['renderer',k,[r.bank,rendererNames.indexOf(r.selected),r.strength,r.trim_tenths,r.direct,r.early,r.late]];
  });
}
async function soundBulk(action,ops) {
  await settled();
  const link=connection;
  if(!link?.sound) return;
  try {
    if(!window.confirm(action+'? This may play louder. Lower the volume first.'+soundCost(ops)+' Keep this page open.')) return;
  } catch(e) { return issue(e.message); }
  lock(true);issue('');
  try {
    const next=await link.sendAll(ops);
    if(link!==connection) return;
    show(next);
    say('Sent by sound. Tap Read from DAC to check.');
  } catch(e) {
    if(link===connection) {el('state').textContent='Not sent';issue(e.message);}
  } finally {lock(false);}
}
async function useSound() {
  if(busy || connection) return;
  connection=new SoundLink();
  el('soundNote').hidden=false;
  show(await connection.snapshot());
}
el('soundUse').onclick=useSound;
if(!navigator.hid) {
  el('noHID').hidden=false;
  useSound();
}
