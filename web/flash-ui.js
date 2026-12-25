// SPDX-License-Identifier: Apache-2.0
// Firmware page. Holds the DAC connection only while button 1 is working.
'use strict';
const el=id=>document.getElementById(id);
let connection=null, current=null, busy=false;
function lock(on) {
  busy=on;
  for(const id of ['installMode','installSource','installFile','installAccept']) el(id).disabled=on;
}
async function detach() {
  const old=connection;
  connection=current=null;
  if(old) await old.close().catch(()=>{});
}
// Reuse the permission given on the sound page. Otherwise ask.
async function connectTimbre() {
  let list=(await navigator.hid.getDevices()).filter(isTimbre);
  if(list.length!==1) {
    const picked=await navigator.hid.requestDevice({filters:dacFilters});
    list=picked.filter(isTimbre);
    requireOK(!picked.length || list.length,'This DAC does not run Timbre. Choose Original FiiO firmware under “The DAC now runs”, then press button 1 again.');
  }
  requireOK(list.length===1,'Select one DAC running Timbre.');
  if(!list[0].opened) await list[0].open();
  connection=new TimbreLink(list[0]);
  current=await connection.snapshot();
}
if(navigator.hid) window.addEventListener('pagehide',()=>detach());
else { el('noHID').hidden=false; el('install').hidden=true; }
