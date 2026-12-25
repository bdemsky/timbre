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
  const idle=async()=>{for(let i=0;i<200 && (i<2 || busy);i++) await new Promise(r=>setTimeout(r,20));};
  const editor=()=>el('editor');
  const button=(text,within=editor())=>{
    const found=[...within.querySelectorAll('button')].filter(b=>b.textContent.startsWith(text));
    ok(found.length,'No button '+text);
    return found[0];
  };
  const group=title=>{
    const d=[...editor().querySelectorAll('details')].find(x=>x.querySelector('summary').textContent.startsWith(title));
    ok(d,'No group '+title);
    d.open=true;
    return d;
  };
  const field=(label,within)=>[...within.querySelectorAll('label')].find(l=>l.textContent.startsWith(label)).querySelector('input,select');
  const line=(label,within)=>field(label,within).closest('.row');
  const set=(f,v)=>{f.value=v;f.dispatchEvent(new Event('input',{bubbles:true}));f.dispatchEvent(new Event('change',{bubbles:true}));};
  const start=async(slot='USER1',change=()=>{})=>{
    connection.state=soundDefaults();
    change(connection.state);
    selected=slot;eqLoaded=null;issue('');
    show(await connection.snapshot());
  };
  async function press(name,b,setup=[]) {
    ok(!b.disabled,name+' is disabled');
    frames=null;contexts=0;asked.length=0;
    b.click();
    await idle();
    ok(frames,name+' sent nothing. '+el('notice').textContent);
    ok(el('notice').hidden,name+': '+el('notice').textContent);
    sent.push({name,frames,state:await connection.snapshot(),contexts,time:/takes about \d/.test(asked.join(' '))});
  }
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
  const until=async(test,why,ms=60000)=>{for(let t=0;!test();t+=20) {if(t>ms) throw Error(why+' '+el('state').textContent+' '+el('notice').textContent);await new Promise(r=>setTimeout(r,20));}};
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
    for(const slot of userSlots) {
      await start(slot);
      const ids=[...el('soundstage').querySelectorAll('[data-mode]')].map(b=>+b.dataset.mode);
      ok(ids.length===(slot==='USER3'?41:40),'Soundstage choices '+ids.length);
      for(const id of ids) {
        await start(slot);
        const stage=el('soundstage');
        stage.querySelector('[data-mode="'+id+'"]').click();
        if(id>=5 && id<=14) set(field('Strength',stage),40);
        if(id>1) {
          set(field('Level',stage),-1.5);
          set(field('Direct',stage),70);set(field('Reflections',stage),60);set(field('Reverb',stage),50);
        }
        await press(slot+' soundstage '+id,button('Use ',stage));
      }
      await start(slot);await press('Activate '+slot,button('Activate'));
      await start(slot);{const g=group('Profile name');set(field('Name',g),'party');await press('Rename '+slot,button('Rename',g));}
      await start(slot);{const g=group('LAB 24');
        for(const [i,name] of ['Left 1','Left 3','Right 2'].entries()) {
          const row=field(name,g).closest('.fields');
          set(field(name,row),1);set(field('Hz',row),200*(i+1));set(field('Q',row),1.5);set(field('Gain',row),i-2.5);
        }
        await press('Personal EQ '+slot,button('Apply personal EQ',g));}
      await start(slot);{const g=group('Listening mode');set(field('Mode',g),7);set(field('Strength',g),80);set(field('Trim',g),-2);
        set(field('EQ strength',g),60);set(field('Depth',g),20);set(field('Room',g),40);await press('Listening mode '+slot,button('Apply listening',g));}
      for(const name of Object.keys(sceneTable).slice(1)) {
        await start(slot);const g=group('Custom spatial scene');set(field('Starting point',g),name);await press('Scene '+name+' '+slot,button('Apply scene',g));
      }
      const withEQ=s=>Object.assign(s.profiles[slot].profile,{eq:true,preamp_db:-3,bands:[{kind:'PK',hz:1000,q:1,db:3}]});
      await start(slot);{const g=group('Equalizer');await press('Reset EQ '+slot,button('Reset EQ',g));}
      const text='Preamp: -5 dB\nFilter 1: ON PK Fc 1000 Hz Gain 3 dB Q 1\nFilter 2: ON LSC Fc 100 Hz Gain 2 dB Q 0.7';
      await start(slot);designEQ(parseAutoEQ(text));el('eqSlot').value=slot;previewResponse();el('eqRename').value='MINE';el('eqActivate').checked=true;
      await press('Save EQ '+slot,el('eqApply'));
      // The decoder starts without an EQ, so only the message is compared here.
      await start(slot,withEQ);{const g=group('Equalizer');const b=button('Turn EQ off',g);b.click();await idle();
        ok(JSON.stringify(frames)===JSON.stringify([[0xa1,7,+slot[4],0]]),'Turn EQ off sends '+JSON.stringify(frames));}
    }
    for(const [title,within,label,value] of [['Balance','Global balance','Balance',-2.5],['Volume steps','Volume buttons','Volume steps',60],
      ['Volume keys','Volume buttons','Volume keys',1],['EQ preset','EQ presets','Temporary EQ',4],['Speaker rendering','Stereo & speakers','Speaker rendering',0],
      ['Width','Stereo & speakers','Stereo width',140],['Crossfeed','Stereo & speakers','Crossfeed',2],['Spatial slot','Stereo & speakers','Spatial slot',2],
      ['Reference','Stereo & speakers','Reference',2],['DAC filter','Output & device','DAC filter',3],['Supply','Output & device','Supply',1],
      ['DRE','Output & device','DRE',0],['Indicator','Output & device','Playback indicator',0],['Output range','Output & device','Requested range',1],
      ['Microphone gain','Headset microphone','Microphone gain',-6]]) {
      await start();
      const g=group(within), f=field(label,g);
      set(f,value);
      await press(title,button('Apply',f.closest('.row') ?? g));
    }
    await start();await press('Bypass',button('Enable bypass',group('Global balance')));
    await start();await press('Microphone off',button('Disable microphone',group('Headset microphone')));
    await start();await press('Reset',el('resetAll'));

    // A call or a locked phone stops the audio. Nothing is shown as sent.
    for(const fault of ['interrupted','soundNeedsTap']) {
      await start();
      fake[fault]=()=>true;
      button('Activate USER1').click();
      const before=JSON.stringify(connection.state);
      await until(()=>!busy,fault+' hangs');
      ok(el('state').textContent==='Not sent' && /interrupted|did not start/.test(el('notice').textContent) && JSON.stringify(connection.state)===before,fault);
      ok(!el('content').inert && !el('autoeq').inert && !button('Activate USER1').disabled && el('soundStop').hidden,fault+' leaves controls off');
      fake[fault]=null;
    }
    // USB only controls stay off and say why.
    await start();
    const volume=group('Output & device');
    ok(button('Set volume',volume).disabled && field('Volume (dB)',volume).disabled && volume.textContent.includes('Use the volume buttons on your device.'),'Volume');
    ok(button('Mute DAC').disabled && button('Check compatibility').disabled && el('watch').disabled && el('stack').disabled,'USB only');
    ok(document.querySelectorAll('.soundReason').length===3,'Reasons');
    const off=[...editor().querySelectorAll('input,select,button')].filter(n=>n.disabled && !n.closest('[data-usb]') && !n.closest('#micPanel'));
    ok(off.every(n=>n.closest('details').querySelector('summary').textContent.startsWith('LAB 24') || n.closest('#listening') ||
      n.closest('details').querySelector('summary').textContent.startsWith('Custom spatial')),'Also disabled: '+off.map(n=>n.textContent));
    // An uncovered boost is refused before anything plays.
    await start('USER1',s=>Object.assign(s.profiles.USER1.profile,{eq:false,preamp_db:0,bands:[{kind:'PK',hz:1000,q:1,db:3}]}));
    frames=null;button('Turn EQ on',group('Equalizer')).click();await idle();
    ok(!frames && el('notice').textContent.includes('Lower the preamp'),'Loud EQ');
    // Backups need a real answer from the DAC.
    await start();saved.length=0;el('backup').click();await idle();
    ok(!saved.length && el('notice').textContent.includes('Read from DAC first'),'Backup without Read');
    await start('USER1',s=>{s.discovery.read='now';});el('backup').click();await idle();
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
    await start('USER2',s=>{s.discovery.features=0;delete s.health.microphone;});
    ok(!el('soundOld').hidden && el('soundstage').querySelector('[data-mode="6"]').disabled && !el('soundstage').querySelector('[data-mode="3"]').disabled &&
      el('resetAll').disabled && button('Rename',group('Profile name')).disabled,'Older firmware');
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
