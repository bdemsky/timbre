// SPDX-License-Identifier: Apache-2.0
// Runs inside the page, see sound_page.js. An iPhone has no WebHID. The
// stand-in for audio plays nothing and ends at once.
Object.defineProperty(Navigator.prototype,'hid',{value:undefined});
const asked=[];
window.confirm=text=>{asked.push(text);return true;};
const saved=[];
HTMLAnchorElement.prototype.click=function(){saved.push(this.download);};
let contexts=0;
// The simulated DAC. Read is answered with the record of the real DAC code,
// sent as the tones of firmware/src/reply.c. Without a microphone the DAC
// leaves after a request and comes back with one.
const answerRecord=Uint8Array.from(atob('__RECORD__'),c=>c.charCodeAt(0));
const audio={open:0,most:0,tracks:0,asked:0,answers:0,sessions:[]};
const fake={}; // what the browser and the DAC do, see useDevices
Object.defineProperty(Navigator.prototype,'audioSession',{value:{set type(t){audio.sessions.push(t);}}});
function answerTones(nonce) {
  const bits=[];
  for(let part=0;part<16;part++) {
    const body=[nonce,part,...answerRecord.subarray(32*part,32*part+32)];
    let crc=0xffff;
    for(const v of body) {crc^=v<<8;for(let k=0;k<8;k++) crc=(crc&0x8000?crc<<1^0x1021:crc<<1)&0xffff;}
    for(const v of [0x1a,0xcf,0xfc,0x1d,...body,crc>>8,crc&255]) for(let k=7;k>=0;k--) bits.push(v>>k&1);
  }
  const out=new Float32Array(bits.length*24);
  bits.forEach((b,i)=>{for(let k=0;k<24;k++) out[24*i+k]=.25*Math.sin(2*Math.PI*(b?6000:4000)*k/48000);});
  return out;
}
class NoSound extends Error { constructor(name){super(name);this.name=name;} }
window.AudioContext=class {
  constructor() {
    ++contexts;++audio.open;
    audio.most=Math.max(audio.most,audio.open);
    this.sampleRate=48000;this.currentTime=0;this.playing=true;
    this.state=fake.soundNeedsTap?.()?'suspended':'running';
  }
  resume() {return Promise.resolve();}
  close() {if(this.playing) --audio.open;this.playing=false;return Promise.resolve();}
  createBuffer(_,n,rate) {return {duration:n/rate,copyToChannel(){}};}
  createMediaStreamSource(stream) {this.stream=stream;return {connect(){}};}
  createScriptProcessor() {return this.node={connect(){}};}
  createBufferSource() {
    const context=this;
    return {connect(){},stop(){},start(){if(!fake.interrupted) setTimeout(()=>this.onended?.(),0);fake.request?.(context);}};
  }
};
// --- after the page ---
(async()=>{
  const sent=[], result={sent};
  let checked=0;
  const ok=(v,why)=>{if(!v) throw Error(why);++checked;};
  const original=phoneSound;
  let frames=null;
  phoneSound=(f,...rest)=>{frames=f;return original(f,...rest);};
  const line=name=>document.querySelector('.choice[aria-label="'+name+'"]') ?? [...document.querySelectorAll('.choice')].find(n=>n.firstChild.textContent.startsWith(name));
  const button=(text,within)=>{
    const found=[...within.querySelectorAll('button')].find(b=>b.textContent===text);
    ok(found,'No button '+text);
    return found;
  };
  const until=async(test,why,ms=60000)=>{for(let t=0;!test();t+=20) {if(t>ms) throw Error(why+' '+el('state').textContent+' '+el('notice').textContent);await new Promise(r=>setTimeout(r,20));}};
  const row=slot=>el('slots').children[+slot[4]-1];
  const lit=within=>[...within.querySelectorAll('[aria-pressed=true]')].map(b=>b.textContent).join();
  let plain=true; // the DAC of the test starts from the same settings
  const start=async(slot='USER1',change)=>{
    plain=!change;
    connection.state=soundDefaults();
    connection.state.settings.selected=+slot[4];
    change?.(connection.state);
    connection.state.saved=profileCopy(connection.state);
    eqShown=null;issue('');
    show(await connection.snapshot());
  };
  // The DAC of the test starts with USER1, so another profile is loaded first.
  async function press(name,act,slot='USER1') {
    frames=null;contexts=0;asked.length=0;
    if(act instanceof Element) {ok(!act.disabled,name+' is disabled');act.click();} else act();
    await until(()=>(frames || !el('notice').hidden) && !busy && !queue.size && !eqTimer,name+' hangs');
    ok(frames,name+' sent nothing. '+el('notice').textContent);
    ok(el('notice').hidden,name+': '+el('notice').textContent);
    const first=slot==='USER1'?[]:phoneCommands.select(+slot[4]);
    sent.push({name,plain,frames:[...first,...frames],state:await connection.snapshot(),contexts,asked:asked.length});
  }
  const slide=(name,value)=>()=>{const f=line(name).querySelector('input');f.value=value;f.oninput();f.onchange();};
  // Read from DAC with devices that come and go.
  const states=[];
  new MutationObserver(()=>states.push(el('state').textContent)).observe(el('state'),{childList:true,characterData:true,subtree:true});
  function useDevices({list=[{deviceId:'phone',label:'iPhone Microphone'}],mic=false,name='Headset Microphone',revives=true,
    permission=true,soundTap=false,micTap=false}={}) {
    let inputs=[...list], granted=false, opened=0, tap=false, left=false;
    const listeners=new Set(), dac={deviceId:'dac',label:name};
    if(mic) inputs.push(dac);
    Object.assign(audio,{open:0,most:0,tracks:0,asked:0,answers:0,sessions:[]});
    states.length=0;contexts=0;dacInput=null;
    document.addEventListener('click',()=>{tap=true;setTimeout(()=>{tap=false;},0);},true);
    fake.soundNeedsTap=()=>soundTap && left && !tap;
    fake.request=context=>{
      const [magic,op,nonce]=frames[0];
      if(magic!==0xa1 || op!==5) return;
      ++audio.asked;
      if(inputs.includes(dac)) {
        if(context.stream?.id!=='dac') return;
        ++audio.answers;
        const x=answerTones(nonce);
        for(let k=0,at=900;k<3*x.length;k+=4096,at+=85) setTimeout(()=>{
          const chunk=Float32Array.from({length:4096},(_,i)=>x[(k+i)%x.length]);
          if(context.playing) context.node?.onaudioprocess?.({inputBuffer:{getChannelData:()=>chunk}});
        },at);
      } else if(revives) {
        setTimeout(()=>{left=true;listeners.forEach(f=>f());},900);
        setTimeout(()=>{inputs.push(dac);listeners.forEach(f=>f());},2600);
      }
    };
    Object.defineProperty(navigator,'mediaDevices',{configurable:true,value:{
      addEventListener:(_,f)=>listeners.add(f),removeEventListener:(_,f)=>listeners.delete(f),
      enumerateDevices:async()=>inputs.map(d=>({kind:'audioinput',deviceId:granted?d.deviceId:'',label:granted?d.label:''})),
      async getUserMedia({audio:wanted}) {
        if(!permission) throw new NoSound('NotAllowedError');
        if(micTap && left && !tap) throw new NoSound('NotAllowedError');
        const id=wanted.deviceId?.exact, d=id?inputs.find(x=>x.deviceId===id):inputs[0];
        if(!d) throw new NoSound(id?'OverconstrainedError':'NotFoundError');
        granted=true;++opened;++audio.tracks;
        const track={label:d.label,stop(){if(track.on) --audio.tracks;track.on=false;},on:true};
        return {id:d.deviceId,getTracks:()=>[track],getAudioTracks:()=>[track]};
      },
    }});
    return {listeners,plug:()=>{revives=true;}};
  }
  const again=()=>el('soundAgain');
  async function read(name,options,{requests=2,tapped=false,most=1}={}) {
    await start();
    const devices=useDevices(options);
    el('soundRead').click();
    ok(el('soundRead').disabled && again().hidden,name+' did not start');
    if(tapped) {
      await until(()=>!again().hidden,name+' asks for no tap');
      ok(again().textContent==='Tap to continue' && el('state').textContent==='Tap to continue' && !audio.open && !audio.tracks,name+' before the tap');
      again().click();
    }
    await until(()=>!busy,name+' hangs');
    ok(el('notice').hidden && el('result').textContent==='Read from the DAC.',name+': '+el('notice').textContent);
    ok(connection.state.discovery.read && connection.state.settings.selected===2 && connection.state.settings.balance===17,name+' values');
    ok(again().hidden && !el('soundRead').disabled,name+' buttons');
    ok(audio.asked===requests && audio.answers===1 && audio.most===most && !audio.open && !audio.tracks && !devices.listeners.size,name+' '+JSON.stringify(audio));
    ok(audio.sessions.join()==='play-and-record,auto',name+' session '+audio.sessions);
    ok(states.some(s=>s.includes('turning on its microphone'))===(requests===2),name+' explanation');
    ok(states.some(s=>s.startsWith('Reading · ')),name+' progress');
  }
  try {
    await read('Read, microphone appears',{});
    await read('Read, named microphone appears',{name:'Melody'});
    await read('Read, sound needs a tap',{soundTap:true},{tapped:true});
    await read('Read, microphone needs a tap',{micTap:true},{tapped:true});
    await read('Read, no other microphone',{list:[]});
    await read('Read, microphone already there',{mic:true,name:'Melody'},{requests:1});
    await read('Read, unnamed microphone already there',{mic:true,list:[]},{requests:1});
    // Nothing answers. Plain message, a button to try again, then it works.
    await start();
    let devices=useDevices({revives:false});
    el('soundRead').click();
    await until(()=>!busy,'Read without a DAC hangs');
    ok(audio.asked===2 && !audio.open && !audio.tracks && !devices.listeners.size && el('state').textContent==='Not read','Failed read '+JSON.stringify(audio));
    ok(el('notice').textContent.includes('did not appear') && !again().hidden && again().textContent==='Try again','Failed read message');
    devices.plug();
    again().click();
    ok(again().hidden && el('notice').hidden,'Try again');
    await until(()=>!busy,'Second try hangs');
    ok(el('result').textContent==='Read from the DAC.' && connection.state.settings.selected===2,'Second try '+el('notice').textContent);
    await start();
    useDevices({permission:false});
    el('soundRead').click();
    await until(()=>!busy,'Read without permission hangs');
    ok(el('notice').textContent.includes('Allow the microphone') && !audio.asked && !audio.open && !again().hidden,'Refused permission');
    // Any other sound still mixes with music.
    fake.request=null;fake.soundNeedsTap=null;audio.sessions=[];
    soundButton('');
    ok(connection?.sound && !el('soundNote').hidden && !el('noHID').hidden,'Not in sound mode');
    ok([...el('soundstage').querySelectorAll('[data-mode]')].length===40,'Soundstage choices');
    for(const slot of userSlots) {
      const ids=[...el('soundstage').querySelectorAll('[data-mode]')].map(b=>+b.dataset.mode).filter(id=>id!==1);
      for(const id of ids) {
        await start(slot);
        await press(slot+' soundstage '+id,el('soundstage').querySelector('[data-mode="'+id+'"]'),slot);
        ok(connection.state.health.changed && +el('soundstage').querySelector('[aria-pressed=true]').dataset.mode===id,'shown '+id);
      }
      const studio=s=>Object.assign(s.profiles[slot].renderer,{selected:'studio',strength:100,direct:100,early:100,late:100});
      await start(slot,studio);await press(slot+' soundstage off',el('soundstage').querySelector('[data-mode="1"]'),slot);
      await start(slot,studio);await press(slot+' strength',button('40%',line('Strength')),slot);
      for(const [name,value] of [['Level',-1.5],['Direct sound',70],['Reflections',60],['Reverb',50]]) {
        await start(slot,studio);await press(slot+' '+name,slide(name,value),slot);
      }
      if(slot!=='USER1') {await start();await press('Load '+slot,button('Load',row(slot)));}
      await start(slot);await press('Rename '+slot,()=>{const f=row(slot).querySelector('input');f.value='party';f.onchange();},slot);
      await start(slot);await press('Import EQ '+slot,()=>{setImport('Preamp: -5 dB\nFilter 1: ON PK Fc 1000 Hz Gain 3 dB Q 1\nFilter 2: ON LSC Fc 100 Hz Gain 2 dB Q 0.7');el('eqUse').click();},slot);
      // The decoder starts without an EQ, so only the message is compared here.
      const withEQ=s=>Object.assign(s.profiles[slot].profile,{eq:true,preamp_db:-3,bands:[{kind:'PK',hz:1000,q:1,db:3}]});
      await start(slot,withEQ);frames=null;button('Off',line('EQ')).click();await until(()=>!busy && frames,'EQ off');
      ok(JSON.stringify(frames)===JSON.stringify([[0xa1,7,0,0]]) && lit(line('EQ'))==='Off','EQ off sends '+JSON.stringify(frames));
      await start(slot,withEQ);frames=null;el('eqFlat').click();await until(()=>!busy && frames,'flat');
      ok(!connection.state.profiles[slot].profile.bands.length,'Start flat');
    }
    // Change, save elsewhere, change again and go back.
    await start();
    let all=[];
    for(const act of [()=>el('soundstage').querySelector('[data-mode="7"]').click(),()=>button('Save',row('USER3')).click(),
      ()=>el('soundstage').querySelector('[data-mode="3"]').click(),()=>button('Load',row('USER3')).click(),()=>button('Load',row('USER1')).click()]) {
      frames=null;act();await until(()=>frames && !busy && !queue.size,'steps');all.push(...frames);
    }
    ok(connection.state.profiles.USER3.renderer.selected==='panorama' && connection.state.profiles.USER1.renderer.selected==='off' && connection.state.settings.selected===1,'save and load');
    sent.push({name:'Change, save, change, load',frames:all,state:await connection.snapshot(),contexts:1,asked:0});
    // A read that finds changes does not know what they replaced.
    await start('USER1',s=>{s.discovery.features=2;});
    connection.state.saved=null;connection.state.health.changed=true;show(await connection.snapshot());
    ok(!button('Load',row('USER1')).disabled && el('slots').textContent.includes('changed'),'changed before the page came');
    for(const [title,act] of [['Balance',slide('Balance',-2.5)],['Volume steps',button('60',line('Volume steps'))],['Volume keys',button('The DAC',line('Volume keys'))],
      ['EQ preset',button('Dance',line('EQ presets'))],['DAC filter',button('SLOW-PC',line('DAC filter'))],['Supply',button('Class AB',line('Supply'))],
      ['DRE',button('Off',line('DRE'))],['Indicator',button('Bright',line('Playback indicator'))],['Output range',button('High',line('Output range'))],
      ['Microphone gain',slide('Microphone gain',-6)],['Microphone off',button('Off',line('Headset microphone'))]]) {
      await start();await press(title,act);
    }
    // Several clicks while the first is on its way arrive together.
    await start();
    all=[];const before=connection.sendAll.bind(connection);let sounds=0;
    connection.sendAll=(...a)=>{++sounds;return before(...a).then(r=>{all.push(...frames);return r;});};
    el('soundstage').querySelector('[data-mode="5"]').click();button('60',line('Volume steps')).click();el('soundstage').querySelector('[data-mode="3"]').click();
    await until(()=>!busy && !queue.size,'burst');
    delete connection.sendAll;
    ok(sounds===2 && connection.state.profiles.USER1.renderer.selected==='direct30' && connection.state.settings.steps===60,'burst '+sounds);
    sent.push({name:'Several clicks',frames:all,state:await connection.snapshot(),contexts:1,asked:0});
    await start();await press('Reset',el('resetAll'));
    // Much louder asks first, since sound cannot lower the volume.
    const loud=s=>{s.discovery.timbre='0.2.2';Object.assign(s.profiles.USER1.profile,{eq:true,preamp_db:-20,bands:[{kind:'PK',hz:1000,q:1,db:3}]});};
    await start('USER1',loud);
    window.confirm=text=>{asked.push(text);return false;};
    frames=null;asked.length=0;button('Off',line('EQ')).click();await until(()=>!busy,'loud');
    ok(!frames && asked.length===1 && asked[0].includes('louder') && lit(line('EQ'))==='On','Loud change '+asked);
    window.confirm=text=>{asked.push(text);return true;};

    // A call or a locked phone stops the audio. Nothing is shown as sent.
    for(const fault of ['interrupted','soundNeedsTap']) {
      await start();
      fake[fault]=()=>true;
      const old=JSON.stringify(connection.state);
      el('soundstage').querySelector('[data-mode="3"]').click();
      await until(()=>!busy,fault+' hangs');
      ok(el('state').textContent==='Not sent' && /interrupted|did not start/.test(el('notice').textContent) && JSON.stringify(connection.state)===old,fault);
      ok(!el('live').inert && el('soundStop').hidden && lit(el('soundstage'))==='Off,100%' && again().textContent==='Send again',fault+' afterwards '+lit(el('soundstage')));
      fake[fault]=null;
      again().click();
      await until(()=>!busy && !queue.size && connection.state.profiles.USER1.renderer.selected==='direct30','Send again does nothing');
      ok(connection.state.profiles.USER1.renderer.selected==='direct30' && again().hidden && el('notice').hidden,'Send again');
    }
    // USB only controls stay off and say why.
    await start();
    ok(line('Volume').querySelector('input').disabled && line('Volume').textContent.includes('Use the volume buttons on your device.'),'Volume');
    ok(![...document.querySelectorAll('button')].some(b=>/mute/i.test(b.textContent)) && button('Class 1',line('USB Audio')).disabled &&
      button('On',line('Digital output')).disabled,'USB only');
    ok(document.querySelectorAll('.soundReason').length===3,'Reasons');
    const off=[...document.querySelectorAll('#live :is(input,select,button)')].filter(n=>n.disabled && !n.closest('[data-usb],#more,.profileRow,.tech'));
    ok(!off.length,'Also disabled: '+off.map(n=>n.textContent));
    // Backups need a real answer from the DAC.
    await start();saved.length=0;el('backup').click();await until(()=>!el('notice').hidden,'Backup');
    ok(!saved.length && el('notice').textContent.includes('Read from DAC first'),'Backup without Read');
    await start('USER1',s=>{s.discovery.read='now';});el('backup').click();await until(()=>saved.length,'Backup');
    ok(saved.join()==='timbre-profiles.json','Backup after Read '+el('notice').textContent);
    // Restore through the file picker.
    const target=soundDefaults();target.settings.balance=8;target.profiles.USER2.name='SAVED';
    const file=new File([await profileBackup(target)],'backup.json');
    for(const read of [false,'now']) {
      await start('USER1',s=>{s.discovery.read=read;});
      await el('compareFile').onchange({target:{files:[file],value:''}});
      ok(!el('restore').hidden && /takes about/.test(el('comparison').textContent),'Compare '+el('comparison').textContent);
      await press('Restore '+(read?'after Read':'without Read'),el('restore'));
      ok(read?frames.length===2:frames.length>12,'Restore messages '+frames.length);
    }
    // An answer from older firmware greys out what it does not know.
    window.confirm=()=>true;
    await start('USER2',s=>{s.discovery.features=0;s.health.changed=null;delete s.health.microphone;});
    ok(!el('soundOld').hidden && el('soundstage').querySelector('[data-mode="6"]').disabled && !el('soundstage').querySelector('[data-mode="3"]').disabled &&
      el('resetAll').disabled && row('USER2').querySelector('input').disabled && !button('Load',row('USER1')).disabled && button('Save',row('USER1')).hidden,'Older firmware '+[el('soundOld').hidden,el('soundstage').querySelector('[data-mode="6"]').disabled,el('soundstage').querySelector('[data-mode="3"]').disabled,el('resetAll').disabled,row('USER2').querySelector('input').disabled,button('Load',row('USER1')).disabled,button('Save',row('USER1')).hidden]);
    await start('USER2',s=>{s.discovery.features=1;s.health.changed=null;});
    ok(!el('soundOld').hidden && !el('soundstage').querySelector('[data-mode="6"]').disabled && button('Save',row('USER1')).hidden,'Firmware without Save');
    frames=null;el('soundstage').querySelector('[data-mode="3"]').click();await until(()=>!busy && frames,'old edit');
    ok(frames[0][3]===2,'names the profile '+frames[0]);
    await start();
    ok(el('soundOld').hidden && !el('resetAll').disabled,'Newer firmware again');
    ok(document.body.innerText.includes('Everything here works by sound'),'Note');
    result.checked=checked;
  } catch(e) {result.error=e.message+' '+e.stack;}
  const out=document.createElement('pre');
  out.id='driven';
  out.textContent=JSON.stringify(result);
  document.body.append(out);
})();
