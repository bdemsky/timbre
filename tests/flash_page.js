// SPDX-License-Identifier: Apache-2.0
// The real firmware page in Chrome against a simulated DAC in update mode.
// No device access: WebHID and the file picker are stand-ins.
'use strict';
const fs=require('fs'), os=require('os'), path=require('path');
const {spawnSync}=require('child_process');
const html=fs.readFileSync('docs/flash.html','utf8');
const from=html.lastIndexOf('<script>')+8, to=html.lastIndexOf('</script>');
const chrome=process.env.CHROME || ['/Applications/Google Chrome.app/Contents/MacOS/Google Chrome','/usr/bin/google-chrome','/usr/bin/chromium'].find(fs.existsSync);
if(!chrome) { console.log('SKIP: no Chrome for the firmware page. Set CHROME.'); process.exit(); }
function before() {
  const fake=window.fake={restarts:0,erased:0,fault:()=>false,saved:[],granted:false};
  const listeners=new Set();
  const device=fake.device={vendorId:0x0666,productId:0x0888,opened:false,collections:[],
    addEventListener:(_,f)=>listeners.add(f),removeEventListener:(_,f)=>listeners.delete(f),
    async open(){this.opened=true;},async close(){this.opened=false;},
    async sendReport(id,q) {
      const v=new DataView(q.buffer), op=q[4], n=v.getUint16(8,true), body=q.slice(14,14+n), b=new DataView(body.buffer);
      if(fake.fault(op)) throw Error('unplugged');
      let out=new Uint8Array(0);
      if(op===0x10) {out=new Uint8Array(44);new DataView(out.buffer).setUint32(40,0x49014480,true);}
      else if(op===0x25) {out=new Uint8Array(4);new DataView(out.buffer).setUint32(0,0xc86516,true);}
      else if(op===0x22) fake.at=0;
      else if(op===0x23) out=fake.chip.slice(fake.at,fake.at+=256);
      else if(op===0x20) {fake.at=b.getUint32(0,true)-0x48000000;fake.chip.fill(255,fake.at,fake.at+4096);++fake.erased;}
      else if(op===0x21) {fake.chip.set(body,fake.at);fake.at+=256;out=new Uint8Array(4);}
      else if(op===0x24) ++fake.restarts;
      const a=new Uint8Array(512), w=new DataView(a.buffer);
      a.set([0x42,0x55,0x58,0x58,op,2,0,0]);
      w.setUint16(8,out.length,true);w.setUint32(10,crc32(a.subarray(0,10)),true);
      a.set(out,14);
      if(out.length) w.setUint32(14+out.length,crc32(out),true);
      queueMicrotask(()=>listeners.forEach(f=>f({data:new DataView(a.buffer)})));
    }};
  Object.defineProperty(Navigator.prototype,'hid',{value:{
    getDevices:async()=>fake.granted?[device]:[],requestDevice:async()=>{fake.granted=true;return [device];}}});
  window.showSaveFilePicker=async({suggestedName})=>({createWritable:async()=>({write:async d=>{fake.saved.push([suggestedName,d.slice()]);},close:async()=>{}}),
    getFile:async()=>new Blob([fake.saved.at(-1)[1]])});
  window.confirm=()=>true;
}
async function drive() {
  const result={checked:0};
  const ok=(v,why)=>{if(!v) throw Error(why+' | '+el('installStatus').textContent);++result.checked;};
  const says=text=>el('installStatus').textContent.includes(text);
  const pick=(id,v)=>{el(id).value=v;el(id).onchange();};
  const wait=async()=>{for(let i=0;i<20000 && (i<2 || busy);i++) await new Promise(r=>setTimeout(r,20));ok(!busy,'hangs');};
  const press=async id=>{ok(!el(id).disabled,id+' is disabled');el(id).click();await wait();};
  const file=bytes=>{const t=new DataTransfer();t.items.add(new File([bytes],'backup.bin'));el('installFile').files=t.files;el('installFile').onchange();};
  try {
    const program=Uint8Array.from(atob(bundledProgram.payload),c=>c.charCodeAt(0));
    // An older Timbre: the same program with one other byte near its end.
    const old=program.slice(), v=new DataView(old.buffer);
    old[old.length-600]^=1;v.setUint32(44,0,true);v.setUint32(44,old.reduce((a,b)=>a+b,0),true);
    const chipWith=p=>{const c=new Uint8Array(FLASH.size).fill(255);c.set(p);c.fill(7,0x36000);return c;};
    const begin=chipWith(old);
    fake.chip=begin.slice();
    ok(el('installPrepare').disabled && el('installRun').disabled,'before the risk is accepted');
    el('installAccept').checked=true;el('installAccept').onchange();
    pick('installSource','rom');
    // The DAC runs Timbre, but the page still says original firmware.
    const report={reportId:7,items:[{reportCount:63,reportSize:8}]};
    const melody={vendorId:0x2972,productId:0x0126,collections:[{usagePage:0xff00,usage:1,inputReports:[report],outputReports:[report]}]};
    const request=navigator.hid.requestDevice;
    navigator.hid.requestDevice=async()=>[melody];
    pick('installSource','stock');
    await press('installPrepare');
    ok(says('already runs Timbre') && el('installRun').disabled,'wrong choice of installed firmware');
    navigator.hid.requestDevice=request;
    pick('installSource','rom');
    // Back up only.
    await press('installPrepare');
    await press('installRun');ok(says('once more'),'first press only picks the DAC');
    const picker=window.showSaveFilePicker;
    window.showSaveFilePicker=async()=>{throw new DOMException('aborted','AbortError');};
    await press('installRun');ok(says('Press button 2 again') && !el('installRun').disabled,'no file chosen');
    window.showSaveFilePicker=picker;
    await press('installRun');
    ok(says('Backup saved and checked') && fake.restarts===1 && !fake.erased && sameBytes(fake.saved[0][1],begin),'backup');
    ok(el('installRun').disabled && !fake.device.opened,'after the backup');
    // Unplugged while installing.
    pick('installMode','timbre');
    await press('installPrepare');
    let writes=0;
    fake.fault=op=>op===0x21 && ++writes>5 || writes>5;
    await press('installRun');
    ok(says('KEEP THE DAC PLUGGED IN') && says('Restore a backup or install a file') && says('backup you just saved'),'incomplete');
    ok(!sameBytes(fake.chip,begin) && sameBytes(fake.saved[1][1],begin) && fake.restarts===1,'interrupted');
    fake.fault=()=>false;
    const half=fake.chip.slice(), backup=fake.saved[1][1];
    // A backup of the half written DAC must not restart it.
    pick('installMode','check');
    await press('installPrepare');await press('installRun');
    ok(says('KEEP THE DAC PLUGGED IN') && says('not recognized') && fake.restarts===1,'backup of a damaged DAC');
    // Nor may any refusal say only to unplug it.
    pick('installMode','timbre');
    await press('installPrepare');await press('installRun');
    ok(says('KEEP THE DAC PLUGGED IN') && fake.restarts===1 && sameBytes(fake.chip,half),'damaged DAC without repair');
    pick('installMode','check');pick('installSource','rescue');
    ok(el('installMode').value==='file' && !el('installFileRow').hidden,'repair is not a backup');
    const other=backup.slice();other[0x39000]^=1;file(other);
    await press('installPrepare');await press('installRun');
    ok(says('different DAC') && says('KEEP THE DAC PLUGGED IN') && fake.restarts===1,'wrong backup');
    // A failed repair must not call the damaged program a good one.
    file(backup);
    await press('installPrepare');
    let once=false;
    fake.fault=op=>op===0x21 && !once && (once=true);
    await press('installRun');
    ok(says('KEEP THE DAC PLUGGED IN') && !says('Unplug') && sameBytes(fake.chip,half),'failed repair');
    ok(fake.saved.at(-1)[0].startsWith('melody-damaged-'),'name of the damaged copy');
    fake.fault=()=>false;
    await press('installPrepare');await press('installRun');
    ok(says('Installed and verified') && sameBytes(fake.chip,begin) && fake.restarts===2,'repair');
    // Nothing to do saves no backup and says so.
    const saved=fake.saved.length;
    pick('installMode','file');pick('installSource','rom');
    await press('installPrepare');await press('installRun');
    ok(says('already installed') && says('no backup was saved') && fake.saved.length===saved,'nothing to do');
    // An update that stops halfway must not lose the profiles.
    const names=[];
    HTMLAnchorElement.prototype.click=function(){names.push(this.download);};
    const {offset}=startupLocation(program), live={...recordSnapshot(program.slice(offset,offset+488)),discovery:{capabilities:88,uac:2}};
    live.profiles.USER2.name='MINE';
    connectTimbre=async()=>{fake.granted=false;current=live;connection={snapshot:async()=>live,enterROM:async()=>{},close:async()=>{}};};
    fake.granted=false;
    pick('installMode','keep');
    ok(el('installSource').value==='timbre','update needs Timbre');
    await press('installPrepare');
    ok(says('Ready') && names.join()==='timbre-before-update.json','copy of the profiles '+names);
    await press('installRun');await press('installRun');
    ok(says('Installed and verified: Timbre with your profiles') && recordSnapshot(fake.chip.slice(offset,offset+488)).profiles.USER2.name==='MINE','update');
    ok(document.documentElement.scrollWidth<=innerWidth,'sideways scrolling');
  } catch(e) {result.error=e.message+' '+e.stack;}
  const out=document.createElement('pre');
  out.id='driven';out.textContent=JSON.stringify(result);document.body.append(out);
}
const dir=fs.mkdtempSync(path.join(os.tmpdir(),'timbre-flash-'));
try {
  fs.writeFileSync(path.join(dir,'page.html'),html.slice(0,from-8).replace(/<meta http-equiv="Content-Security-Policy"[^>]*>/,'')+
    '<script>('+before+')();</script><script>'+html.slice(from,to)+'</script><script>('+drive+')();</script>'+html.slice(to+9));
  const run=spawnSync(chrome,['--headless=new','--disable-gpu','--mute-audio','--no-first-run','--user-data-dir='+path.join(dir,'profile'),
    '--virtual-time-budget=6000000','--dump-dom','file://'+path.join(dir,'page.html')],{maxBuffer:1<<28,timeout:120000});
  const text=run.stdout.toString(), at=text.indexOf('<pre id="driven">');
  if(at<0) throw Error('The page did not finish. '+run.stderr.toString().slice(-500));
  const result=JSON.parse(text.slice(at+17,text.indexOf('</pre>',at)).replace(/&lt;/g,'<').replace(/&gt;/g,'>').replace(/&amp;/g,'&'));
  if(result.error) throw Error('In the page: '+result.error);
  console.log('PASS: firmware page in Chrome, backup, unplugged installation, refusals and repair, '+result.checked+' checks');
} catch(e) { console.error(e); process.exitCode=1; }
finally { fs.rmSync(dir,{recursive:true,force:true,maxRetries:5}); }
