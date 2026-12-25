// SPDX-License-Identifier: Apache-2.0
// The DAC's built-in USB downloader and a complete, verified installation.
// No device access happens on load.
const ROM_FILTER={vendorId:0x0666,productId:0x0888};
// Timbre saves its settings from programEnd to deviceData.
const FLASH={base:0x48000000,size:0x40000,sector:0x1000,slice:256,programEnd:0x36000,deviceData:0x38000,
  processor:0x49014480,id:0x00c86516};
// Stock programs this installer may replace or restore, by SHA-256.
const STOCK={'b8a0184b994a9ee54844ec45dfe0843fd14cd4ec4ce7152a274851aa59363262':'FiiO V1.3.0'};
// The firmware inside this page. build.py fills it in.
const bundledProgram={pin:'__TIMBRE_PIN__',payload:'__TIMBRE_PROGRAM__'};
const sha256=async bytes=>Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256',bytes)),
  b=>b.toString(16).padStart(2,'0')).join('');
const crcTable=Uint32Array.from({length:256},(_,n)=>{
  for(let k=0;k<8;k++) n=n&1?n>>>1^0xedb88320:n>>>1;
  return n;
});
function crc32(bytes) {
  let c=~0;
  for(const b of bytes) c=crcTable[(c^b)&255]^c>>>8;
  return ~c>>>0;
}
const sameBytes=(a,b)=>a.length===b.length && a.every((v,i)=>v===b[i]);

// Header rules shared by the original program and Timbre. Never proof that
// a program boots.
async function validateProgram(bytes,type) {
  const data=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);
  const u32=i=>data.getUint32(i,true), tag=i=>String.fromCharCode(...bytes.subarray(i,i+4));
  const base=FLASH.base;
  if(bytes.length<4100 || bytes.length>(type==='open'?FLASH.programEnd:FLASH.deviceData) || bytes.length%4 ||
      tag(4)!=='SPV@' || u32(8)!==base+4096 || (u32(12)&3)!==1 ||
      (type==='open' && u32(12)!==0x4f414d41) || u32(16)!==49152 ||
      u32(28)!==4 || tag(32)!=='CPU\0' || u32(36)!==base || u32(40)!==bytes.length)
    throw Error('Unexpected Melody header or file size.');
  for(const [i,name] of ['MOD','PBK','EXT'].entries()) {
    const start=48+i*16;
    if(tag(start)!==name+'\0' || u32(start+4)!==base+FLASH.deviceData || u32(start+8) || u32(start+12))
      throw Error('Unexpected device tail reference.');
  }
  for(const field of [20,24]) {
    const start=u32(field)-base, end=bytes.indexOf(0,start);
    if(start<96 || end<=start || bytes.subarray(start,end).some(c=>c<32 || c>126))
      throw Error('Invalid build metadata.');
  }
  if(bytes.reduce((n,b,i)=>n+(i>=44 && i<48?0:b),0)!==u32(44)) throw Error('ROM checksum mismatch.');
  if(type==='open') {
    const code=Uint8Array.of(...bytes.subarray(0,4),...bytes.subarray(96,0x4a0),...bytes.subarray(4096,4100));
    if(await sha256(code)!=='__RECOVERY_SHA256__')
      throw Error('Unrecognized Timbre recovery code or entry jumps.');
  }
}
// The program at the start of a full flash image: Timbre, a known original
// version, or an error.
async function flashProgram(chip) {
  requireOK(chip.length===FLASH.size,'Expected a complete 256 KiB backup.');
  const size=new DataView(chip.buffer,chip.byteOffset).getUint32(40,true);
  requireOK(size>=4100 && size<=FLASH.programEnd && size%4===0,'No recognized program found.');
  const bytes=chip.slice(0,size), digest=await sha256(bytes);
  await validateProgram(bytes,STOCK[digest]?'stock':'open');
  return {bytes,digest,name:STOCK[digest] || 'Timbre'};
}

// One request at a time. exchange() sends 512 bytes and resolves to one reply.
class RomSession {
  constructor(exchange,{write=false}={}) { this.exchange=exchange; this.write=write; }
  static request(op,body=[],flag=0) {
    const n=body.length, out=new Uint8Array(512), v=new DataView(out.buffer);
    requireOK(n<=494,'Downloader request too long.');
    out.set([0x42,0x55,0x58,0x58,op,1,0,flag]);
    v.setUint16(8,n,true);
    v.setUint32(10,crc32(out.subarray(0,10)),true);
    out.set(body,14);
    if(n) v.setUint32(14+n,crc32(out.subarray(14,14+n)),true);
    return out;
  }
  static reply(op,a) {
    requireOK(a.length>=14 && a.length<=512,'Short downloader reply.');
    const v=new DataView(a.buffer,a.byteOffset,a.byteLength), n=v.getUint16(8,true);
    requireOK(a[0]===0x42 && a[1]===0x55 && a[2]===0x58 && a[3]===0x58 && a[4]===op && a[5]===2,
      'Unexpected downloader reply.');
    requireOK(v.getUint32(10,true)===crc32(a.subarray(0,10)),'Corrupt downloader reply.');
    requireOK(!n || 18+n<=a.length,'Short downloader reply.');
    const body=a.slice(14,14+n);
    requireOK(!n || v.getUint32(14+n,true)===crc32(body),'Corrupt downloader data.');
    return body;
  }
  async call(op,body,flag) {
    requireOK(this.write || (op!==0x20 && op!==0x21),'This session is read only.');
    return RomSession.reply(op,await this.exchange(RomSession.request(op,body,flag)));
  }
  static region(offset,length) {
    const q=new Uint8Array(16), v=new DataView(q.buffer);
    v.setUint32(0,FLASH.base+offset,true);
    v.setUint32(4,length,true);
    v.setUint32(8,FLASH.slice,true);
    return q;
  }
  async identify() {
    const a=await this.call(0x10,[],1);
    requireOK(a.length===44 && new DataView(a.buffer).getUint32(40,true)===FLASH.processor,'This is not the expected processor.');
    const b=await this.call(0x25);
    requireOK(b.length===4 && new DataView(b.buffer).getUint32(0,true)===FLASH.id,'This is not the expected flash memory.');
  }
  async readAll(progress=()=>{}) {
    const chip=new Uint8Array(FLASH.size);
    await this.call(0x22,RomSession.region(0,FLASH.size));
    for(let at=0;at<chip.length;at+=FLASH.slice) {
      const part=await this.call(0x23);
      requireOK(part.length===FLASH.slice,'Unexpected flash read size.');
      chip.set(part,at);
      if(!(at&0x1fff)) progress(at/chip.length);
    }
    return chip;
  }
  // Selecting the region erases the sector. Never repeat after an error.
  async writeSector(index,data) {
    requireOK(Number.isInteger(index) && index>=0 && (index+1)*FLASH.sector<=FLASH.programEnd &&
      data.length===FLASH.sector,'Sector outside the program area.');
    await this.call(0x20,RomSession.region(index*FLASH.sector,FLASH.sector));
    for(let at=0;at<data.length;at+=FLASH.slice) {
      const a=await this.call(0x21,data.subarray(at,at+FLASH.slice));
      requireOK(a.length && a[0]===0,'The DAC reported a write error.');
    }
  }
}
const changedSectors=(from,to)=>{
  const list=[];
  for(let i=0;i<FLASH.size/FLASH.sector;i++) {
    const at=i*FLASH.sector;
    if(!sameBytes(from.subarray(at,at+FLASH.sector),to.subarray(at,at+FLASH.sector))) list.push(i);
  }
  return list;
};
class InstallError extends Error {
  // state: untouched, restored or incomplete. damaged: the program in the DAC
  // was not recognized, so it may be half written and must stay in update mode.
  constructor(message,state,damaged=false) { super(message); this.state=state; this.damaged=damaged; }
}
/* Read, back up, write, verify, then restart. options:
 *   image      validated program to install
 *   saveBackup async (chip, installed) => true once the file was read back
 *   approve    async ({installed, sectors}) => boolean, last chance to stop
 *   repair     earlier 256 KiB backup of this same DAC, only used when the
 *              installed program is damaged
 *   progress   (text, fraction) */
async function installProgram(exchange,{image,saveBackup,approve,repair,progress=()=>{},pause=ms=>new Promise(r=>setTimeout(r,ms))}) {
  const rom=new RomSession(exchange,{write:true});
  let before, writing=false, damaged=true;
  async function apply(from,to,label) {
    const list=changedSectors(from,to);
    requireOK(list.every(i=>(i+1)*FLASH.sector<=FLASH.programEnd),'The change would touch protected settings.');
    // Sector zero holds the entry code. Replace it last.
    const order=[...list.filter(i=>i),...list.filter(i=>!i)];
    for(const [n,i] of order.entries()) {
      progress(label,n/order.length);
      await pause(300);
      writing=true;
      await rom.writeSector(i,to.subarray(i*FLASH.sector,(i+1)*FLASH.sector));
    }
    progress('Checking every byte',0);
    const after=await rom.readAll(f=>progress('Checking every byte',f));
    requireOK(sameBytes(after,to),'The DAC does not match the firmware after writing.');
  }
  let expected;
  try {
    requireOK(image.length<=FLASH.programEnd,'Program too large.');
    image=image.slice();
    const digest=await sha256(image);
    await validateProgram(image,STOCK[digest]?'stock':'open');
    await rom.identify();
    before=await rom.readAll(f=>progress('Reading the DAC',f/2));
    const again=await rom.readAll(f=>progress('Reading the DAC',.5+f/2));
    requireOK(sameBytes(before,again),'Two reads of the DAC differ. Check the cable and use a direct USB port.');
    let installed;
    try {
      installed=await flashProgram(before);
      damaged=false;
    } catch(e) {
      requireOK(repair,'The installed firmware is not recognized, so nothing was changed. '+e.message);
      installed=await flashProgram(repair);
      // Saved settings may be newer than the backup. They are left alone.
      requireOK(sameBytes(before.subarray(FLASH.deviceData),repair.subarray(FLASH.deviceData)),
        'That backup is from a different DAC.');
      installed={...installed,name:'damaged '+installed.name};
    }
    expected=before.slice();
    expected.fill(255,0,FLASH.programEnd);
    expected.set(image);
    const sectors=changedSectors(before,expected);
    if(!sectors.length) {
      let restarted=true;
      try { await rom.call(0x24); } catch { restarted=false; }
      return {state:'current',installed,sectors,restarted};
    }
    requireOK(await saveBackup(before.slice(),installed)===true,'The backup was not saved, so nothing was changed.');
    requireOK(await approve({installed,sectors})===true,'Stopped before any change.');
    await apply(before,expected,'Writing the firmware');
    // Everything is verified. A lost restart reply is not a failure.
    let restarted=true;
    try { await rom.call(0x24); } catch { restarted=false; }
    return {state:'installed',installed,sectors,restarted};
  } catch(e) {
    if(!writing) throw new InstallError(e.message,'untouched',damaged);
    // One attempt to put the old contents back on this same connection.
    try {
      await pause(1000);
      await rom.identify();
      const now=await rom.readAll(f=>progress('Checking what was written',f));
      requireOK(sameBytes(now.subarray(FLASH.programEnd),before.subarray(FLASH.programEnd)),'Settings area changed.');
      await apply(now,before,'Restoring the previous firmware');
    } catch(second) {
      throw new InstallError(e.message+' Restoring the previous firmware also failed: '+second.message,'incomplete');
    }
    throw new InstallError(e.message,'restored',damaged);
  }
}
// Back up only. This session cannot erase or write.
async function inspectDAC(exchange,progress=()=>{}) {
  const rom=new RomSession(exchange);
  await rom.identify();
  const chip=await rom.readAll(f=>progress('Reading the DAC',f/2));
  requireOK(sameBytes(chip,await rom.readAll(f=>progress('Reading the DAC',.5+f/2))),
    'Two reads of the DAC differ. Check the cable and use a direct USB port.');
  const installed=await flashProgram(chip).catch(()=>null);
  // Restarting a half written program could end the way back to update mode.
  if(installed) await rom.call(0x24).catch(()=>{});
  return {chip,installed};
}
// WebHID presents the downloader as one unnumbered 512-byte report.
function romExchange(device,{sendMs=2000,replyMs=5000}={}) {
  let waiting=null, broken='';
  const fail=text=>{broken=text; waiting?.reject(Error(text)); waiting=null;};
  const receive=e=>{
    if(!waiting) { broken='Unexpected data from the downloader.'; return; }
    const w=waiting;
    waiting=null;
    w.resolve(new Uint8Array(e.data.buffer.slice(e.data.byteOffset,e.data.byteOffset+e.data.byteLength)));
  };
  device.addEventListener('inputreport',receive);
  const exchange=async request=>{
    // A late reply must never be taken for the next one.
    requireOK(!broken && !waiting,broken || 'The downloader is busy.');
    let timer;
    const reply=new Promise((resolve,reject)=>{waiting={resolve,reject};});
    const timeout=ms=>new Promise((_,reject)=>{timer=setTimeout(()=>reject(Error('The downloader did not answer.')),ms);});
    try {
      reply.catch(()=>{});
      await Promise.race([device.sendReport(0,request),timeout(sendMs)]);
      clearTimeout(timer);
      return await Promise.race([reply,timeout(replyMs)]);
    } catch(e) { waiting=null; throw e; }
    finally { clearTimeout(timer); }
  };
  exchange.close=()=>{device.removeEventListener('inputreport',receive); fail('Disconnected.');};
  return exchange;
}
// The original firmware restarts into the downloader on this one report.
const stockEntry=device=>device.sendReport(0x4b,Uint8Array.of(1,255,...new Uint8Array(61)));
const hasStockEntry=device=>device.collections.some(c=>c.outputReports?.some(r=>r.reportId===0x4b));
