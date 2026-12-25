// SPDX-License-Identifier: Apache-2.0
// Install or restore firmware through the DAC's own USB downloader. Every
// write is planned, backed up, verified and rolled back by rom.js.
let installActive=false;
function installNote(text,kind='') { const s=el('installStatus'); s.textContent=text; s.className=kind; }
const isDownloader=d=>d.vendorId===ROM_FILTER.vendorId && d.productId===ROM_FILTER.productId;
async function installFile() {
  const file=el('installFile').files?.[0];
  requireOK(file,'Choose a file first.');
  requireOK(file.size>=4100 && file.size<=FLASH.size,'Choose a Timbre program or a 256 KiB backup made by this page.');
  return new Uint8Array(await file.arrayBuffer());
}
// Resolve and check the new program before the DAC is asked to restart.
async function installImage(choice) {
  if(choice==='file') {
    const data=await installFile();
    const bytes=data.length===FLASH.size?(await flashProgram(data)).bytes:data;
    const digest=await sha256(bytes);
    await validateProgram(bytes,STOCK[digest]?'stock':'open');
    return {bytes,label:STOCK[digest] || 'the chosen Timbre file'};
  }
  requireOK(bundledProgram,'This copy of the page has no firmware inside. Choose a file.');
  let profiles='', bytes=Uint8Array.from(atob(bundledProgram.payload),c=>c.charCodeAt(0));
  requireOK(await sha256(bytes)===bundledProgram.pin,'The firmware in this page is damaged. Download the page again.');
  if(choice==='keep') {
    requireOK(connection && current,'The DAC must be running Timbre to keep its profiles.');
    const live=await stableProfiles(connection,current);
    const serial=live.health?.usb_serial;
    bytes=withUSBSerial(withStartupProfiles(bytes,live),typeof serial==='string'?serial:'');
    profiles=await profileBackup(live);
  }
  await validateProgram(bytes,'open');
  return {bytes,label:choice==='keep'?'Timbre with your profiles':'Timbre',profiles};
}
// Profiles that were not built in are gone once the DAC restarts. Keep a copy
// outside this page, in case the update stops halfway.
function keepCopy(text) {
  const link=document.createElement('a');
  link.download='timbre-before-update.json';
  link.href=URL.createObjectURL(new Blob([text],{type:'application/json'}));
  link.click();
  setTimeout(()=>URL.revokeObjectURL(link.href),1000);
}
// Write the backup, then read the saved file back before trusting it.
async function saveChip(handle,chip) {
  const out=await handle.createWritable();
  await out.write(chip);
  await out.close();
  const saved=new Uint8Array(await (await handle.getFile()).arrayBuffer());
  requireOK(sameBytes(saved,chip),'The saved backup does not match the DAC.');
  return true;
}
async function grantedDownloader() {
  const found=(await navigator.hid.getDevices()).filter(isDownloader);
  requireOK(found.length<2,'More than one DAC is in update mode. Leave only one connected.');
  return found[0];
}
async function enterDownloader(source) {
  if(await grantedDownloader()) return;
  if(source==='timbre') {
    requireOK(connection,'The DAC is not connected.');
    await connection.enterROM();
    await detach();
  } else if(source==='stock') {
    const picked=await navigator.hid.requestDevice({filters:[{vendorId:0x2972,productId:0x0126}]});
    requireOK(!picked.some(isTimbre),'This DAC already runs Timbre. Choose Timbre under “The DAC now runs”, then press button 1 again.');
    const list=picked.filter(hasStockEntry);
    requireOK(list.length===1,'Select one SNOWSKY MELODY.');
    if(!list[0].opened) await list[0].open();
    // The DAC may drop off USB before this resolves.
    await stockEntry(list[0]).catch(()=>{});
    await list[0].close().catch(()=>{});
  }
}
async function installStep(start) {
  if(busy || installActive) return;
  lock(true);
  installActive=true;
  try { await start(); }
  catch(e) { installNote(e.name==='AbortError'?'No file was chosen. Press button 2 again to choose where to save the backup.':e.message,'error'); }
  finally { await detach(); installActive=false; lock(false); installChoices(); }
}
let installPlan=null;
function installChoices() {
  const check=el('installMode').value==='check';
  const file=el('installMode').value==='file';
  el('installFileRow').hidden=!file && el('installSource').value!=='rescue';
  el('installPrepare').disabled=!navigator.hid || busy || installActive || !el('installAccept').checked;
  el('installPrepare').textContent=check?'1. Restart the DAC for reading':'1. Restart the DAC in update mode';
  el('installRun').disabled=busy || installActive || !installPlan;
  el('installRun').textContent=check?'2. Read and back up':'2. Back up and install';
}
for(const id of ['installMode','installSource','installFile','installAccept'])
  el(id).onchange=()=>{
    installPlan=null;
    // Profiles can only be kept from a DAC that runs Timbre.
    if(id==='installMode' && el(id).value==='keep') el('installSource').value='timbre';
    // Reading alone repairs nothing.
    if(id==='installSource' && el(id).value==='rescue' && el('installMode').value==='check') el('installMode').value='file';
    installChoices();
  };
el('installPrepare').onclick=()=>installStep(async()=>{
  const mode=el('installMode').value, source=el('installSource').value;
  installPlan=null;
  let image=null, repair;
  if(source==='timbre' && !await grantedDownloader()) await connectTimbre();
  if(mode!=='check') {
    if(source==='rescue') {
      repair=await installFile();
      requireOK(repair.length===FLASH.size,'Repair needs the 256 KiB backup this page saved from the same DAC.');
      image=mode==='file'?{bytes:(await flashProgram(repair)).bytes,label:'the firmware in your backup'}:await installImage(mode);
    } else image=await installImage(mode);
  }
  installNote('Asking the DAC to restart…');
  await enterDownloader(source);
  if(image?.profiles) keepCopy(image.profiles);
  installPlan={mode,image,repair};
  installNote('Ready. When button 2 asks, choose the device named USB20. It can take a few seconds to appear.');
});
el('installRun').onclick=()=>installStep(async()=>{
  const {mode,image,repair}=installPlan;
  // Pickers need this click, so both open before any waiting.
  requireOK(window.showSaveFilePicker,'Use Chrome or Edge on a computer.');
  let device=await grantedDownloader();
  if(!device) {
    const list=(await navigator.hid.requestDevice({filters:[ROM_FILTER]})).filter(isDownloader);
    requireOK(list.length===1,'Select the device named USB20. If it is missing, wait a moment and press button 2 again.');
    device=list[0];
    installNote('Connected. Press button 2 once more to choose where to save the backup.');
    return;
  }
  const handle=await window.showSaveFilePicker({suggestedName:(repair?'melody-damaged-':'melody-backup-')+new Date().toISOString().slice(0,16).replace(/[T:]/g,'-')+'.bin'});
  if(!device.opened) await device.open();
  const exchange=romExchange(device);
  const leave=e=>{ if(installActive) e.preventDefault(); };
  window.addEventListener('beforeunload',leave);
  const bar=el('installBar');
  bar.hidden=false;
  const progress=(text,f)=>{bar.value=f;installNote(text+' · '+Math.round(100*f)+'%. Do not unplug the DAC or close this page.');};
  try {
    if(mode==='check') {
      const {chip,installed}=await inspectDAC(exchange,progress);
      await saveChip(handle,chip);
      installNote('Backup saved and checked. Nothing was changed. Installed: '+(installed?
        installed.name+' · '+installed.digest.slice(0,16)+'. The DAC is restarting.':
        'not recognized. The DAC is still in update mode. If an installation was interrupted, KEEP THE DAC PLUGGED IN and repair it with your earlier backup. Otherwise unplug it and plug it back in.'),installed?'good':'error');
      return;
    }
    const result=await installProgram(exchange,{image:image.bytes,repair,progress,
      saveBackup:chip=>saveChip(handle,chip),
      approve:async({installed,sectors})=>window.confirm('Replace '+installed.name+' with '+image.label+'?\n\n'+sectors.length+
        ' of 64 flash sectors will change. Your backup is saved. Losing power or USB now can permanently break the DAC.')});
    installNote(result.state==='current'?'This firmware is already installed. Nothing was changed and no backup was saved, so the new file is empty. '+(result.restarted?'The DAC is restarting.':'Unplug the DAC and plug it back in.'):
      'Installed and verified: '+image.label+'. '+(result.restarted?'The DAC is restarting.':'Unplug the DAC and plug it back in.'),'good');
  } catch(e) {
    const advice={untouched:e.damaged??true?' Nothing was changed. If an installation was interrupted, KEEP THE DAC PLUGGED IN and repair it with the backup from before that installation. Otherwise unplug it and plug it back in.':
        ' Nothing was changed. Unplug the DAC and plug it back in to leave update mode.',
      restored:e.damaged?' The DAC holds the same damaged firmware as before. KEEP THE DAC PLUGGED IN, reload this page and repair it again with the same backup.':
        ' Your previous firmware was put back and verified. Unplug the DAC and plug it back in.',
      incomplete:' KEEP THE DAC PLUGGED IN. Reload this page. Under “The DAC now runs”, choose “Already in update mode, repair with my backup”. Under “What to do”, choose “Restore a backup or install a file”. Use '+
        (repair?'the same backup again.':'the backup you just saved.')};
    throw Error(e.message+advice[e.state || 'untouched']);
  } finally {
    installPlan=null;
    bar.hidden=true;
    exchange.close();
    window.removeEventListener('beforeunload',leave);
    await device.close().catch(()=>{});
  }
});
if(!navigator.hid) installNote('This browser cannot flash the DAC. Use Chrome or Edge on a computer.','error');
installChoices();
