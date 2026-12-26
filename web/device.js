// SPDX-License-Identifier: Apache-2.0
// WebHID delivers the numbered report ID separately. The OMEL offsets in
// this module include that ID, just as in the firmware's USB report buffer.
'use strict';
const memory = new WebAssembly.Memory({initial:2});
const wasm = new WebAssembly.Instance(new WebAssembly.Module(
  Uint8Array.from(atob('__WASM__'),c=>c.charCodeAt(0))),{env:{__linear_memory:memory,
    __indirect_function_table:new WebAssembly.Table({initial:1,element:'anyfunc'})}}).exports;
const scratch = new Uint8Array(memory.buffer,1024,102);
function requireOK(ok,message='Unexpected Melody reply') { if (!ok) throw Error(message); }
const view = a=>new DataView(a.buffer,a.byteOffset,a.byteLength);
const word = (a,i)=>view(a).getUint32(i,true);
const same = (a,b)=>a.length===b.length && a.every((v,i)=>v===b[i]);
async function checkBankBackup(file,banks) {
  const offset=file.size===0x40000 ? 0x36000 : 0;
  requireOK(offset || file.size===8192,'Choose an 8 KiB bank pair or a 256 KiB flash backup.');
  const pair=new Uint8Array(await file.slice(offset,offset+8192).arrayBuffer());
  requireOK(pair.length===8192,'Incomplete bank backup.');
  // Private scratch, disjoint from the report, settings and EQ buffers.
  const sector=new Uint8Array(memory.buffer,49152,4096);
  try {
    for (const i of [0,1]) {
      sector.set(pair.subarray(i*4096,(i+1)*4096));
      const status=sector.every(n=>n===255)?'erased':'nonblank';
      const expected=wasm.sector_crc(49152)>>>0, b=banks[i];
      requireOK(b?.status===status && b.reads===32 && b.crc.length===2 &&
        b.crc.every(n=>n===expected),'Bank '+(i?'B':'A')+' missing, unstable or different from backup.');
    }
    return banks[0].crc[0]!==banks[1].crc[0];
  } finally {
    sector.fill(0);
    pair.fill(0);
  }
}
function captureDiagnostics(a,epoch) {
  if(!a) return null;
  const phases=['Waiting','Loading','Configuring','Enabling','Capturing','Held'];
  const faults=['','Admission','Table','Codec','Enable','Transfer','DMA deadline',
    'Clock correction','EP1 submit','Host retirement','EP1 quarantined'];
  requireOK(a.length===34 && a[0]===1 && a[1]===103 && a[2]<phases.length &&
    a[3]<faults.length && (a[2]===5)===!!a[3]);
  const ticks=view(a).getUint16(32,true),delta=word(a,20)|0;
  requireOK(ticks>0 && ticks<=1000 && Math.abs(delta)<=146100);
  if(word(a,4)!==epoch) return null;
  return {phase:phases[a[2]],fault:faults[a[3]],packets:word(a,8),late:word(a,12),
    corrections:word(a,16),last_delta:delta,peak_us:word(a,24)/ticks,max_poll_us:word(a,28)};
}
function captureReport(a) {
  requireOK(a.length===64);
  const d=a.slice(26,60),rate=word(d,12),raw=word(d,24);
  requireOK(d[0]===1 && [1,2,3,4,5,7,8,9].every(i=>d[i]<=1) &&
    d[6]<=2 && d[10]<=16 && d[11]<=3 && [44100,48000].includes(rate) &&
    !d.slice(28).some(Boolean) && (d[2] || !raw) && (!d[8] || d[7]) &&
    (!d[7] || (d[1] && d[2] && d[3] && !d[4] && d[5] && d[6] && !d[9])),
    'Inconsistent microphone report.');
  return {requested:!!d[1],valid:!!d[2],detected:!!d[3],checking:!!d[4],available:!!d[5],
    alternate:d[6],armed:!!d[7],packet_pending:!!d[8],exhausted:!!d[9],
    requested_gain_db:-1.5*d[10],key_band:d[11],rate_hz:rate,epoch:word(d,16),
    overruns:word(d,20),raw:d[2]?raw:null};
}
function buttonReport(raw) {
  if(!raw) return null;
  const [flags,contacts,action,slot]=raw.slice(2,6);
  const actions={0:null,1:'volume up',2:'volume down',4:'next track',8:'previous track',
    16:'next slot',32:'dry',64:'cycle spatial',128:'play or pause'};
  requireOK(raw.length===34 && raw[0]===1 && raw[1]===99 && !(flags&128) &&
    (!(flags&32) || (flags&8)) && contacts<=5 && actions[action]!==undefined &&
    slot<=3 && !!action===!!slot,'Invalid button snapshot.');
  return {ready:!!(flags&1),armed:!!(flags&2),local:!!(flags&4),inflight:!!(flags&8),
    neutral:!!(flags&16),late:!!(flags&32),extended:!!(flags&64),
    contacts:['unknown','released','up','down','both','invalid'][contacts],
    gesture:actions[action],slot:slot||null,gestures:word(raw,6),last_ms:word(raw,10),
    scans:word(raw,14),invalid:word(raw,18),ticket:word(raw,22),lost_keys:word(raw,26),
    generation:word(raw,30)};
}
function dsdStatus(raw,generation) {
  if(!raw || raw[0]===1) return null;
  requireOK(raw.length===34 && raw[0]===2 && raw[1]===102 && word(raw,2)===generation &&
    raw[6]<=3 && raw[7]<=15 && !raw.slice(18).some(Boolean),'Invalid DSD status or stream changed.');
  const active=!!(raw[6]&2);
  return {found:!!(raw[6]&1),active,locked:active && raw[7]===15,
    events:active?[raw[8],raw[9]]:null,loss_db:active?[raw[10]/2,raw[12]/2]:null,unmarked_frames:word(raw,14)};
}
function gpioSnapshot(raw) {
  if(!raw) return null;
  const low=word(raw,2),high=word(raw,6),stable_scans=word(raw,10);
  requireOK(raw.length===34 && raw[0]===1 && raw[1]===101 && stable_scans &&
    (low || high) && low!==0xffffffff && high!==0xffffffff && !raw.slice(26).some(Boolean),
    'Invalid GPIO snapshot.');
  return {low,high,stable_scans,scans:word(raw,14),sample_ms:word(raw,18),generation:word(raw,22)};
}
function bootAccessory(raw) {
  if(!raw) return null;
  requireOK(raw.length===34 && raw[0]===1 && raw[1]===97,'Invalid accessory page.');
  const value=word(raw,4), polls=word(raw,8), valid=raw[2];
  requireOK(valid<=1 && raw[3]===Number(valid && value>=6 && value<=899) &&
    polls>=1 && polls<=256 && (valid || (!value && polls===256)) && !raw.slice(12).some(Boolean),
    'Invalid accessory snapshot.');
  return {adc2:valid?value:null,headset_candidate:valid?!!raw[3]:null,polls,timeout:!valid};
}
async function timingPages(page,flags,generation) {
  async function get(n) {
    const data=await page(n);
    requireOK(data?.length===34 && data[0]===1 && data[1]===n && word(data,2)===generation,
      'Stream changed while reading CPU timing. Refresh to retry.');
    return data;
  }
  let cpu=flags&4?await get(93):null;
  const work=flags&8?await get(94):null;
  if(cpu && work) {
    const matches=()=>word(cpu,6)===word(work,6) && word(cpu,26)===word(work,10) &&
      word(cpu,14)-word(cpu,18)===word(work,22) && word(cpu,10)>=word(work,14) &&
      word(cpu,18)>=word(work,18);
    if(!matches()) {
      cpu=await get(93);
      requireOK(matches(),'CPU window changed during telemetry read. Refresh to retry.');
    }
  }
  return [cpu,work];
}
async function playbackTiming(page,flags,generation,scale,trace=false,uac=null,underruns=0) {
  requireOK(!(flags & ~15),'Unknown timing capabilities.');
  const rx=(flags&2)?await page(92):null;
  if(flags&2) requireOK(rx?.length===34 && rx[0]===1 && rx[1]===92 && word(rx,2)===generation,
    'Stream changed while reading USB audio counters. Refresh to retry.');
  let first;
  if(trace && rx && word(rx,14)){
    const f=await page(95);
    if(f){
      requireOK(f.length===34 && f[0]===1 && f[1]===95 && word(f,2)===generation &&
        word(f,6) && (word(f,22)&4),'Invalid first overrun or stream changed. Refresh to retry.');
      first={packet:word(f,6),gap_us:word(f,10),pair_phase:word(f,14),last_register:word(f,18),
        csr:word(f,22),prior_usb_cycles:word(f,26),prior_ring_cycles:word(f,30)};
    }
  }
  const [cycles,v]=await timingPages(page,flags,generation);
  let workload=null;
  if(v) {
    const [wall,frames,packet,dsp,ring,ten,plain]=[6,10,14,18,22,26,30].map(i=>word(v,i));
    requireOK(packet+dsp+ring<=wall && ten+plain<=frames && (wall || !frames));
    if(frames) workload={frames,ten_frames:ten,plain_frames:plain,packet_pct:100*packet/wall,
      dsp_pct:100*dsp/wall,ring_other_pct:100*ring/wall,combined_pct:100*(packet+dsp+ring)/wall,
      packet_cycles_per_frame:packet/frames,dsp_cycles_per_frame:dsp/frames,
      ring_other_cycles_per_frame:ring/frames,combined_cycles_per_frame:(packet+dsp+ring)/frames};
  }
  let cpu=null;
  if(cycles) {
    const c=cycles;
    const [wall,usb,ring,render,work,frames,peak]=[6,10,14,18,22,26,30].map(i=>word(c,i));
    requireOK(render<=ring && usb+ring<=work && work<=wall && peak<=wall && (wall || !frames));
    if(workload) {
      const overhead=render-word(v,18), packetRing=word(v,14)+ring;
      Object.assign(workload,{render_overhead_pct:100*overhead/wall,
        render_overhead_cycles_per_frame:overhead/frames,
        packet_ring_pct:100*packetRing/wall,packet_ring_cycles_per_frame:packetRing/frames});
    }
    const interval=uac===1?1000:uac===2?125:null;
    if(wall && frames && scale) cpu={usb_interval_us:interval,
      peak_margin_us:interval?(interval*scale-peak)/scale:null,window_ms:wall/scale/1000,frames,peak_pass_us:peak/scale,
      productive_pct:100*work/wall,usb_pct:100*usb/wall,render_pct:100*render/wall,
      ring_other_pct:100*(ring-render)/wall,other_productive_pct:100*(work-usb-ring)/wall,
      productive_cycles_per_frame:work/frames,render_cycles_per_frame:render/frames};
  }
  const raw=(flags&4)?await page(98):null;
  let passes=null;
  if(raw){
    requireOK(raw.length===34 && raw[0]===1 && raw[1]===98 && word(raw,2)===generation,
      'Playback changed during pass timing. Refresh to retry.');
    const interval=word(raw,6);
    requireOK(scale && [125,1000].includes(interval) &&
      (uac===1?interval===1000:uac===2?interval===125:true),'Invalid playback pass interval.');
    const bucket=i=>{
      const count=word(raw,i), peak=word(raw,i+4), late=word(raw,i+8);
      requireOK(late<=count && (count || !peak) && !!late===(peak>=interval*scale),
        'Inconsistent playback pass counters.');
      return {count,peak_us:count?peak/scale:null,at_limit:late};
    };
    passes={interval_us:interval,ordinary:bucket(10),control:bucket(22)};
  }
  const detail=rx && underruns?await page(100):null;
  let first_shortage;
  if(detail){
    requireOK(detail.length===34 && detail[0]===1 && detail[1]===100 && generation &&
      word(detail,2)===generation && word(detail,22)<=320 && word(detail,26)<6 &&
      detail[31]<=1 && !detail[32] && !detail[33],'Invalid first shortage or stream changed.');
    first_shortage={packet:word(detail,6),packets_now:word(detail,10),pcm_age_us:word(detail,14),
      cursor_gap_us:word(detail,18),ahead_blocks:word(detail,22),queued_frames:word(detail,26),
      pair_phase:detail[30],later_pcm_observed:!!detail[31]};
  }
  return {generation,cpu,workload,passes,...(detail?{first_shortage}:{}),ep7:rx?{...(first?{first}:{}),packets:word(rx,6),bytes:word(rx,10),overrun_flags:word(rx,14),
          data_error_flags:word(rx,18),gaps_200us:word(rx,22),csr_or:word(rx,26),dma_rate:word(rx,30)}:null};
}

// Cumulative endpoint flags are separate from application queue counters.
// Never turn an older firmware, a reconnect or a counter wrap into zero loss.
function endpointDelta(before,after) {
  const a=before?.ep7, b=after?.ep7;
  if(!a || !b || !before.generation || before.generation!==after.generation ||
      !b.dma_rate || b.dma_rate!==a.dma_rate) return null;
  const result={};
  for(const name of ['packets','overrun_flags','data_error_flags','gaps_200us']){
    if(!Number.isInteger(a[name]) || !Number.isInteger(b[name]) || b[name]<a[name]) return null;
    result[name]=b[name]-a[name];
  }
  return result;
}
function crc(a) { scratch.set(a.subarray(1,60)); return wasm.checksum(1024)>>>0; }
function validateEQ(raw) {
  requireOK(raw.length===102);
  scratch.set(raw);
  requireOK(wasm.valid_eq(1024),'Invalid EQ. Check bands, preamp and filter ranges.');
}
const rendererNames=['off','dry','direct15','direct30','direct75','studio','room','panorama',
  'deep','front','xl','panorama3d','natural','wide','expansive',
  ...Array.from({length:24},(_,k)=>'lab'+String(k+1).padStart(2,'0')),'classic','split','virtual'];
// The filters an EQ preset adds after the user's bands, as in the firmware.
const genreBands=[[],
  [['PK',578,0.44,-1.86],['PK',4266,0.6,-1.16],['PK',36,0.88,-2.06]],
  [['LSC',927,0.69,-0.55],['PK',6809,0.82,-0.8],['PK',289,0.47,-1.7]],
  [['PK',36,0.88,-1.66],['PK',441,0.45,-2.64],['HSC',7229,0.3,-1.57]],
  [['PK',478,0.3,-4.07],['PK',3198,0.52,-1.07],['HSC',13720,1.2,-0.46]],
  [['LSC',9799,1.2,-0.8],['PK',285,0.6,-1.58],['HSC',2493,0.64,-1.85]],
  [['LSC',390,0.38,-1.45],['PK',3687,0.42,-1.64],['HSC',25,0.79,-1.76]],
  [['LSC',9707,1.2,-1.55],['PK',532,0.33,-3.7],['HSC',9562,0.49,-4.24]]
].map(g=>g.map(([kind,hz,q,db])=>({kind,hz,q,db})));
const genreNames=['USER EQ','Jazz','Pop','Rock','Dance','R&B','Classic','Hip-hop'];
function readGenre(g){
  requireOK((g[36]===0 || g[36]===genreNames.length-1) && g[35]<=g[36] &&
            !(g[35] && g[33]),'Invalid EQ preset.');
  return g[36]?g[35]:undefined;
}
const globals=['steps','balance','local_keys','speakers','width','crossfeed','spatial','bypass','reference'];
const preferenceBits={loss:0,mute:1,brightness:2,class_ab:3,dre:4,filter:5,gain:6};
const converterFilters=['FAST-LL','FAST-PC','SLOW-LL','SLOW-PC','NON-OS'];
function converterReport(h){
  requireOK(h.length>=40 && h[27]<=254 && h[28]<=1 && h[29]<=100 && h[30]<=1 && h[31]<=1,'Invalid converter preferences.');
  const health={};
  requireOK(!(h[33]&16),'Invalid DRE command report.');
  if(h[59]){
    requireOK((h[32]&16) && h[59]<=2,'Invalid DRE command report.');
    health.commanded_dre=h[59]-1;
  }
  if(h.slice(40,59).some(Boolean)){
    const n=h[42];
    requireOK(h.length>=59 && h[40]===83 && h[41]===1 && n<=16 &&
      h.slice(43,43+n).every(c=>c>=33 && c<=126) && !h.slice(43+n,59).some(Boolean),
      'Invalid USB serial report.');
    health.usb_serial=n ? String.fromCharCode(...h.slice(43,43+n)) : null;
  }
  requireOK(!(h[33]&~h[32]),'Unadvertised applied preferences.');
  for(const [name,bit,live,request,limit] of [
    ['filter',32,h[38],h[34],5], ['class_ab',8,h[39],h[30],2]
  ]){
    if(!live) continue;
    requireOK((h[32]&bit) && live<=limit && request<limit &&
      !!(h[33]&bit)===(live===request+1),'Invalid active converter report.');
    health['active_'+name]=live-1;
  }
  if(h[32]&32) {
    requireOK(h[34]<5,'Unknown reconstruction filter.');
    health.filter=h[34];
  }
  if(h[35] || h[36] || h[37]){
    requireOK([1,3].includes(h[35]) && h[36]<=1 && h[37]<=2 &&
      (h[35]&(1<<h[36])) && !(h[37]&~h[35]),'Invalid output range report.');
    health.range_mask=h[35];
    health.gain=h[36];
    health.active_range=h[37];
  }
  const status={};
  for(const [key,requested,active,supported,matched] of [
    ['filter',converterFilters[health.filter],converterFilters[health.active_filter],h[32]&32,h[33]&32],
    ['supply',['adaptive','fixed'][h[30]],['adaptive','fixed'][health.active_class_ab],h[32]&8,h[33]&8],
    ['gain',['low','high'][health.gain],['low','high'][h[37]-1],h[35],h[37]===h[36]+1]
  ]){
    const state=requested==null?'unavailable':!supported?'preference only':
      matched?'applied':active!=null?'pending':'awaiting readback';
    status[key]={requested:requested??null,active:active??null,state};
  }
  const sent=health.commanded_dre;
  status.dre={requested:!!h[31],active:null,commanded:sent==null?null:!!sent,
    state:!(h[32]&16)?'preference only':sent==null?'awaiting command':sent===h[31]?'commanded':'pending'};
  health.converter_status=status;
  return health;
}
function prefBytes(key,value,steps){
  const i=preferenceBits[key];
  requireOK(Object.hasOwn(preferenceBits,key) && Number.isInteger(value) && value>=0 &&
    (i===1 ? value===1 : value<=[120,0,100,1,1,4,1][i]) && (i!==0 || steps===120 || steps===60 && value%2===0),
    'Invalid output preference.');
  const a=Array(Math.max(6,i+2)).fill(0);
  a[0]=1<<i;
  a[1+i]=value;
  return a;
}
const globalLimits=[120,24,1,1,200,3,3,1,2];
const listeningFields=['mode','strength','trim_tenths','eq','depth','room'];
const unpackFields=(fields,a,start)=>Object.fromEntries(fields.map((k,i)=>[k,a[start+i]]));
const vendorUsage = {vendorId:0x2972,productId:0x0126,usagePage:0xff00,usage:1};
const vendorFilters=[vendorUsage,{...vendorUsage,productId:0x0127}];
// Any firmware on this DAC, so that Chrome's list is not empty before Timbre
// is installed.
const dacFilters=vendorFilters.map(({vendorId,productId})=>({vendorId,productId}));
function isTimbre(d) {
  return d.vendorId===vendorUsage.vendorId && vendorFilters.some(f=>d.productId===f.productId) &&
    d.collections.some(c=>
      c.usagePage===0xff00 && c.usage===1 && [c.inputReports,c.outputReports].every(reports=>
        reports?.some(r=>r.reportId===7 && r.items.reduce((n,x)=>n+x.reportCount*x.reportSize,0)===504)));
}
// Page 21 uses zero placeholders when no measured renderer is running.
function rendererStats(r,rate=word(r,36)){
  const live=r[27] && r[33] && [0,4,5].includes(r[35]) && rate && rate===word(r,36);
  return {latency:live?r[34]:null,latency_ms:live?1000*r[34]/rate:null,
    limiter_attacks:live?word(r,40):null};
}
function liveDSP(d){
  const [version,bands,flags,mode]=d.slice(56,60);
  if(!version && !bands && !flags && !mode) return null;
  const measured=!!(flags&1);
  requireOK(version===1 && bands<=13 && !(flags&128) && mode<rendererNames.length &&
    !(measured && flags&6) && (!mode || measured) && (d[27] || !(bands || flags || mode)),
    'Invalid live DSP report.');
  if(!d[27]) return null;
  return {bands,measured:measured?rendererNames[mode]:null,scene:!!(flags&2),crossfeed:!!(flags&4),
    eq_transition:!!(flags&8),spatial_transition:!!(flags&16),gain_ramp:!!(flags&32),pending:!!(flags&64)};
}
// How far below the top of the volume this EQ stops getting louder. Null from
// firmware before 0.3, which reported the preamp here.
const volumeTop=d=>word(d,50)>>>16===1?(word(d,50)&0xffff)/100:null;
function decodeMeterPages(d,m){
  const peaks=[30,34].map(i=>word(m,i));
  requireOK(peaks.every(x=>x<=0x80000000) && d[27]<=3 && d[28]<=1 && m[47]<=1 && m[48]<=1,
    'Invalid meter reply');
  const db=peaks.map(x=>x?20*Math.log10(x/2**31):null);
  return {peaks_dbfs:db,headroom_db:peaks.some(Boolean)?-Math.max(...db.map(v=>v??-Infinity)):null,
    malformed:word(m,38),crossfades:word(m,42),route:m[46],active_slot:d[27],rate:word(d,34),
    eq_bypassed:!!d[28],volume_top_db:volumeTop(d),frames:word(m,26),clipped:word(d,38),
    live_dsp:liveDSP(d),pending:!!m[48],running:!!m[47],underruns:word(d,42),overruns:word(d,46)};
}
function canRequestROM(h,d) {
  const s=d.session?.stop;
  if (!s || d.disable_requested!==false || s.disable_requested!==false || s.reset_attempted!==false)
    return false;
  const fresh=h.frames===0 && d.blocks===0 && d.shutdown===0 && d.session.stream?.generation===0 &&
    s.state==='none' && s.cause==='none';
  const stopped=s.post_stop_rom && s.exit_step===0 && s.exit_failed===false && s.exit_reason===0 &&
    s['0x31']?.truncated===false && s['0x33']?.truncated===false && s.cause==='stop' && s.quiet_consumed===400 && s.quiet_published===400 &&
    ((d.shutdown===2 && s.state==='complete' && s.serial_parked===false) ||
     (d.shutdown===3 && s.state==='incomplete' && s.serial_parked && s.terminal===10));
  return !!(h.mute && !h.running && !h.rate && d.released===false && !d.pair_fault &&
    d.pads===0 && (fresh || stopped));
}
// Capability 32: the DAC saves its settings by itself. Every firmware that
// this page can reach by sound is expected to.
const journalStates=[null,'saved','pending','failed','held'];
const journalReasons=[null,'waiting until audio is idle','flash error','unknown contents in both banks',
  'started without saved settings','saving disabled in this build'];
class TimbreLink {
  constructor(device) {
    requireOK(isTimbre(device),'Select a compatible Timbre vendor interface.');
    this.device=device;
    this.uac=device.productId===0x127 ? 1 : 2;
    this.receive=e=>{
      if(e.reportId!==7 || !this.pending || e.data.byteLength!==63) return;
      const a=new Uint8Array(64);
      a[0]=7;
      a.set(new Uint8Array(e.data.buffer,e.data.byteOffset,63),1);
      const {q,finish}=this.pending;
      if(!same(q.subarray(0,8),a.subarray(0,8)) || a[8]!==q[8]+128 ||
         !same(a.subarray(9,17),q.subarray(9,17)) || (q[8]!==1 && a[17]!==q[17])) return;
      if(word(a,60)!==crc(a)) return finish(null,'Invalid checksum. Refresh before retrying.');
      finish(a);
    };
    device.addEventListener('inputreport',this.receive);
  }
  async close() {
    this.pending?.finish(null,'Disconnected');
    this.device.removeEventListener('inputreport',this.receive);
    if(this.device.opened) await this.device.close();
  }
  journalReply(a) {
    scratch.set(a.subarray(26,60));
    requireOK(wasm.valid_journal(1024),'Invalid saved profile metadata.');
    return {generation:word(a,26),brightness:a[30],slot:a[31],
      state:journalStates[a[32]],reason:journalReasons[a[33]],dirty:a[32]!==1};
  }
  async journal(s,forSave=false) {
    const {selected,brightness}=s.settings;
    const rev=s.profiles['USER'+selected].revision;
    if(forSave) await this.checkIdle(s);
    else await this.begin();
    requireOK((this.caps&32) && this.caps===s.discovery.capabilities && this.uac===s.discovery.uac,
              'This firmware cannot save profiles to the DAC.');
    const prefs=await this.ask(13,1,s.profiles.USER1.revision);
    requireOK(prefs[26]===selected && prefs[29]===brightness && (!forSave || prefs[28]===1),
              'Device preferences changed. Refresh and review again.');
    return this.journalReply(await this.ask(11,selected,rev));
  }
  async saveProfiles(before,approve) {
    requireOK(!before.discovery.simulated && (before.discovery.capabilities&32),
              'This firmware cannot save profiles to the DAC.');
    const prior=await this.journal(before,true);
    requireOK(prior.generation<0xffffffff,'No more profile generations available.');
    const {selected,brightness}=before.settings;
    if(approve(prior)!==true) return null;
    // A confirmation can outlive the session. Re-read every persisted field
    // and the journal after it, before sending exactly one mutation.
    const current=await this.snapshot();
    verifySameBanks(before,current);
    const latest=await this.journal(current,true);
    requireOK(current.discovery.capabilities===before.discovery.capabilities &&
      current.discovery.uac===before.discovery.uac && latest.generation===prior.generation &&
      latest.slot===prior.slot && latest.brightness===prior.brightness && latest.state===prior.state,
      'Saved settings changed. Refresh and review again.');
    const payload=new Uint8Array(5);
    view(payload).setUint32(0,prior.generation,true);
    payload[4]=brightness;
    try {
      const rev=current.profiles['USER'+selected].revision;
      let reply=this.journalReply(await this.ask(10,selected,rev,0,payload));
      // The DAC answers first and writes once nothing else is going on.
      for(let i=0;i<50 && reply.state==='pending';i++) {
        await new Promise(done=>setTimeout(done,100));
        reply=this.journalReply(await this.ask(11,selected,rev));
      }
      requireOK(reply.state==='saved','The DAC reports '+reply.state+(reply.reason?', '+reply.reason:'')+'.');
      const after=await this.snapshot();
      verifySameBanks(current,after);
      const confirmed=await this.journal(after);
      const changed=reply.generation===prior.generation+1;
      requireOK(changed===prior.dirty && (changed || reply.generation===prior.generation) &&
        reply.slot===selected && reply.brightness===brightness && confirmed.dirty===reply.dirty && confirmed.generation===reply.generation && confirmed.slot===selected &&
        confirmed.brightness===brightness && after.discovery.capabilities===before.discovery.capabilities &&
        after.discovery.uac===before.discovery.uac,'Save readback mismatch.');
      return {...confirmed,changed};
    } catch(e) {
      throw Error('Save unconfirmed. It may have completed. Check the saved generation before retrying. '+e.message);
    }
  }
  // Digital output on the 3.5 mm jack. Never tried on hardware.
  async spdif(request=0) {
    const old=this.token, caps=this.caps;
    await this.begin();
    if(request) requireOK(old && !same(old,this.token) && caps===this.caps,
      'Device capabilities changed. Check the digital output again.');
    const a=await this.ask(29,1,0,0,[...new TextEncoder().encode('TIMBRE-SPDIF'),request]);
    const [requested,active,fault,available,streaming]=[...a.slice(27,32)].map(Boolean), rate=word(a,32);
    requireOK(a[26]===1 && a.slice(27,32).every(x=>x<2) && !a.slice(36,60).some(Boolean) &&
      streaming===(rate!==0) && !(fault && available) && (!active || (requested && available && streaming)),
      'Invalid digital output report.');
    return {requested,active,fault,available,streaming,rate};
  }
  async changeSpdif(enable) {
    const state=await this.spdif();
    requireOK(!state.streaming,'Stop playback before changing the digital output.');
    requireOK(!state.fault && state.available,'The digital output is not available right now.');
    if(state.requested===enable) return state;
    await this.spdif(enable?2:1);
    const after=await this.spdif();
    requireOK(after.requested===enable && !after.fault,'The DAC did not confirm the digital output.');
    return after;
  }
  async usbClass(requested=0) {
    requireOK(Number.isInteger(requested) && requested>=0 && requested<=2);
    const previous=this.token, caps=this.caps;
    await this.begin();
    if(requested) requireOK(previous && !same(previous,this.token) && caps===this.caps,
      'Session or device capabilities changed. Refresh before retrying.');
    const a=await this.ask(28,1,0,0,[...new TextEncoder().encode('TIMBRE-UAC'),requested]);
    scratch.set(a.subarray(26,60));
    requireOK(wasm.valid_uac(1024,this.uac,requested),'Unexpected USB class response.');
    return requested ? this.token.slice() : a.slice(30,38);
  }
  async changeClass(expected,authorize) {
    requireOK(expected===3-this.uac,'Choose the other USB class.');
    const {health,diagnostics}=await this.snapshot();
    requireOK(health.mute && !health.running && !health.rate &&
      health.failure==='none' && !diagnostics.released,
      'Stop playback and select another sound output before switching.');
    await this.usbClass();
    if(!authorize()) return null;
    const token=await this.usbClass(expected);
    return {expected,token};
  }
  async verifyClass({expected,token}) {
    requireOK(expected===this.uac,'Choose the newly connected Class '+expected+' DAC.');
    const observed=await this.usbClass();
    requireOK(observed.some(Boolean) && same(observed,token),
      'The DAC did not confirm this switch. Check which device you selected.');
  }
  // The installer in this page leaves the settings saved in the DAC alone
  // (rom.js), so only a change that is not saved yet could be lost.
  async enterROM() {
    const snapshot=await this.snapshot(), caps=this.caps;
    if(caps&32) {
      const j=await this.journal(snapshot);
      requireOK(j.state==='saved' || j.state==='held','Recent changes are not saved in the DAC yet ('+j.state+
        (j.reason?', '+j.reason:'')+'). Keep audio stopped for ten seconds or use Save to DAC, then retry.');
    }
    requireOK(this.uac!==1 || [152,184].includes(this.caps),'Select USB Audio Class 2 before updating.');
    const {health:h,diagnostics:d}=snapshot;
    requireOK(canRequestROM(h,d),
      'A muted, idle device is required. Close audio apps or select another output, then retry after the DAC stops. A fault may require button recovery.');
    await this.begin();
    requireOK(this.caps===caps && (this.uac!==1 || [152,184].includes(this.caps)),'ROM entry support changed.');
    const reply=await this.ask(25,1,0,0,new TextEncoder().encode('MELODY-ROM'));
    requireOK(same(reply.slice(26,34),new TextEncoder().encode('ACCEPTED')) &&
      !reply.slice(34,60).some(Boolean),'Unexpected downloader reply. Check USB state.');
  }
  async ask(op,slot=1,revision=0,page=0,payload=[],optional=false) {
    requireOK(this.device.opened && !this.pending,'Device unavailable or busy.');
    requireOK([1,2,3,4,6,10,11,12,13,14,15,16,17,18,19,20,21,23,24,25,27,28,29].includes(op));
    requireOK(payload.length<=34 && [...payload].every(x=>Number.isInteger(x)&&x>=0&&x<=255));
    requireOK(op!==24 || (page!==3 && page!==4 && Number.isInteger(page) && page>=0 && page<=120 && (page<96 || (slot===1 && !revision))));
    if ([3,4,12].includes(op) || payload.length) requireOK(this.caps&16,'Editing unavailable.');
    if(op===10 || op===11) requireOK((this.caps&32) && page===0 && revision===(revision>>>0) &&
      Number.isInteger(slot) && (op===11 ? !payload.length : payload.length===5 && payload[4]<=100),
      'Invalid journal request.');
    if(op===29) requireOK(!this.seq && slot===1 && page===0 && revision===0 &&
      payload.length===13 && same(payload.slice(0,12),new TextEncoder().encode('TIMBRE-SPDIF')) && payload[12]<=2,
      'Invalid digital output request.');
    if(op===28) requireOK(!this.seq && slot===1 && page===0 && revision===0 &&
      payload.length===11 && same(payload.slice(0,10),new TextEncoder().encode('TIMBRE-UAC')) && payload[10]<=2,
      'Invalid USB class request.');
    if(op===27) requireOK((this.caps&64) && slot===1 && page===0 &&
      ((!payload.length && revision===0) || (payload.length===4 &&
       ((same(payload.slice(0,3),[77,73,67]) && payload[3]<=1) ||
        (same(payload.slice(0,3),[77,71,76]) && payload[3]<=16)) && revision===(revision>>>0))),
      'Invalid microphone request.');
    if(op===14){
      const i=[1,2,4,8,16,32,64].indexOf(payload[0]);
      requireOK(slot===1 && !page && payload[0] && i>=0 && payload.length===Math.max(6,i+2) &&
        (i===1 ? payload[2]===1 : payload[i+1]<=[120,0,100,1,1,4,1][i]) && payload.slice(1).every((v,j)=>!v || j===i));
    }
    if(op===18) requireOK(slot===1 && !page && payload.length===20 &&
      same(payload.slice(0,8),new TextEncoder().encode('DEFAULTS')));
    if(op===23) requireOK(!payload.length || (payload.length===25 && payload[0]===1));
    if(op===25) requireOK((this.uac===2 || (this.uac===1 && [152,184].includes(this.caps))) && !this.seq && slot===1 && !revision && !page &&
      same(payload,new TextEncoder().encode('MELODY-ROM')));
    const q=new Uint8Array(64);
    q.set([7,79,77,69,76,0,0,1,op]); q.set(this.token,9);
    if(op!==1) {
      requireOK(++this.seq<=255 && slot>=1 && slot<=3);
      q.set([this.seq,slot,page],17);view(q).setUint32(20,revision,true);q[24]=this.uac;q.set(payload,26);
    }
    view(q).setUint32(60,crc(q),true);
    const a=await new Promise((resolve,reject)=>{
      const finish=(data,error)=>{
        if(this.pending?.q!==q) return;
        clearTimeout(timer);this.pending=null;
        if(error) reject(Error(error));else resolve(data);
      };
      const timer=setTimeout(()=>finish(null,'No reply. Close other controllers and refresh. An edit may have reached the device.'),1800);
      this.pending={q,finish};
      try {this.device.sendReport(7,q.slice(1)).catch(e=>finish(null,e.message));}
      catch(e){finish(null,e.message);}
    });
    if(op===1) return a;
    requireOK(a[18]===slot && a[19]===page && a[24]===this.uac);
    if(optional && a[25]===1) return null;
    requireOK(!a[25],['','Invalid value','Request out of order','Profile changed. Refresh.','Busy','Unknown command'][a[25]] || 'Device rejected request');
    if(op!==6 && op!==24) requireOK(word(a,20)===revision+(op===4||op===18?1:0),'Unexpected revision');
    return a;
  }
  // Every request sequence starts here. One that the user asks for first
  // lets a meter reading finish, so neither is lost.
  async begin(watching=false) {
    while(!watching && this.watching) await this.watching;
    this.seq=this.caps=0;
    this.token=crypto.getRandomValues(new Uint8Array(8));
    requireOK(this.token.some(Boolean));
    const a=await this.ask(1);
    requireOK(same(a.slice(17,20),[0,1,0]) && ([8,24,56,88,120].includes(word(a,20)) ||
      (this.uac===1 && [152,184].includes(word(a,20)))) &&
      !a.slice(24,60).some(Boolean),'Unsupported OMEL firmware.');
    this.caps=word(a,20);
    return {version:'0.1.0',capabilities:this.caps,simulated:false,uac:this.uac};
  }
  async profile(slot) {
    const d=await this.ask(6,slot), revision=word(d,20);
    const raw=new Uint8Array(102);
    for(let page=0;page<3;page++) raw.set((await this.ask(2,slot,revision,page)).slice(26,60),34*page);
    validateEQ(raw);
    const p={name:'USER'+slot,revision,profile:decodeEQ(raw)};
    Object.defineProperty(p,'wire',{value:raw});
    if(this.caps&16) {
      const read=op=>this.ask(op,slot,revision);
      p.name=String.fromCharCode(...(await read(15)).slice(26,34)).split('\0')[0];
      p.listening=unpackFields(listeningFields,await read(19),26);
      const personal=await read(23);
      p.personal=Array.from({length:6},(_,index)=>{
        const offset=26+4*index;
        return [view(personal).getUint16(offset,true),personal[offset+2],view(personal).getInt8(offset+3)];
      });
      const r=await read(21);
      requireOK(r[26]===1 && rendererNames[r[27]] && rendererNames[r[33]] && r[35]<6);
      p.renderer={bank:1,selected:rendererNames[r[27]],rendering:rendererNames[r[33]],
        status:['ready','inactive','pending','unsupported rate','transition','speakers disabled'][r[35]],
        ...unpackFields(['strength','trim_tenths','direct','early','late'],r,28),
        ...rendererStats(r),clips:word(r,44)};
    }
    return p;
  }
  async stopMicrophone() {
    // This path never reads profiles, meters or optional telemetry. Bind
    // the single stop to this session's current epoch, even after a timeout.
    await this.begin();
    requireOK(this.caps&64,'No microphone control on this DAC.');
    const before=captureReport(await this.ask(27));
    if(!before.requested) return before;
    const ack=captureReport(await this.ask(27,1,before.epoch,0,[77,73,67,0]));
    const actual=captureReport(await this.ask(27));
    requireOK([ack,actual].every(m=>!m.requested && !m.armed && !m.packet_pending),
      'Microphone stop not confirmed.');
    return actual;
  }
  // What plays and whether it was saved. With a slot, save it there. Null
  // from firmware without separate saved profiles.
  async keep(slot=null,revision=null) {
    revision??=word(await this.ask(6,slot||1),20);
    let a;
    try { a=await this.ask(15,slot||1,revision,0,[2,75,69,69,80,Number(slot!==null)]); }
    catch(e) { if(e.message==='Invalid value') return null; throw e; }
    requireOK(a[26]===1 && a[27]<=1 && a[28]>=1 && a[28]<=3);
    return {changed:!!a[27],selected:a[28],timbre:[...a.slice(29,32)].join('.')};
  }
  // A short look, to notice the buttons on the DAC and the volume.
  async glance() {
    while(this.watching) await this.watching;
    const reading=(async()=>{
      await this.begin(true);
      const s=await this.ask(6), rev=word(s,20), prefs=await this.ask(13,1,rev), g=await this.ask(16,1,rev);
      const selected=prefs[26], revision=selected===1?rev:word(await this.ask(6,selected),20);
      const r=await this.ask(21,selected,revision), kept=await this.keep(null,rev);
      return {selected,revision,rate:word(s,34),volume_top_db:volumeTop(s),host_loss:prefs[27],host_muted:!!prefs[28],genre:readGenre(g),
        bypass:g[33],soundstage:rendererNames[r[27]],changed:kept?.changed ?? null};
    })();
    this.watching=reading.catch(()=>{});
    try { return await reading; } finally { this.watching=null; }
  }
  // After an edit the diagnostics of an earlier snapshot are good enough.
  async snapshot(earlier=null) {
    const discovery=await this.begin(), profiles={};
    for(let i=1;i<=3;i++) profiles['USER'+i]=await this.profile(i);
    const d=await this.ask(6), rev=word(d,20);
    requireOK(rev===profiles.USER1.revision);
    const health={live_dsp:liveDSP(d),active_slot:d[27],active_revision:word(d,30),rate:word(d,34),mute:!!d[29],
      loss_db:d[54]/2,clipped:word(d,38),underruns:word(d,42),overruns:word(d,46)};
    let settings={};
    if(this.caps&16) {
      const g=await this.ask(16,1,rev), h=await this.ask(13,1,rev), meters=await this.ask(17,1,rev);
      const transport=await this.ask(20,1,rev,0,[],true);
      if(transport){
        requireOK(transport[26]===2 || (transport[26]===1 && !transport.slice(50,60).some(Boolean)),
                  'Unsupported USB health schema.');
        health.lost_keys=word(transport,38);
      }
      health.genre=readGenre(g);
      settings={selected:h[26],brightness:h[29],class_ab:h[30],dre:h[31],...unpackFields(globals,g,26)};
      requireOK([60,120].includes(settings.steps) && h[27]<=254 && h[28]<=1 &&
        h[29]<=100 && h[30]<=1 && h[31]<=1,'Unexpected preference record.');
      Object.assign(health,converterReport(h));
      if(this.caps&64) {
        const mic=health.microphone=captureReport(await this.ask(27));
        const diag=await this.ask(24,1,0,103,[],true);
        if(diag) {
          try {mic.diagnostics=captureDiagnostics(diag.slice(26,60),mic.epoch);}
          catch {mic.diagnosticsUnavailable=true;}
        }
      }
      health.host_loss=h[27];health.host_muted=!!h[28];
      health.preference_available=h[32]; health.preference_verified=h[33];
      Object.assign(health,decodeMeterPages(d,meters));
      health.frames=word(meters,26); health.running=!!meters[47];health.pending=!!meters[48];
      health.phase=['cold','control','preparing','digital','draining','inhibited'][meters[49]];
      health.failure=meters[50]?'Fault '+meters[50]:'none';
      const kept=await this.keep(null,rev);
      health.changed=kept?.changed ?? null;
      discovery.timbre=kept?.timbre ?? null;
    }
    const result={discovery,health,settings,profiles,diagnostics:{}};
    if(earlier) return {...result,diagnostics:earlier.diagnostics};
    const page=async n=>(await this.ask(24,1,0,n,[],true))?.slice(26,60);
    if(!(this.caps&16)) {
      const first=await page(90);
      if(first) {
        result.diagnostics.banks=[first,await page(91)].map((p,i)=>{
          requireOK(p && p[0]===1 && p[1]===90+i && p[2]>=1 && p[2]<=5 &&
            p[3]<=32 && p[28]<8 && !p.slice(29).some(Boolean),'Invalid bank probe');
          const a=word(p,4),b=word(p,8);
          requireOK((!i || (p[2]===1)===(first[2]<=2)) && (p[3]>=16 || !a) &&
            (p[3]===32 || !b) && (p[3] || !p.slice(12,29).some(Boolean)) &&
            (p[3]!==1 || !p[28]) && (word(p,16)===word(p,24) || (p[28]&2)),
            'Inconsistent bank observations.');
          if(p[2]===1) requireOK(p[3]===0);
          if(p[2]===2) requireOK(p[3]<32);
          if(p[2]>=3) requireOK(p[3]===32 && (a===b)===(p[2]!==3));
          // CRC-32 of an entirely erased 4096-byte sector.
          if(p[2]===4) requireOK(a===0xf154670a);
          return {status:['','skipped','refused','unstable','erased','nonblank'][p[2]],
            reads:p[3],crc:p[3]===32?[a,b]:[],
            raw:p[3]?{begin:word(p,12),read:word(p,16),end:word(p,20),
              last_read:word(p,24),changed_mask:p[28]}:null};
        });
        return result;
      }
    }
    const a=await page(0);
    if(!a) return result;
    const b=await page(1), c=await page(2);
    requireOK(a[0]===1 && b?.[1]===1 && c?.[1]===2);
    const diag=result.diagnostics;
    diag.ids=[6,11].map(i=>Array.from(a.slice(i,i+5),x=>x.toString(16).padStart(2,'0')).join(''));
    diag.blocks=word(b,22);diag.elapsed_ms=word(b,26);diag.disable_requested=!!b[31];
    if(c[0]===2) Object.assign(diag,{effective_db:-c[26]/2,released:!!c[25],shutdown:c[24],pair_fault:c[23],pads:word(c,27)});
    const k=await page(41);
    if(k && k[0]===1 && k[1]===41) {
      diag.cadence={};
      for(const [i,addr] of ['0x31','0x33'].entries()) {
        const j=i*16+2;
        diag.cadence[addr]={after_filter_status:k[j+13]&4?k[j+12]:null};
      }
    }
    const stop=await page(52);
    if(stop) {
      const t=await page(85),u=await page(86),timing=await page(87);
      requireOK(stop[0]===1 && stop[1]===52 && stop[32]<=3 && stop[18]<=3 &&
        stop[19]<=1 && stop[33]<=1 &&
        t?.[0]===1 && u?.[0]===1 && t[1]===85 && u[1]===86 && word(t,2)===word(u,2));
      requireOK(view(u).getUint16(30,true)<=400 && view(u).getUint16(32,true)<=400,
        'Invalid silent DMA progress.');
      if(timing) requireOK(timing[0]===1 && timing[1]===87 && word(timing,2)===word(stop,2));
      const asp=timing && await page(88);
      if(asp) requireOK(asp[0]===1 && asp[1]===88 && word(asp,2)===word(stop,2) &&
        asp[6]<=15 && asp[15]<=15 && ((asp[15]&1) || !asp.slice(16).some(Boolean)));
      const performance=await playbackTiming(page,asp?.[15],word(t,2),word(u,14),true,this.uac,word(t,18));
      const chips={};
      for(let i=0;i<2;i++) {
        const j=20+i*6,count=view(stop).getUint16(j+4,true);
        requireOK(count<=512);
        const status=[];
        for(let k=0;k<count;k+=32) {
          const id=53+16*i+k/32,part=await page(id);
          requireOK(part?.[0]===1 && part[1]===id);
          status.push(...part.slice(2,2+Math.min(count-k,32)));
        }
        const chip=chips[i?'0x33':'0x31']={mask:stop[j],power:stop[j+1],stale:stop[j+2],
          last:stop[j+3],truncated:!!(stop[18]&(1<<i)),status};
        if(timing) Object.assign(chip,{request_us:word(timing,6+12*i)||null,
          first_us:word(timing,10+12*i)||null,done_us:word(timing,14+12*i)||null});
        if(asp) {
          const offset=7+i*4,valid=asp[6]>>(i*2);
          Object.assign(chip,{asp_before:valid&1?asp[offset]:null,asp_after:valid&2?asp[offset+1]:null,
            mute:valid&1?asp[offset+2]:null,old_power:chip.request_us?asp[offset+3]:null});
        }
      }
      const rails=asp && await page(89);
      if(rails) requireOK(rails[0]===1 && rails[1]===89 && word(rails,2)===word(stop,2) &&
        rails[14]<=1 && rails[15]<=1 && rails[16]<=8 && rails[17]<=1 && rails[18]<=9 && !rails.slice(31).some(Boolean));
      const end=await page(52);
      requireOK(end && same(stop,end),'Shutdown changed while reading. Refresh to capture it again.');
      diag.session={buttons:buttonReport(await page(99)),boot_accessory:bootAccessory(await page(97)),
        gpio:gpioSnapshot(await page(101)),stop:{...chips,
        reader_fault:(asp?.[15]&1)?{rate:word(asp,16),generation:word(asp,20),ahead:word(asp,24),
          queued:word(asp,28),pcm_bits:asp[32],phase:asp[33]}:null,asp_us:timing?word(timing,30)||null:null,start_us:word(stop,2),elapsed_us:word(stop,6),
        lower3_us:rails?word(rails,6)||null:null,lower4_us:rails?word(rails,10)||null:null,
        serial_parked:rails?!!rails[14]:null,post_stop_rom:!!rails?.[15],
        exit_step:rails?.[16],exit_failed:!!rails?.[17],exit_reason:rails?.[18],
        dma_before_disable:rails?word(rails,19):null,dma_after_disable:rails?word(rails,23):null,
        dma_pending:rails?word(rails,27):null,
        blocks:word(stop,10),reset_attempted:!!stop[19],disable_requested:!!stop[33],
        cause:stop[14]===254?'download':stop[14]===255?'stop':stop[14]?'fault '+stop[14]:'none',
        terminal:stop[15],phase:stop[16],address:stop[17],state:['none','running','complete','incomplete'][stop[32]],
        quiet_consumed:view(u).getUint16(30,true),quiet_published:view(u).getUint16(32,true)},
        stream:{...performance,dsd:dsdStatus(await page(102),word(t,2)),
          quiet_blocks:word(t,6),input_shortages:word(t,10),late_shortages:word(t,14),
          underruns:word(t,18),overruns:word(t,22),min_blocks:!word(t,2)||word(t,26)>word(t,30)?null:word(t,26),
          max_blocks:!word(t,2)||word(t,26)>word(t,30)?null:word(t,30),
          max_pre_publish_us:word(u,14)?word(u,10)/word(u,14):null,
          ahead_blocks:word(u,18),queued_frames:word(u,22),
          max_gap_us:word(u,14)?word(u,6)/word(u,14):null,max_out_gap_us:word(u,26)}};
    }
    return result;
  }
  async meters() {
    await this.begin();
    requireOK(this.caps&16,'Live meters unavailable.');
    const d=await this.ask(6);
    return decodeMeterPages(d,await this.ask(17,1,word(d,20)));
  }
  async watchControls(timing=false){
    while(this.watching) await this.watching;
    const reading=this.readControls(timing);
    this.watching=reading.catch(()=>{});
    try { return await reading; } finally { this.watching=null; }
  }
  async readControls(timing){
    // A button chord can change selection without incrementing a bank
    // revision. Bracket the selected-slot reads and retry a switch once.
    for(let attempt=0;attempt<2;attempt++){
      await this.begin(true);
      requireOK(this.caps&16,'Live controls unavailable.');
      const first=await this.ask(6), rev=word(first,20);
      const slot=(await this.ask(13,1,rev))[26];
      requireOK(slot>=1 && slot<=3,'Invalid selected profile.');
      const bank=slot===1?rev:word(await this.ask(6,slot),20);
      const listen=await this.ask(19,slot,bank), renderer=await this.ask(21,slot,bank);
      const globals=await this.ask(16,1,rev);
      const status=await this.ask(6), meters=await this.ask(17,1,rev);
      const prefs=await this.ask(13,1,rev);
      if(prefs[26]!==slot) continue;
      requireOK(listen[26]<=14 && renderer[26]===1 && rendererNames[renderer[27]] &&
        rendererNames[renderer[33]] && renderer[35]<6 && globals[33]<=1 &&
        prefs[27]<=254 && prefs[28]<=1,'Invalid live controls.');
      let stream=null, buttons=null;
      if(timing){
        const page=async n=>(await this.ask(24,1,0,n,[],true))?.slice(26,60);
        buttons=buttonReport(await page(99));
        const u=await page(86);
        if(u){
          requireOK(u.length===34 && u[0]===1 && u[1]===86,'Invalid stream timing page.');
          const flags=await page(88);
          if(flags){
            requireOK(flags.length===34 && flags[0]===1 && flags[1]===88,'Invalid stream capabilities.');
            stream=await playbackTiming(page,flags[15],word(u,2),word(u,14),false,this.uac,word(status,42));
            stream.dsd=dsdStatus(await page(102),word(u,2));
          }
        }
      }
      const health=decodeMeterPages(status,meters);
      const coherent=health.running && !health.pending && health.active_slot===slot &&
        word(status,30)===bank;
      return {...health,buttons,...rendererStats(renderer,coherent?health.rate:0),...converterReport(prefs),stream,active_revision:word(status,30),
        selected:slot,genre:readGenre(globals),bypass:!!globals[33],host_loss:prefs[27],host_muted:!!prefs[28],
        mode:listen[26],renderer:renderer[27],rendering:renderer[33],render_status:renderer[35]};
    }
    throw Error('Profile switched twice. Restart monitoring when ready.');
  }
  async stackUsage(){
    // Page 96 scans stack memory. Only request it explicitly after a fresh
    // idle check. Firmware also checks idle at service time.
    await this.begin();
    requireOK(this.caps&16,'Stack diagnostics unavailable in read-only mode.');
    const idle=async()=>{
      const d=await this.ask(6);
      requireOK(d[26]===1 && d[27]===0 && !word(d,34),'Stop playback and wait for the DAC to become idle.');
      const h=await this.ask(20,1,word(d,20));
      requireOK([1,2].includes(h[26]) && h[28]===0 && !h[29] && !(h[26]===2 && h[51]),
        'Stack check requires idle USB audio and released DMA ownership.');
      return word(h,30);
    };
    const generation=await idle();
    const raw=await this.ask(24,1,0,96,[],true);
    requireOK(raw,'Stack reporting is unavailable on this build or the DAC left idle.');
    requireOK(raw[26]===1 && raw[27]===96 && !raw.slice(48,60).some(Boolean),'Invalid stack response.');
    const [guard,reserved,used,untouched,guardBytes]=[28,32,36,40,44].map(i=>word(raw,i));
    requireOK(guard===1,'Stack guard failure. Stop using this build and inspect the firmware.');
    requireOK(reserved===3840 && guardBytes===16 && used+untouched+guardBytes===reserved,
      'Inconsistent stack watermark counts.');
    requireOK(generation===await idle(),'Audio configuration changed during the stack check.');
    return {guard_ok:true,reserved_bytes:reserved,used_bytes:used,untouched_bytes:untouched,guard_bytes:guardBytes};
  }
  async checkIdle(s){
    const rev=s.profiles.USER1.revision;
    await this.begin();
    const h=await this.ask(20,1,rev), prefs=await this.ask(13,1,rev), m=await this.ask(17,1,rev);
    requireOK([1,2].includes(h[26]) && h[28]===0 && !h[29] && !(h[26]===2 && h[51]) &&
      !m[47] && m[49]===1 && !m[50] && prefs[28]===1 && prefs[27]===s.health.host_loss,
      'Pause playback and mute the DAC. Refresh while idle and fault-free.');
  }
  async edit(before,command,slotName,value) {
    const slot=['USER1','USER2','USER3'].indexOf(slotName)+1;
    requireOK(slot && before.discovery.capabilities&16,'No editable slot');
    const old=before.profiles[slotName], rev=old.revision;
    await this.begin();
    if(command==='mic' || command==='mic-gain') {
      const previous=before.health.microphone, gain=command==='mic-gain';
      requireOK(previous && slot===1 && this.caps&64,'Microphone unavailable.');
      requireOK(gain ? Number.isFinite(value) && value>=-24 && value<=0 && Number.isInteger(value/-1.5)
                     : typeof value==='boolean','Invalid microphone setting.');
      const now=captureReport(await this.ask(27));
      requireOK(previous.epoch===now.epoch && previous.requested===now.requested &&
        previous.requested_gain_db===now.requested_gain_db,'Microphone state changed. Refresh first.');
      const payload=gain?[77,71,76,value/-1.5]:[77,73,67,+value];
      const ack=captureReport(await this.ask(27,1,now.epoch,0,payload));
      const next=await this.snapshot(before);
      requireOK([ack,next.health.microphone].every(m=>m && m.requested===(gain?now.requested:value) &&
        m.requested_gain_db===(gain?value:now.requested_gain_db)),'Microphone readback mismatch.');
      return next;
    }
    const live=await this.profile(slot);
    requireOK(live.revision===rev && same(old.wire,live.wire),'The bank changed. Refresh first.');
    let raw,setting;
    if(command==='personal') {
      requireOK(live.personal.every((b,i)=>same(b,old.personal[i])),'Personal EQ changed. Refresh first.');
      requireOK(Array.isArray(value) && value.length===6);
      const payload=[1];
      for(const b of value) {
        requireOK(Array.isArray(b) && b.length===3 && b.every(Number.isInteger));
        const [hz,q,gain]=b;
        requireOK(!b.some(Boolean) || (hz>=20 && hz<=20000 && q>=1 && q<=200 && Math.abs(gain)<=120),
          'Personal EQ band is outside the supported range.');
        payload.push(hz&255,hz>>8,q,gain&255);
      }
      await this.ask(23,slot,rev,0,payload);
    } else if(command==='name') {
      requireOK(live.name===old.name,'Name changed. Refresh first.');
      requireOK(/^[ -~]{1,8}$/.test(value) && value.trim() && value===value.toUpperCase(),'Use 1–8 printable ASCII characters.');
      await this.ask(15,slot,rev,0,[1,...new TextEncoder().encode(value)]);
    } else if(command==='profile'||command==='eq'||command==='autoeq') {
      requireOK(rev!==0xffffffff);
      raw=command==='profile'?encodeProfile(value):encodeEQ(live.wire,command==='autoeq'?parseAutoEQ(value):value);
      validateEQ(raw);
      for(let k=0;k<(raw[6]?3:2);++k) await this.ask(3,slot,rev,k,raw.slice(k*34,k*34+34));
      await this.ask(4,slot,rev);
    } else if(command==='select') await this.ask(12,slot,rev);
    else if(command==='save') requireOK(await this.keep(slot,rev),'This needs newer DAC firmware.');
    else if(command==='renderer') {
      requireOK(['selected','strength','trim_tenths','direct','early','late'].every(
        k=>live.renderer[k]===old.renderer[k]),'Renderer changed. Refresh first.');
      requireOK(value.length===7 && value[0]===1 && rendererNames[value[1]]);
      await this.ask(21,slot,rev,0,[1,...value]);
    } else if(command==='listen') {
      requireOK(listeningFields.every(k=>live.listening[k]===old.listening[k]),'Listening settings changed. Refresh first.');
      await this.ask(19,slot,rev,0,[1,...listeningFields.map(k=>value[k])]);
    } else if(Object.hasOwn(preferenceBits,command)){
      requireOK(slot===1);
      const g=await this.ask(16,1,rev), prefs=await this.ask(13,1,rev);
      requireOK(g[26]===before.settings.steps && prefs[27]===before.health.host_loss &&
        prefs[28]===Number(before.health.host_muted) && prefs[29]===before.settings.brightness &&
        prefs[30]===before.settings.class_ab && prefs[31]===before.settings.dre,
        'Volume or preferences changed. Refresh before applying.');
      if(command==='filter') requireOK((prefs[32]&32) && prefs[34]===before.health.filter,
        'Filter unavailable or changed.');
      if(command==='gain'){
        requireOK([1,3].includes(prefs[35]) && prefs[35]===before.health.range_mask &&
          prefs[36]===before.health.gain,'Output range unavailable or changed.');
        if(value===1){
          requireOK(prefs[35]===3,'High range is not qualified on this board.');
        }
      }
      await this.ask(14,1,rev,0,prefBytes(command,value,g[26]));
    } else if(command==='genre') {
      requireOK(slot===1 && Number.isInteger(value) && value>=0 && value<genreNames.length,'Unknown EQ preset.');
      const g=await this.ask(16,1,rev);
      requireOK(g[36] && readGenre(g)===before.health.genre && g[33]===before.settings.bypass &&
                (await this.ask(13,1,rev))[26]===before.settings.selected,'Refresh to check preset support and selection.');
      await this.ask(16,1,rev,0,[0,2,...Array(9).fill(0),value]);
    } else if(globals.includes(command)) {
      requireOK(slot===1);
      const index=globals.indexOf(command),mask=1<<index;
      setting=command==='balance'?value+12:Number(value);
      requireOK(Number.isInteger(setting) && setting>=0 && setting<=globalLimits[index] &&
        (command!=='steps' || [60,120].includes(setting)),'Invalid setting');
      const g=await this.ask(16,1,rev);
      requireOK(g[26+index]===before.settings[command],'Setting changed. Refresh.');
      if(command==='steps'){
        const prefs=await this.ask(13,1,rev);
        requireOK(prefs[27]===before.health.host_loss && prefs[28]===Number(before.health.host_muted),
          'Volume changed. Refresh before changing resolution.');
      }
      await this.ask(16,1,rev,0,[mask&255,mask>>8,...Array(index).fill(0),setting]);
    } else throw Error('Unsupported edit');
    const after=await this.snapshot(before), bank=after.profiles[slotName], r=bank.renderer;
    // Load and Save can replace profiles.
    let ok=command==='select' || command==='save' || bank.revision===rev+(raw?1:0);
    if(raw) ok=ok && same(raw,bank.wire);
    if(command==='select') ok=ok && after.settings.selected===slot && !after.settings.bypass && !after.health.genre;
    if(command==='save') ok=ok && after.settings.selected===slot && !after.health.changed;
    if(command==='genre') ok=ok && after.health.genre===value && !after.settings.bypass &&
      after.settings.selected===before.settings.selected && after.health.host_loss===before.health.host_loss &&
      after.health.host_muted===before.health.host_muted;
    if(command==='personal') ok=ok && value.every((b,i)=>same(b,bank.personal[i]));
    if(command==='name') ok=ok && bank.name===value;
    if(Object.hasOwn(preferenceBits,command)){
      if(command==='gain') ok=ok && after.health.gain===value &&
        after.health.range_mask===before.health.range_mask;
      if(command==='filter') ok=ok && after.health.filter===value;
      ok=ok && after.health.host_muted===before.health.host_muted &&
        after.health.host_loss===(command==='loss'?value:before.health.host_loss) &&
        ['brightness','dre','class_ab'].every(k=>after.settings[k]===(command===k?value:before.settings[k]));
    }
    if(globals.includes(command)) ok=ok && after.settings[command]===setting;
    if(command==='loss') ok=ok && after.settings.steps===before.settings.steps;
    if(command==='steps'){
      const loss=before.health.host_loss;
      ok=ok && after.health.host_loss===loss+(setting===60?loss%2:0) &&
        after.health.host_muted===before.health.host_muted;
    }
    if(command==='listen') ok=ok && listeningFields.every(k=>value[k]===bank.listening[k]);
    if(command==='renderer') ok=ok && same(value,[r.bank,rendererNames.indexOf(r.selected),
      r.strength,r.trim_tenths,r.direct,r.early,r.late]);
    requireOK(ok,'Readback mismatch. Refresh before retrying.');
    return after;
  }
}

// Match the native backup digest. The schema distinguishes decimal EQ
// values from integer fields even when a value has no fractional part.
function backupJSON(value,key='',parent='') {
  if(Array.isArray(value)) return '['+value.map(v=>backupJSON(v)).join(', ')+']';
  if(value && typeof value==='object')
    return '{'+Object.keys(value).sort().map(k=>JSON.stringify(k)+': '+backupJSON(value[k],k,key)).join(', ')+'}';
  if(parent!=='settings' && Number.isInteger(value) && ['q','db','preamp_db','crossfeed'].includes(key))
    return value.toFixed(1);
  requireOK(value!==undefined,'Missing backup field');
  return JSON.stringify(value);
}
// Start an independent comparison without reading the live DAC or
// modifying an existing backup. Use the same encoder as a live export.
async function listeningSet(profile,selected,matchLevels=false){
  const recipe=__LISTENING_SET__;
  const {filter,...settings}=recipe.settings;
  requireOK(userSlots.includes(selected) && profile?.eq && profile.bands?.length,
    'Choose a starting slot and include at least one enabled EQ filter.');
  const wire=encodeEQ(new Uint8Array(102),profile);
  const snapshot={discovery:{capabilities:16},health:{filter},profiles:{},
    settings:{...settings,selected:userSlots.indexOf(selected)+1}};
  for(const k of userSlots){
    const {name,renderer}=recipe.slots[k];
    const [bank,id,strength,trim_tenths,direct,early,late]=renderer;
    snapshot.profiles[k]={name,revision:0,profile:decodeEQ(wire),wire,
      listening:recipe.listening,personal:Array.from({length:6},()=>[0,0,0]),
      renderer:{bank,selected:rendererNames[id],strength,trim_tenths,direct,early,late}};
  }
  const target=matchLevels?withMatchedTrims(snapshot,await firmwareLevelPlan(snapshot)):snapshot;
  const text=await profileBackup(target);
  await backupSnapshot(text);
  return text;
}
function backupFields(snapshot) {
  const {selected,...settings}=snapshot.settings;
  requireOK(snapshot.discovery.capabilities&16 && selected>=1 && selected<=3,'No editable profiles');
  // Existing backup schema identifier, shared with host/omel.py.
  const body={device:'Open Melody injected UAC2',version:1,
    selected_slot:'USER'+selected,settings,user_slots:{}};
  for(const slot of ['USER1','USER2','USER3']) {
    const {name,revision,profile,listening,personal,renderer:r}=snapshot.profiles[slot];
    requireOK(/^[ -~]{1,8}$/.test(name) && name.trim() && name===name.toUpperCase(),'Invalid slot name');
    const bank=body.user_slots[slot]={name,revision,profile,listening};
    if(personal.some(b=>b.some(Boolean))) bank.personal=personal;
    if(r.selected!=='off') bank.renderer=[r.bank,rendererNames.indexOf(r.selected),
      r.strength,r.trim_tenths,r.direct,r.early,r.late];
    if(bank.renderer || bank.personal) body.version=2;
  }
  if(snapshot.health?.filter!==undefined) {
    prefBytes('filter',snapshot.health.filter);
    body.version=3;
    settings.filter=snapshot.health.filter;
  }
  return body;
}
// Compare only persisted fields. Meter ticks and playback state can change
// between reads. Names, slot selection and preferences can change without
// increasing the EQ revision, so a revision check alone is insufficient.
async function stableProfiles(link,previous) {
  const first=backupJSON(backupFields(previous || await link.snapshot()));
  const current=await link.snapshot();
  requireOK(backupJSON(backupFields(current))===first,
    'Settings changed during backup. Refresh and retry.');
  return current;
}
async function profileBackup(snapshot) {
  const body={...backupFields(snapshot),time:new Date().toISOString()};
  const data=new TextEncoder().encode(backupJSON(body));
  body.sha256=Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256',data)),
    b=>b.toString(16).padStart(2,'0')).join('');
  return backupJSON(body)+'\n';
}

// Read-only comparison. Never feed imported values into a write command.
async function compareBackup(text,snapshot) {
  const {sha256,...saved}=JSON.parse(text);
  const current=JSON.parse(await profileBackup(snapshot));
  const slots=['USER1','USER2','USER3'];
  const keys=o=>Object.keys(o).sort();
  const object=o=>o && typeof o==='object' && !Array.isArray(o);
  requireOK(saved.device===current.device && [1,2,3].includes(saved.version) &&
    typeof saved.time==='string' && slots.includes(saved.selected_slot) &&
    object(saved.settings) && object(saved.user_slots) &&
    JSON.stringify(keys(saved.user_slots))===JSON.stringify(slots) &&
    keys(saved).length===6,'Unsupported profile backup.');
  const bytes=new TextEncoder().encode(backupJSON(saved));
  const actual=Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256',bytes)),
    b=>b.toString(16).padStart(2,'0')).join('');
  requireOK(actual===sha256,'Backup integrity failure.');
  if(saved.version===3) {
    prefBytes('filter',saved.settings.filter);
    if(current.settings.filter===undefined){
      requireOK(saved.settings.filter===0,'This backup needs a converter filter unavailable on this device.');
      delete saved.settings.filter;
    }
  } else {
    requireOK(!Object.hasOwn(saved.settings,'filter'),'Unexpected filter field in older backup.');
    delete current.settings.filter; // Older backups leave the current filter unchanged.
  }
  for(const bank of Object.values(saved.user_slots))
    requireOK(object(bank) && Number.isInteger(bank.revision) && bank.revision>=0 &&
      bank.revision<=0xffffffff,'Invalid slot metadata.');
  return configurationChanges(saved,current);
}

// Live restores leave unsupported legacy preferences untouched. Two files
// instead compare their exact sets of fields, as in Python compare-backups.
function configurationChanges(saved,current) {
  const changes=[];
  if(saved.selected_slot!==current.selected_slot) changes.push('selected_slot');
  function compare(label,a,b) {
    for(const key of [...new Set([...Object.keys(a),...Object.keys(b)])].sort()) {
      if(label!=='settings' && key==='revision') continue;
      if(!Object.hasOwn(a,key) || !Object.hasOwn(b,key) || backupJSON(a[key])!==backupJSON(b[key]))
        changes.push(label+'.'+key);
    }
  }
  compare('settings',saved.settings,current.settings);
  for(const slot of userSlots) {
    const bank=saved.user_slots[slot];
    compare(slot,bank,current.user_slots[slot]);
  }
  return changes;
}

async function compareProfileFiles(before,after) {
  const left=backupFields(await backupSnapshot(before));
  const right=backupFields(await backupSnapshot(after));
  const changes=configurationChanges(left,right);
  const revisions=Object.fromEntries(userSlots.map(k=>[k,
    [left.user_slots[k].revision,right.user_slots[k].revision]]));
  return {same_configuration:!changes.length,changes,revisions};
}

// Encode a checked live snapshot only. Preserve all 102 bytes of each
// downloaded EQ/scene bank. Do not carry live volume or controller tokens.
function settingsCRC(record) {
  new Uint8Array(memory.buffer,2048,480).set(record.subarray(0,480));
  return wasm.settings_crc(2048)>>>0;
}
const strengthsOf=p=>[0,3,6].map(n=>(p[330]|p[331]<<8)>>n&7);
function recordExtras(p) {
  const flags=p[10], genre=flags>>4;
  requireOK(!(flags&128) && p[11]<=16 && !((p[330]|p[331]<<8)>>9) && strengthsOf(p).every(n=>n<=5) &&
    !(genre && p[340]),'Invalid saved settings.');
  return {high_range:!!(flags&1),spdif:!!(flags&2),microphone:!(flags&4),usb_class:flags&8?1:2,
    genre:genre?genreNames[genre]:null,mic_attenuation:p[11],strengths:strengthsOf(p).map(n=>20*n)};
}
function sealRecord(p) {
  view(p).setUint32(480,settingsCRC(p),true);
  p.set(new TextEncoder().encode('DONE'),484);
  return p;
}
// The same settings without the additions of OMS4 (src/settings.c). The
// JSON backup holds only these.
function baseRecord(p) {
  recordExtras(p);
  const out=p.slice();
  const extra=p[3]===52?[10,11,15,121,227,330,331]:[10,11,330,331];
  const more=extra.some(i=>p[i]);
  for(const i of extra) out[i]=0;
  requireOK(word(p,0)===(more?0x34534d4f:p[479]?0x33534d4f:0x32534d4f),'Unsupported settings version.');
  out[3]=p[479]?51:50;
  return sealRecord(out);
}
function startupRecord(snapshot) {
  const p=new Uint8Array(488), v=view(p), s=snapshot.settings;
  const text=new TextEncoder();
  const range=(n,max)=>Number.isInteger(n) && n>=0 && n<=max;
  requireOK(snapshot.discovery.capabilities&16 && range(s.selected,3) && s.selected &&
    range(s.brightness,100) && range(s.class_ab,1) && range(s.dre,1) &&
    [60,120].includes(s.steps) && globals.every((k,i)=>range(s[k],globalLimits[i])),
    'Invalid device preferences.');
  const index=snapshot.health?.filter===undefined?0:snapshot.health.filter;
  requireOK(range(index,4),'Invalid converter filter.');
  p[479]=index;
  p.set(text.encode(index?'OMS3':'OMS2')); p[4]=1; p[8]=s.selected; p[9]=s.brightness;
  p.set([1,...globals.map(k=>s[k]),s.class_ab,s.dre],332);
  for(let i=0;i<3;i++) {
    const slot=snapshot.profiles['USER'+(i+1)], q=344+45*i;
    validateEQ(slot.wire);
    p[12+106*i]=1;
    p.set(slot.wire,16+106*i);
    requireOK(/^[ -~]{1,8}$/.test(slot.name) && slot.name.trim() &&
      slot.name===slot.name.toUpperCase(),'Invalid slot name.');
    p.set(text.encode(slot.name),q);
    const listening=listeningFields.map(k=>slot.listening[k]);
    const [mode,strength,trim,...levels]=listening;
    requireOK(range(mode,14) && range(trim,120) &&
      [strength,...levels].every(n=>range(n,100) && n%20===0) &&
      (mode<=1)===(strength===0) && (mode<12 || strength===100),'Invalid listening preset.');
    p.set(listening,q+8);
    const r=slot.renderer, id=rendererNames.indexOf(r.selected);
    requireOK(id>=0,'Unknown renderer.');
    if(id) {
      requireOK(r.bank===1 && range(r.trim_tenths,120) &&
        [r.direct,r.early,r.late].every(n=>range(n,100)) && range(r.strength,100) &&
        r.strength%20===0 && (id===1)===(r.strength===0) &&
        (id===1 || (id>=5 && id<15) || r.strength===100),'Invalid renderer.');
      p.set([1,id,r.strength,r.trim_tenths,r.direct,r.early,r.late],q+14);
    }
    requireOK(slot.personal.length===6);
    slot.personal.forEach(([hz,quality,gain],j)=>{
      requireOK([hz,quality,gain].every(Number.isInteger) && ((!hz && !quality && !gain) ||
        (hz>=20 && hz<=20000 && quality>=1 && quality<=200 && Math.abs(gain)<=120)),
        'Invalid personal filter.');
      const at=q+21+4*j;
      v.setUint16(at,hz,true); p[at+2]=quality; v.setInt8(at+3,gain);
    });
  }
  v.setUint32(480,settingsCRC(p),true);
  p.set(text.encode('DONE'),484);
  return p;
}
// Only use on a pinned neutral Timbre template, optionally after profile edits.
function withUSBSerial(image,text,requireRecord=false) {
  if(!text && !requireRecord) return image;
  if(text===null) text='';
  requireOK(text.length<=16 && !/[^!-~]/.test(text),'Use 1–16 printable ASCII characters without spaces.');
  const marker=new TextEncoder().encode('TIMBRE-SERIAL-01');
  let start=-1;
  for(let i=0;i<=image.length-marker.length;i++){
    if(image[i]!==marker[0] || !same(marker,image.subarray(i,i+marker.length))) continue;
    requireOK(start<0 && i>=4100,'Ambiguous USB serial record.');
    start=i+marker.length;
  }
  requireOK(start>=0 && start+32<=image.length &&
    image.subarray(start,start+32).every((v,i)=>v===(i<16?0:255)),
    'Expected a neutral Timbre USB serial record.');
  const out=new Uint8Array(image);
  for(let i=0;i<text.length;i++){
    out[start+i]=text.charCodeAt(i);
    out[start+16+i]=255-out[start+i];
  }
  return out;
}

function startupLocation(image) {
  const prefix=new TextEncoder().encode('OMEL-PROFILES-0');
  let offset=-1, legacy=false, current=false;
  for(let i=0;i<image.length;i++) {
    if(image[i]!==prefix[0] || !same(prefix,image.subarray(i,i+prefix.length))) continue;
    const version=image[i+prefix.length];
    if(version<49 || version>51) continue;
    requireOK(offset<0 && i>=4100,'Ambiguous startup record.');
    legacy=version===49; current=version===51;
    offset=i+prefix.length+1;
  }
  requireOK(offset>=0 && offset+976<=image.length,'Choose a personal firmware template.');
  const old=image.subarray(offset,offset+488);
  requireOK(old[479]<=(legacy?0:4) && (current || old[3]!==52) &&
    word(old,484)===0x454e4f44 &&
    settingsCRC(old)===word(old,480) && old.every((n,i)=>(n^image[offset+488+i])===255),
    'Damaged startup record.');
  baseRecord(old);
  return {offset,legacy};
}

function recordSnapshot(p) {
  p=baseRecord(p);
  const v=view(p);
  const settings={selected:p[8],brightness:p[9],class_ab:p[342],dre:p[343]};
  globals.forEach((key,i)=>settings[key]=p[333+i]);
  const snapshot={discovery:{capabilities:16},health:{filter:p[479]},settings,profiles:{}};
  for(let i=0;i<3;i++) {
    const q=344+45*i, wire=p.slice(16+106*i,118+106*i);
    const name=String.fromCharCode(...p.subarray(q,q+8)).replace(/\0+$/,'');
    const listening=Object.fromEntries(listeningFields.map((k,j)=>[k,p[q+8+j]]));
    const [bank,id,strength,trim_tenths,direct,early,late]=p.subarray(q+14,q+21);
    const personal=Array.from({length:6},(_,j)=>{
      const at=q+21+j*4;
      return [v.getUint16(at,true),p[at+2],v.getInt8(at+3)];
    });
    snapshot.profiles[userSlots[i]]={name,revision:word(p,12+106*i),
      profile:decodeEQ(wire),wire,listening,personal,
      renderer:{bank,selected:rendererNames[id],strength,trim_tenths,direct,early,late}};
  }
  return snapshot;
}

function withStartupProfiles(image,snapshot) {
  const {offset,legacy}=startupLocation(image);
  const result=new Uint8Array(image);
  const next=startupRecord(snapshot);
  requireOK(!legacy || !next[479],'Nondefault filter requires a newer Timbre template.');
  result.set(next,offset);
  result.set(next.map(b=>b^255),offset+488);
  return result;
}

// Validate every requested setting before the first mutation. A restore is a
// sequence of separately verified RAM edits. It cannot be atomic across slots.
const userSlots=['USER1','USER2','USER3'];
function verifySameBanks(a,b){
  requireOK(same(startupRecord(a),startupRecord(b)) &&
    userSlots.every(k=>a.profiles[k].revision===b.profiles[k].revision) &&
    a.health.genre===b.health.genre && a.health.filter===b.health.filter && a.health.host_loss===b.health.host_loss && a.health.host_muted===b.health.host_muted,
    'Device changed. Refresh and review again.');
}
// Build an inert, validated profile snapshot. No transport or host gain
// is needed to prepare a startup image from a saved backup.
async function backupSnapshot(text){
  const saved=JSON.parse(text);
  // Permit Python's pretty printing and key order. Refuse duplicate keys,
  // escaped property names and unrecognized raw backup encodings.
  const tokens=text.match(/"(?:[^"\\]|\\.)*"|[^"\s]+/g);
  const normal=JSON.stringify(saved);
  const expected=normal.match(/"(?:[^"\\]|\\.)*"|[^"\s]+/g);
  const strip=t=>t.startsWith('"')?t:t.replace(/\.0(?=[,}\]]|$)/g,'');
  requireOK(tokens.map(strip).join('')===expected.join(''),'Use an unmodified Timbre backup.');
  const {filter,...settings}=saved.settings;
  const keys=[...globals,'class_ab','dre','brightness'];
  requireOK(Object.keys(settings).length===keys.length && keys.every(k=>Object.hasOwn(settings,k)),
    'Unexpected backup preferences.');
  const target={discovery:{capabilities:16},health:{filter},
    settings:{...settings,selected:userSlots.indexOf(saved.selected_slot)+1},profiles:{}};
  for(const k of userSlots){
    const b=saved.user_slots[k];
    requireOK(b && Array.isArray(b.personal??[]) && (!b.personal ||
      b.personal.every(row=>Array.isArray(row) && row.length===3)) &&
      b.listening && Object.keys(b.listening).length===listeningFields.length,
      'Invalid listening or personal settings.');
    const wire=encodeProfile(b.profile);
    requireOK(backupJSON(decodeEQ(wire))===backupJSON(b.profile),'Check EQ, scene or crossfeed in '+k+'.');
    const [bank,id,strength,trim_tenths,direct,early,late]=b.renderer??[1,0,0,0,0,0,0];
    target.profiles[k]={...b,wire,personal:b.personal??Array.from({length:6},()=>[0,0,0]),
      renderer:{bank,selected:rendererNames[id],strength,trim_tenths,direct,early,late}};
  }
  startupRecord(target);
  const normalized=JSON.parse(await profileBackup(target));
  for(const key of ['version','selected_slot','settings','user_slots'])
    requireOK(backupJSON(normalized[key])===backupJSON(saved[key]),'Unsupported backup fields.');
  requireOK(!(await compareBackup(text,target)).length,'Backup normalization failed.');
  return target;
}

async function planRestore(text,before){
  const changes=await compareBackup(text,before),saved=JSON.parse(text);
  const target=await backupSnapshot(text);
  const {filter,...settings}=saved.settings;
  const ops=[];
  for(const k of userSlots){
    const b=saved.user_slots[k], old=before.profiles[k];
    const changed=key=>changes.includes(k+'.'+key);
    if(changed('profile')){
      requireOK(old.revision<0xffffffff,'Bank revision exhausted.');
      ops.push(['profile',k,b.profile]);
    }
    for(const key of ['name','listening','personal','renderer']) if(changed(key))
      ops.push([key==='listening'?'listen':key,k,key==='renderer'?b.renderer??[1,0,0,0,0,0,0]:target.profiles[k][key]]);
  }
  requireOK(!(changes.includes('settings.steps') && saved.settings.steps===60 && before.health.host_loss%2),
    'Set volume to a whole dB first.');
  // The DAC holds edits to the profile that plays until they are saved.
  const playing=userSlots[before.settings.selected-1];
  if(before.health.changed!=null && (before.health.changed || ops.some(op=>op[1]===playing))) ops.push(['save',playing,null]);
  const select=changes.includes('selected_slot') || !!before.health.genre;
  if(select) ops.push(['select',saved.selected_slot,null]);
  for(const key of globals){
    const old=key==='bypass' && select?0:before.settings[key];
    if(old!==saved.settings[key]) ops.push([key,'USER1',saved.settings[key]-(key==='balance'?12:0)]);
  }
  // Single-field OMEL edits keep live volume and mute out of backups.
  for(const key of ['brightness','class_ab','dre'])
    if(changes.includes('settings.'+key)) ops.push([key,'USER1',settings[key]]);
  if(changes.includes('settings.filter')) ops.push(['filter','USER1',filter]);
  return ops;
}

async function restoreOrReset(link,before,text){
  let state=await link.snapshot();
  verifySameBanks(before,state);
  const rev=userSlots.map(k=>state.profiles[k].revision);
  if(text===null){
    requireOK(rev.every(x=>x<0xffffffff),'Bank revision exhausted.');
    const payload=new Uint8Array(20);
    payload.set(new TextEncoder().encode('DEFAULTS'));
    rev.forEach((v,i)=>view(payload).setUint32(8+i*4,v,true));
    await link.checkIdle(state);
    await link.ask(18,1,rev[0],0,payload);
    const after=await link.snapshot();
    const defaults={selected:1,steps:120,brightness:25,balance:12,dre:1,width:100,speakers:1};
    requireOK(!after.health.gain && after.health.filter===(before.health.filter===undefined?undefined:0) &&
      after.health.host_loss>=Math.max(80,before.health.host_loss) &&
      Object.entries(after.settings).every(([k,v])=>v===(defaults[k]??0)) &&
      userSlots.every((k,i)=>{
        const b=after.profiles[k];
        return b.name===k && b.revision===rev[i]+1 && !b.wire.some(Boolean) &&
          !b.personal.flat().some(Boolean) && b.renderer.selected==='off' &&
          same(listeningFields.map(f=>b.listening[f]),[0,0,0,100,0,0]);
      }),'Default settings readback failed.');
    return after;
  }
  const ops=await planRestore(text,state);
  for(const [cmd,k,value] of ops){
    await link.checkIdle(state);
    state=await link.edit(state,cmd,k,value);
    requireOK(state.health.host_muted && state.health.host_loss===before.health.host_loss,'Device gain changed.');
    requireOK(state.health.filter===(cmd==='filter'?value:before.health.filter),'Device filter changed.');
    if(cmd==='profile') rev[userSlots.indexOf(k)]++;
  }
  requireOK(!(await compareBackup(text,state)).length &&
    userSlots.every((k,i)=>state.profiles[k].revision===rev[i]),'Restore verification failed.');
  return state;
}

// Sources are immutable snapshots returned by backupSnapshot. Slot indices
// always refer to those originals, including swaps and duplicate copies.
async function arrangeProfiles(base, choices, start) {
  requireOK(userSlots.includes(start) && choices.length===3,'Choose three profiles and a startup slot.');
  const target={...base,settings:{...base.settings,selected:userSlots.indexOf(start)+1},profiles:{}};
  for(const [i,{source,slot,name,eqText}] of choices.entries()){
    requireOK(userSlots.includes(slot),'Unknown source slot.');
    const bank=structuredClone(source.profiles[slot]);
    requireOK(typeof name==='string' && /^[ -~]{1,8}$/.test(name) && name.trim(),
              'Use 1–8 printable ASCII characters for '+userSlots[i]+'.');
    bank.name=name.toUpperCase();
    bank.revision=0;
    if(eqText!==undefined){
      bank.wire=encodeEQ(bank.wire,parseAutoEQ(eqText));
      bank.profile=decodeEQ(bank.wire);
    }
    target.profiles[userSlots[i]]=bank;
  }
  const text=await profileBackup(target);
  await backupSnapshot(text);
  return text;
}
