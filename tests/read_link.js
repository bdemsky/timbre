// SPDX-License-Identifier: Apache-2.0
// The page asks, the firmware answers, the page decodes. PATH_TO_TEST_PHONE
'use strict';
const fs=require('fs'), assert=require('assert'), {execFileSync}=require('child_process');
const html=fs.readFileSync('docs/index.html','utf8');
const script=html.slice(html.lastIndexOf('<script>')+8,html.lastIndexOf('</script>'));
// Everything except the page itself, which needs a browser.
const app=script.indexOf("const el = id =>"), sound=script.indexOf('// Sound transport for browsers');
assert(app>0 && sound>app);
const el=()=>({});
const page=Function('el','navigator','busy',script.slice(0,app)+script.slice(sound)+
  '\nreturn {phoneCommands,phoneSound,ReplyDecoder,replyState};')(el,{hid:{}},false);
function resample(x,from,to) {
  if(from===to) return x;
  const out=new Float32Array(Math.floor(x.length*to/from)-32);
  const cut=Math.min(1,to/from);
  for(let i=0;i<out.length;i++) {
    const at=i*from/to;let v=0;
    for(let k=Math.floor(at)-15;k<=Math.floor(at)+16;k++) {
      const d=at-k, s=d?Math.sin(Math.PI*d*cut)/(Math.PI*d):cut;
      v+=(x[k]??0)*s*(.5+.5*Math.cos(Math.PI*d/17));
    }
    out[i]=v;
  }
  return out;
}
function run(name,play,mic,rate,spoil=x=>x) {
  const ask=page.phoneSound(page.phoneCommands.read(200),play);
  const pcm=Buffer.alloc(ask.length*2);
  ask.forEach((v,i)=>pcm.writeInt16LE(Math.round(v*32767),2*i));
  const raw=execFileSync(process.argv[2],[String(play),String(mic)],{input:pcm,maxBuffer:1<<26});
  const heard=new Float32Array(raw.length/2);
  for(let i=0;i<heard.length;i++) heard[i]=raw.readInt16LE(2*i)/32768;
  const x=spoil(resample(heard,mic,rate)), decoder=new page.ReplyDecoder(rate,200);
  let at=0;
  while(at<x.length && !decoder.push(x.subarray(at,at+4096))) at+=4096;
  assert(decoder.complete,name+' incomplete '+decoder.have.toString(2));
  const s=page.replyState(decoder.record);
  assert.deepEqual([s.settings.selected,s.settings.dre,s.settings.balance,s.health.filter,s.health.active_filter,s.health.genre,
    s.health.gain,s.health.active_range,s.health.host_loss,s.health.host_muted,s.health.rate],[2,1,9,3,1,2,1,2,31,false,play]);
  assert.deepEqual(s.profiles.USER2.profile.bands.map(b=>[b.kind,b.hz,b.db]),[['PK',1000,6]]);
  assert.equal(s.profiles.USER3.name,'QUIET');
  assert.equal(s.profiles.USER3.renderer.strength,100);
  const wrong=new page.ReplyDecoder(rate,201);
  wrong.push(x.subarray(0,rate*3));
  assert.equal(wrong.seen,0);
  console.log('PASS: '+name+', read in '+(at/rate).toFixed(1)+' s');
}
let seed=5;
const noise=()=>(seed=(seed*1103515245+12345)&0x7fffffff)/0x40000000-1;
run('settings read back, 48 kHz',48000,48000,48000);
run('44.1 kHz microphone, 48 kHz page',48000,44100,48000);
run('48 kHz microphone, 44.1 kHz page',44100,48000,44100);
run('quiet input with noise',48000,48000,48000,x=>x.map(v=>v*.05+noise()*.002));
run('gaps in two passes',48000,48000,48000,x=>x.map((v,i)=>i%48000<700 && i<240000?0:v));
// macOS reads old memory at the end of a block when the DAC is late.
let r=9;
const rnd=()=>(r=(r*1103515245+12345)&0x7fffffff)/0x80000000;
run('old data at a third of block ends',48000,48000,48000,x=>{
  const out=new Float32Array(x.length+20000);
  out.set(x);
  for(let end=512;end<=x.length;end+=512) if(rnd()<.35) {
    const quiet=rnd()<.5;
    for(let i=end-5-Math.floor(rnd()*26);i<end;i++) out[i]=quiet?.0002:x[i-16384]??0;
  }
  return out;
});
