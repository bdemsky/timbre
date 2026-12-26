// SPDX-License-Identifier: Apache-2.0
// Commands for include/timbre/phone.h. Each returns a list of frames.
const PHONE_MODES=['Dry','30° speakers','Panorama 3D'];
const phoneCommands={
  select:slot=>[[0xa1,1,slot]],
  save:slot=>[[0xa1,11,slot]], // needs PHONE_FEATURES 2
  eqEnable:on=>[[0xa1,2,on?1:0]],
  listen:(slot,mode)=>[[0xa1,3,slot,mode]],
  read:nonce=>[[0xa1,5,nonce]],
  // The rest needs PHONE_FEATURES 1. The first six are the USB edits.
  renderer:(slot,values)=>[[0xa1,6,21,slot,...values]],
  listening:(slot,values)=>[[0xa1,6,19,slot,...values]],
  name:(slot,name)=>[[0xa1,6,15,slot,...new TextEncoder().encode(name)]],
  personal(slot,bands) {
    const bytes=bands.flatMap(([hz,q,gain])=>[hz&255,hz>>8,q,gain&255]);
    while(bytes.length && !bytes.slice(-4).some(Boolean)) bytes.length-=4;
    return [[0xa1,6,23,slot,...bytes]];
  },
  // Pairs of bit and value, in order of bit. Several fit in one message.
  globals(fields) {
    const mask=fields.reduce((m,[bit])=>m|1<<bit,0);
    return [[0xa1,6,16,1,mask&255,mask>>8,...fields.map(f=>f[1])]];
  },
  preferences:fields=>[[0xa1,6,14,1,fields.reduce((m,[bit])=>m|1<<bit,0),...fields.map(f=>f[1])]],
  eqSlot:(slot,on)=>[[0xa1,7,slot,on?1:0]],
  // Without keep, the older stereo switch and crossfeed are replaced too.
  scene(slot,profile,keep=false) {
    const on=profile.scene?.enabled, raw=encodeProfile({...profile,scene:on?profile.scene:null,eq:false,preamp_db:0,bands:[]});
    const data=[...(keep?[128,0,0]:[raw[1],raw[4],raw[5]]),...(on?raw.slice(68):[])];
    const crc=linkCRC([slot,...data]), part=(k,bytes)=>[0xa1,8,slot|k<<4,crc>>8,crc&255,...bytes];
    return on?[part(0,data.slice(0,27)),part(1,data.slice(27))]:[part(0,data)];
  },
  reset:()=>[[0xa1,9,82,69,83,69,84]],
  microphone:on=>[[0xa1,10,0,on?1:0]],
  microphoneGain:steps=>[[0xa1,10,1,steps]],
  eq(slot,profile,transfer) {
    const on=profile.eq!==false, raw=encodeEQ(new Uint8Array(102),{...profile,eq:on});
    if(on && profile.bands.some(b=>b.db+profile.preamp_db>0)) throw Error('Lower the preamp to cover the largest boost.');
    const n=raw[0], part=(k,from,to)=>[0xa1,4,slot|k<<4,transfer,...(k?[]:[n|(on?0:128),raw[2],raw[3]]),...raw.slice(8+6*from,8+6*to)];
    const frames=[part(0,0,Math.min(n,3))];
    if(n>3) frames.push(part(1,3,Math.min(n,7)));
    if(n>7) frames.push(part(2,7,n));
    return frames;
  },
};
// One buffer with every frame, the whole list sent twice.
function phoneSound(frames,rate,level=.05,repeats=2) {
  const all=Array(repeats).fill(frames).flat().map(f=>linkSound(f,rate,level));
  const out=new Float32Array(all.reduce((n,s)=>n+s.length,0));
  let at=0;
  for(const s of all) { out.set(s,at); at+=s.length; }
  return out;
}
// Time on air, the same sum as linkSound.
const phoneSeconds=(frames,repeats=2)=>repeats*frames.reduce((t,f)=>t+.17+.004*(48+16*(f.length+2))+.002*(f.length+2),0);
