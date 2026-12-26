// SPDX-License-Identifier: Apache-2.0
// Read the settings back by sound. The DAC answers in its microphone stream,
// see firmware/src/reply.c. Nothing recorded is kept or leaves the page.
const READ_PARTS=16, READ_BYTES=40, READ_BAUD=2000;
class ReplyDecoder {
  constructor(rate,nonce) {
    Object.assign(this,{rate,nonce,record:new Uint8Array(512),have:0,seen:0});
    this.bit=rate/READ_BAUD;
    this.span=Math.ceil(this.bit*8*READ_BYTES)+4;
    this.rest=new Float32Array(0);
    this.zeros=0;
    this.sums=Array.from({length:READ_PARTS},()=>[]);
  }
  // A browser short of samples fills in with exact silence, which splits a
  // frame. The tones never rest that long, so closing the gap mends it.
  mend(chunk) {
    const out=new Float32Array(this.zeros+chunk.length);
    let n=0;
    for(const v of chunk) {
      if(v===0) {++this.zeros;continue;}
      if(this.zeros<32) n+=this.zeros;
      this.zeros=0;
      out[n++]=v;
    }
    return out.subarray(0,n);
  }
  get complete() { return this.have===(1<<READ_PARTS)-1; }
  // Overlapping stretches, so a frame across two chunks is found whole.
  push(chunk) {
    chunk=this.mend(chunk);
    const x=new Float32Array(this.rest.length+chunk.length);
    x.set(this.rest); x.set(chunk,this.rest.length);
    if(x.length<this.span*2) {this.rest=x;return this.complete;}
    this.scan(x);
    this.rest=x.slice(x.length-this.span);
    return this.complete;
  }
  scan(x) {
    // Running sums make the strength of a tone over any bit cheap.
    const sums=[4000,6000].map(hz=>{
      const c=new Float64Array(x.length+1), s=new Float64Array(x.length+1), w=2*Math.PI*hz/this.rate;
      for(let i=0;i<x.length;i++) {c[i+1]=c[i]+x[i]*Math.cos(w*i);s[i+1]=s[i]+x[i]*Math.sin(w*i);}
      return [c,s];
    });
    const n=Math.round(this.bit), soft=new Float32Array(x.length), raw=new Float32Array(x.length);
    const size=([c,s],i)=>Math.hypot(c[i+n]-c[i],s[i+n]-s[i]);
    for(let i=0;i+n<=x.length;i++) {
      const zero=size(sums[0],i), one=size(sums[1],i);
      raw[i]=one-zero;
      soft[i]=zero+one>1e-6?(one-zero)/(one+zero):0;
    }
    const at=(start,bit)=>soft[start+Math.round(bit*this.bit)];
    const score=start=>{
      let total=0;
      for(let k=0;k<32;k++) {
        const v=at(start,k)*(0x1acffc1d>>>(31-k)&1?1:-1);
        if(v<0 && k>8 && total<k/2) return 0;
        total+=v;
      }
      return total;
    };
    for(let i=0;i+this.span<=x.length;i++) {
      let best=score(i);
      if(best<20) continue;
      let start=i;
      for(let j=i+1;j<i+n && j+this.span<=x.length;j++) {const v=score(j);if(v>best) {best=v;start=j;}}
      // The best offset can be shared by its neighbours after resampling.
      const found=[0,1,-1,2,-2].some(d=>start+d>=0 && this.frame(at,start+d));
      if(!found) this.combine(raw,start);
      i=start+(found?Math.floor(this.bit*8*READ_BYTES)-n:n);
    }
  }
  // A damaged frame still helps. Add its strengths, bit by bit, to the other
  // passes of the same part. Damage rarely hits the same bit twice.
  combine(raw,start) {
    const v=new Float32Array(8*READ_BYTES);
    for(let k=0;k<v.length;k++) v[k]=raw[start+Math.round(k*this.bit)];
    const typical=[...v].map(Math.abs).sort((a,b)=>a-b)[v.length>>1];
    if(!(typical>0)) return;
    for(let k=0;k<v.length;k++) v[k]=Math.max(-1,Math.min(1,v[k]/typical));
    let best=0, part=-1;
    for(let p=0;p<READ_PARTS;p++) {
      let fit=0;
      for(let k=0;k<16;k++) fit+=v[32+k]*((this.nonce<<8|p)>>>(15-k)&1?1:-1);
      if(fit>best) {best=fit;part=p;}
    }
    if(best<11 || this.have>>part&1) return;
    const sum=(...all)=>this.frame((_,k)=>all.reduce((t,a)=>t+a[k],0),0);
    const old=this.sums[part];
    old.push(v);
    if(old.length>3) old.shift();
    for(const other of old.slice(0,-1)) if(sum(other,v)) return;
    if(old.length===3) sum(...old);
  }
  frame(at,start) {
    const b=new Uint8Array(READ_BYTES);
    for(let k=0;k<8*READ_BYTES;k++) if(at(start,k)>0) b[k>>3]|=128>>(k&7);
    let crc=0xffff;
    for(const v of b.subarray(4,38)) {
      crc^=v<<8;
      for(let k=0;k<8;k++) crc=(crc&0x8000?crc<<1^0x1021:crc<<1)&0xffff;
    }
    if(crc!==(b[38]<<8|b[39]) || b[4]!==this.nonce || b[5]>=READ_PARTS) return false;
    ++this.seen;
    this.record.set(b.subarray(6,38),32*b[5]);
    this.have|=1<<b[5];
    return true;
  }
}
// The page state for one complete answer.
function replyState(bytes) {
  const p=bytes.subarray(0,488), live=bytes.subarray(488);
  requireOK(word(p,484)===0x454e4f44 && settingsCRC(p)===word(p,480) && p[332]===1 && p[8]>=1 && p[8]<=3 && live[0]===1,
    'The answer uses a format this page does not know.');
  const next=soundDefaults(), read=recordSnapshot(p);
  Object.assign(next.settings,read.settings);
  const loss=live[1];
  Object.assign(next.health,{filter:p[479],genre:live[5],host_loss:loss,host_muted:!!live[2],gain:live[3],
    active_range:live[4],rate:word(live,8),running:!!word(live,8),active_filter:live[12]?live[12]-1:null,
    active_class_ab:live[13]?live[13]-1:null,preference_available:live[14],range_mask:live[15]});
  next.discovery.features=live[16];
  next.discovery.timbre=live[16]>1?[...live.slice(20,23)].join('.'):null;
  if(live[18]) next.health.commanded_dre=live[18]-1;
  const mic=live[17], has=bit=>!!(mic>>bit&1);
  if(live[16]) Object.assign(next.health.microphone,{requested:has(0),valid:has(1),detected:has(2),checking:has(3),
    available:has(4),refused:has(5),requested_gain_db:-1.5*live[6]});
  else delete next.health.microphone;
  const h=next.health;
  h.preference_verified=(h.active_filter===h.filter?32:0)|(h.active_class_ab===next.settings.class_ab?8:0);
  next.discovery.uac=live[7]===1?1:2;
  for(const slot of userSlots) {
    const {wire,...profile}=read.profiles[slot];
    Object.assign(next.profiles[slot],profile,{renderer:{...next.profiles[slot].renderer,...profile.renderer,
      selected:profile.renderer.selected ?? 'off',bank:1}});
  }
  // The answer says that something changed, not what was there before.
  next.health.changed=live[16]>1?!!live[19]:null;
  next.saved=next.health.changed?null:profileCopy(next);
  next.discovery.read=new Date().toLocaleTimeString();
  return next;
}
// Without a headset the DAC first offers no microphone. A request then makes
// it reconnect with one, and the page asks again.
const dacNamed=d=>/melody/i.test(d.label);
let dacInput=null; // iOS may name it only "Headset Microphone"
async function audioInputs() {
  return (await navigator.mediaDevices.enumerateDevices()).filter(d=>d.kind==='audioinput');
}
// Labels are only visible after the first permission.
async function openDACInput(deviceId=dacInput) {
  const open=id=>navigator.mediaDevices.getUserMedia({audio:{echoCancellation:false,noiseSuppression:false,
    autoGainControl:false,channelCount:1,...(id?{deviceId:{exact:id}}:{})}});
  if(deviceId) try { return await open(deviceId); } catch(e) { if(e.name!=='OverconstrainedError') throw e; }
  const stream=await open();
  if(dacNamed(stream.getAudioTracks()[0])) return stream;
  const dac=(await audioInputs()).find(dacNamed);
  if(!dac) return stream;
  for(const t of stream.getTracks()) t.stop();
  return open(dac.deviceId);
}
function inputError(e) {
  return Error(e.name==='NotAllowedError'?'Allow the microphone to read from the DAC.':
    e.name==='NotFoundError'?'No microphone found.':e.message);
}
async function closeAudio(context,stream) {
  for(const t of stream?.getTracks() ?? []) t.stop();
  try { if(context) await Promise.race([context.close(),soundWait(1000)]); }
  catch { /* The next request opens a new one. */ }
}
// The microphone that was not there before, or null after ten seconds.
function newInput(before) {
  const devices=navigator.mediaDevices, known=new Set(before.map(d=>d.deviceId));
  return new Promise(done=>{
    const finish=found=>{
      clearInterval(poll);clearTimeout(limit);
      devices.removeEventListener?.('devicechange',look);
      done(found);
    };
    const look=async()=>{
      const now=await audioInputs().catch(()=>[]);
      const found=now.find(dacNamed) ?? now.find(d=>d.deviceId && !known.has(d.deviceId)) ??
        (now.length>before.length?now.at(-1):null);
      if(found) finish(found);
    };
    const poll=setInterval(look,500), limit=setTimeout(()=>finish(null),10000);
    devices.addEventListener?.('devicechange',look);
  });
}
// Safari may start audio or the microphone only inside a tap. Try without
// one first. The tap handler itself must open both, before any wait.
async function reopenAudio(found,progress) {
  const open=async()=>{
    let stream=null;
    const context=new AudioContext();
    try {
      context.resume().catch(()=>{});
      stream=await openDACInput(found?.deviceId);
      await Promise.race([context.resume(),soundWait(2000)]);
      if(context.state!=='running') throw new DOMException('The browser did not start audio.','InvalidStateError');
      return {context,stream};
    } catch(e) { await closeAudio(context,stream); throw e; }
  };
  try { return await open(); }
  catch(e) { if(e.name!=='NotAllowedError' && e.name!=='InvalidStateError') throw inputError(e); }
  progress('Tap to continue');
  try {
    return await new Promise((ok,fail)=>soundButton('Tap to continue',()=>{
      progress('Asking the DAC again');
      open().then(ok,fail);
    }));
  } catch(e) { throw inputError(e); }
}
function soundButton(text,action) {
  const b=el('soundAgain');
  b.hidden=!text;
  b.textContent=text;
  b.onclick=()=>{b.hidden=true;action();};
}
// One request, sent twice in one sound. Unless the DAC is known to have a
// microphone, stop listening early when no answer begins.
async function askDAC(context,stream,certain,progress) {
  const nonce=Math.floor(Math.random()*256), decoder=new ReplyDecoder(context.sampleRate,nonce);
  let node=null, heard=()=>{};
  const done=new Promise(ok=>{heard=ok;});
  try {
    if(stream) {
      node=context.createScriptProcessor(4096,1,1);
      node.onaudioprocess=e=>{
        const got=decoder.push(e.inputBuffer.getChannelData(0));
        if(decoder.seen) progress('Reading · '+[...Array(READ_PARTS).keys()].filter(i=>decoder.have>>i&1).length+' of '+READ_PARTS);
        if(got) heard();
      };
      context.createMediaStreamSource(stream).connect(node);
      node.connect(context.destination); // silent, but keeps the node running
    }
    const sound=phoneSound(phoneCommands.read(nonce),context.sampleRate,Number(el('soundLevel').value));
    const buffer=context.createBuffer(1,sound.length,context.sampleRate), source=context.createBufferSource();
    buffer.copyToChannel(sound,0);
    source.buffer=buffer;
    source.connect(context.destination);
    source.start();
    progress(certain?'Asking the DAC':'Asking the DAC. It may reconnect to turn on its microphone.');
    // About 1.5 s to ask and 2.6 s for each of three passes.
    const first=stream?2500:500, all=9500;
    await Promise.race([done,soundWait(buffer.duration*1000+(certain?all:first))]);
    if(!certain && decoder.seen) await Promise.race([done,soundWait(all-first)]);
  } finally { if(node) node.onaudioprocess=null; }
  return decoder;
}
async function readByAudio(link,progress) {
  let context=null, stream=null;
  try {
    if(navigator.audioSession) navigator.audioSession.type='play-and-record';
    context=new AudioContext(); // inside the tap, before any wait
    context.resume().catch(()=>{});
    requireOK(navigator.mediaDevices?.getUserMedia,'This browser cannot use a microphone here.');
    progress('Waiting for microphone permission');
    try { stream=await openDACInput(); }
    // A computer may have no microphone at all until the DAC adds one.
    catch(e) { if(e.name!=='NotFoundError') throw inputError(e); }
    await Promise.race([context.resume(),soundWait(2000)]);
    requireOK(context.state==='running','The browser did not start audio. Try again.');
    const before=await audioInputs();
    let found=before.find(d=>dacNamed(d) || (dacInput && d.deviceId===dacInput)) ?? null;
    let decoder=await askDAC(context,stream,!!found,progress);
    if(!found && !decoder.seen) {
      progress('The DAC is turning on its microphone and reconnecting. Music cuts out briefly.');
      await closeAudio(context,stream);
      context=stream=null;
      found=await newInput(before);
      await soundWait(1500); // until the browser plays through the DAC again
      ({context,stream}=await reopenAudio(found,progress));
      await soundWait(500);
      decoder=await askDAC(context,stream,!!found,progress);
      if(decoder.seen && found) dacInput=found.deviceId || null;
    }
    requireOK(decoder.complete,decoder.seen?'Only part of the answer arrived. Try again.':
      found?'No answer. Check that sound comes out of the DAC, then try again.':
      'The microphone of the DAC did not appear. Check that sound comes out of the DAC, then try again. '+
      'If that fails, unplug the DAC and plug it in again. Older DAC firmware needs a headset with a microphone.');
    link.state=replyState(decoder.record);
    return link.snapshot();
  } finally {
    await closeAudio(context,stream);
    try { if(navigator.audioSession) navigator.audioSession.type='auto'; } catch { /* Not needed to go on. */ }
  }
}
async function soundRead() {
  const link=connection;
  if(!link?.sound || busy) return;
  lock(true);issue('');soundButton('');
  el('soundRead').disabled=true;
  try {
    const next=await readByAudio(link,text=>{el('state').textContent=text;});
    if(link!==connection) return;
    show(next);
    say('Read from the DAC.');
  } catch(e) {
    if(link===connection) {el('state').textContent='Not read';issue(e.message);soundButton('Try again',soundRead);}
  } finally {el('soundRead').disabled=false;lock(false);}
}
el('soundRead').onclick=soundRead;
