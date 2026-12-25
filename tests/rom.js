// SPDX-License-Identifier: GPL-3.0-only
// Installer against a simulated downloader and flash. No device access.
'use strict';
const fs=require('node:fs'), assert=require('node:assert/strict');
const pin=fs.readFileSync('host/flash.py','utf8').match(/RECOVERY_SHA256 = '([a-f0-9]{64})'/)[1];
const source=fs.readFileSync('web/rom.js','utf8').replace('__RECOVERY_SHA256__',pin)
  .replace('__TIMBRE_PIN__',fs.readFileSync('release/Timbre.bin.sha256','utf8').slice(0,64))
  .replace('__TIMBRE_PROGRAM__',fs.readFileSync('release/Timbre.bin').toString('base64'));
// The packaged page must contain exactly this code.
assert(fs.readFileSync('docs/flash.html','utf8').includes(source));
assert(!fs.readFileSync('docs/index.html','utf8').includes('bundledProgram'));
const {RomSession,installProgram,romExchange,stockEntry,crc32,STOCK,FLASH,sha256,changedSectors}=
  Function('requireOK',source+';return {RomSession,installProgram,romExchange,stockEntry,crc32,STOCK,FLASH,sha256,changedSectors}')
  ((ok,text)=>{if(!ok) throw Error(text);});
const hex=a=>Buffer.from(a).toString('hex');
const timbre=new Uint8Array(fs.readFileSync(process.argv[2] || 'release/Timbre.bin'));
function resum(p) {
  const v=new DataView(p.buffer);
  v.setUint32(44,0,true);
  v.setUint32(44,p.reduce((a,b)=>a+b,0),true);
  return p;
}
// A synthetic original program. Real FiiO code is never part of the tests.
function original() {
  const p=new Uint8Array(0x20000).map((_,i)=>i*7&255), v=new DataView(p.buffer);
  p.set(timbre.subarray(0,96));
  v.setUint32(0,0x1234567,true);
  v.setUint32(12,0x4f414d01,true);
  v.setUint32(20,FLASH.base+96,true);
  v.setUint32(24,FLASH.base+112,true);
  v.setUint32(40,p.length,true);
  p.set(Buffer.from('Jan  1 2026\0'),96);
  p.set(Buffer.from('00:00:00\0'),112);
  return resum(p);
}
function chipWith(program,tail=1) {
  const c=new Uint8Array(FLASH.size).fill(255);
  c.set(program);
  for(let i=0x36000;i<c.length;i++) c[i]=i*13+tail&255;
  return c;
}
class Mock {
  constructor(chip) { this.chip=chip.slice(); this.log=[]; this.count=0; this.erased=[]; this.fault=()=>{}; this.ended=false; }
  exchange=async q=>{
    assert.equal(q.length,512);
    const v=new DataView(q.buffer), n=v.getUint16(8,true), op=q[4], body=q.slice(14,14+n);
    assert(q[5]===1 && q[6]===0 && q[7]===(op===0x10?1:0) && v.getUint32(10,true)===crc32(q.subarray(0,10)));
    assert(!n || v.getUint32(14+n,true)===crc32(body));
    assert(q.subarray(n?18+n:14).every(b=>!b));
    this.log.push(op);
    const step=++this.count, b=new DataView(body.buffer);
    let out=new Uint8Array(0);
    const act=this.fault({op,step,mock:this,body}) || {};
    if(act.before) throw Error(act.before);
    if(op===0x10) { out=new Uint8Array(44); new DataView(out.buffer).setUint32(40,this.processor ?? 0x49014480,true); }
    else if(op===0x25) { out=new Uint8Array(4); new DataView(out.buffer).setUint32(0,this.flash ?? 0xc86516,true); }
    else if(op===0x22) {
      assert(n===16 && b.getUint32(0,true)===0x48000000 && b.getUint32(4,true)===0x40000 && b.getUint32(8,true)===256 && !b.getUint32(12,true));
      this.read=0;
    } else if(op===0x23) { assert(!n && this.read<FLASH.size); out=this.chip.slice(this.read,this.read+=256); if(act.flip) out[9]^=1; }
    else if(op===0x20) {
      const at=b.getUint32(0,true)-0x48000000;
      assert(n===16 && at%4096===0 && b.getUint32(4,true)===0x1000 && b.getUint32(8,true)===256 && !b.getUint32(12,true));
      assert(at<0x36000,'protected sector erased');
      this.chip.fill(255,at,at+4096);
      this.at=at; this.end=at+4096;
      this.erased.push(at/4096);
    } else if(op===0x21) {
      assert(n===256 && this.at<this.end);
      this.chip.set(act.damage?body.map(x=>x^4):body,this.at);
      this.at+=256;
      out=new Uint8Array(act.empty?0:4);
      if(act.status) out[0]=act.status;
    } else if(op===0x24) this.ended=true;
    else assert.fail('unknown operation');
    if(act.after) throw Error(act.after);
    const a=new Uint8Array(512), w=new DataView(a.buffer);
    a.set([0x42,0x55,0x58,0x58,act.op ?? op,2,0,0]);
    w.setUint16(8,out.length,true);
    w.setUint32(10,crc32(a.subarray(0,10)),true);
    a.set(out,14);
    if(out.length) w.setUint32(14+out.length,crc32(out),true);
    if(act.header) a[7]^=1;
    if(act.payload) a[15]^=1;
    return act.short?a.slice(0,act.short):a;
  };
}
async function run(chip,image,{fault,repair,save=async()=>true,approve=async()=>true,setup}={}) {
  const mock=new Mock(chip), pauses=[];
  if(fault) mock.fault=fault;
  setup?.(mock);
  let result, error, saved;
  try {
    result=await installProgram(mock.exchange,{image,repair,approve,pause:async ms=>{pauses.push(ms);},
      saveBackup:async(bytes,installed)=>{saved=bytes;return save(bytes,installed);}});
  } catch(e) { error=e; assert(e.state,e.stack); }
  return {mock,result,error,saved,pauses};
}
const writes=m=>m.log.filter(op=>op===0x20 || op===0x21).length;
(async()=>{
  // Published packet vectors.
  const vector=(q,head,body)=>{
    const n=q[8]|q[9]<<8;
    assert.equal(hex(q.subarray(0,14)),head);
    assert.equal(n?hex(q.subarray(14+n,18+n)):'absent',body);
  };
  assert.equal(crc32(Buffer.from('123456789')),0xcbf43926);
  vector(RomSession.request(0x10,[],1),'425558581001000100006db58de8','absent');
  vector(RomSession.request(0x25),'425558582501000000004449f8bd','absent');
  vector(RomSession.request(0x22,RomSession.region(0,FLASH.size)),'42555858220100001000ad6b3fea','5da2a9a4');
  vector(RomSession.request(0x23),'4255585823010000000059aaa16b','absent');
  vector(RomSession.request(0x20,RomSession.region(0x1000,0x1000)),'42555858200100001000a6caf7a7','a359d647');
  vector(RomSession.request(0x21,Uint8Array.from({length:256},(_,i)=>i)),'42555858210100000001c43b6e51','738c0529');
  vector(RomSession.request(0x24),'42555858240100000000e19aa476','absent');
  const sent=[];
  await stockEntry({sendReport:async(id,data)=>{sent.push(id,...data);}});
  assert.equal(hex(sent),'4b01ff'+'00'.repeat(61));
  // A read-only session cannot create a destructive request.
  for(const op of [0x20,0x21]) {
    let calls=0;
    await assert.rejects(new RomSession(async()=>{++calls;}).call(op,new Uint8Array(16)),/read only/);
    assert.equal(calls,0);
  }
  const old=original();
  STOCK[await sha256(old)]='test original';
  const chip=chipWith(old), goal=chipWith(timbre);
  {
    const {mock,result,saved,pauses}=await run(chip,timbre);
    assert.equal(result.state,'installed');
    assert.deepEqual(mock.chip,goal);
    assert.deepEqual(saved,chip);
    assert(mock.ended && mock.erased.at(-1)===0 && mock.erased.slice(0,-1).every((v,i,a)=>v && (!i || v>a[i-1])));
    assert.deepEqual([...mock.erased].sort((a,b)=>a-b),changedSectors(chip,goal));
    assert.equal(pauses.filter(ms=>ms===300).length,mock.erased.length);
    // And back to the original, then again with nothing to do.
    const back=await run(mock.chip,old);
    assert.deepEqual(back.mock.chip,chip);
    const same=await run(goal,timbre);
    assert(same.result.state==='current' && !writes(same.mock) && same.mock.ended && !same.saved);
  }
  console.log('PASS: published packet vectors, install, return to original and no-op');
  const untouched=async(name,options,image=timbre,start=chip)=>{
    const {mock,error}=await run(start,image,options);
    assert(error?.state==='untouched',name);
    assert(!writes(mock) && !mock.ended,name);
    assert.deepEqual(mock.chip,start,name);
  };
  const at=(op,nth,act)=>{let n=0; return x=>x.op===op && ++n===nth?act:undefined;};
  await untouched('processor',{setup:m=>{m.processor=1;}});
  await untouched('flash',{setup:m=>{m.flash=1;}});
  await untouched('divergent reads',{fault:at(0x23,1500,{flip:1})});
  for(const act of [{short:13},{short:200},{header:1},{payload:1},{op:0x25},{after:'lost'},{before:'lost'}])
    await untouched('read '+JSON.stringify(act),{fault:at(0x23,700,act)});
  await untouched('backup refused',{save:async()=>false});
  await untouched('backup failed',{save:async()=>{throw Error('disk');}});
  await untouched('declined',{approve:async()=>false});
  const broken=timbre.slice(); broken[5000]^=1;
  await untouched('damaged file',{},broken);
  const entry=timbre.slice(); entry[100]^=1;
  await untouched('changed recovery code',{},resum(entry));
  const other=original(); other[9000]^=1;
  await untouched('unknown original as target',{},resum(other));
  await untouched('unknown installed program',{},timbre,chipWith(other));
  console.log('PASS: wrong chip, damaged replies, bad files, unknown firmware and failed backups change nothing');
  // Any single failure during writing ends installed-and-verified or restored.
  const total=(await run(chip,timbre)).mock.log.filter(op=>op===0x21).length;
  const faults=[];
  for(const nth of [1,16,17,Math.floor(total/2),total])
    for(const act of [{after:'lost'},{before:'lost'},{status:1},{empty:1},{damage:1},{payload:1},{op:0x23}]) faults.push([0x21,nth,act]);
  const erases=changedSectors(chip,goal).length;
  for(const nth of [1,2,erases]) for(const act of [{after:'lost'},{before:'lost'},{header:1}]) faults.push([0x20,nth,act]);
  for(const act of [{flip:1},{after:'lost'}]) faults.push([0x23,2048+500,act]);
  for(const [op,nth,act] of faults) {
    const {mock,error}=await run(chip,timbre,{fault:at(op,nth,act)});
    assert.equal(error?.state,'restored',op+' '+nth+' '+JSON.stringify(act));
    assert.deepEqual(mock.chip,chip);
    assert(!mock.ended);
  }
  console.log('PASS: '+faults.length+' single failures while writing restore the previous firmware');
  {
    const lost=await run(chip,timbre,{fault:at(0x24,1,{after:'gone'})});
    assert(lost.result.state==='installed' && !lost.result.restarted);
    let dead=false;
    const cut=await run(chip,timbre,{fault:x=>{dead||=x.op===0x21 && x.step>2500; return dead?{before:'unplugged'}:undefined;}});
    assert.equal(cut.error.state,'incomplete');
    assert.deepEqual(cut.mock.chip.slice(0x36000),chip.slice(0x36000));
    // Recovery of that half-written DAC needs its own backup.
    await untouched('damaged without backup',{},timbre,cut.mock.chip);
    await untouched('other DAC backup',{repair:chipWith(old,2)},timbre,cut.mock.chip);
    const fixed=await run(cut.mock.chip,timbre,{repair:chip});
    assert(fixed.result.state==='installed');
    assert.deepEqual(fixed.mock.chip,goal);
    // Settings saved after that backup do not prevent the repair.
    const newer=cut.mock.chip.slice();
    newer.fill(0x5a,0x36100,0x37200);
    const kept=await run(newer,timbre,{repair:chip});
    assert(kept.result.state==='installed');
    assert.deepEqual(kept.mock.chip.slice(0,0x36000),goal.slice(0,0x36000));
    assert.deepEqual(kept.mock.chip.slice(0x36000),newer.slice(0x36000));
  }
  console.log('PASS: lost restart reply, unplugged DAC and repair from its own backup');
  {
    let listener;
    const device={addEventListener:(_,f)=>{listener=f;},removeEventListener(){},sendReport:async(id,q)=>{
      assert(id===0 && q.length===512);
      device.count=(device.count||0)+1;
      if(device.mode!=='silent') queueMicrotask(()=>listener({data:new DataView(new Uint8Array(512).fill(device.count).buffer)}));
    }};
    const exchange=romExchange(device,{sendMs:50,replyMs:50});
    const q=new Uint8Array(512);
    assert.equal((await exchange(q))[0],1);
    device.mode='silent';
    await assert.rejects(exchange(q),/did not answer/);
    listener({data:new DataView(new ArrayBuffer(512))});
    device.mode='';
    await assert.rejects(exchange(q),/Unexpected data/);
  }
  console.log('PASS: WebHID transport timeout and late replies');
})().catch(e=>{console.error(e);process.exitCode=1;});
