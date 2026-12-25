// SPDX-License-Identifier: GPL-3.0-only
// Firmware with and without settings saved in the DAC (capability 32).
'use strict';
const fs=require('fs'), assert=require('assert');
const html=fs.readFileSync('docs/flash.html','utf8');
const script=html.slice(html.lastIndexOf('<script>')+8,html.lastIndexOf('</script>'));
const end=script.indexOf('// Firmware page.');
assert(end>0);
const {TimbreLink,changesLast}=Function('navigator',script.slice(0,end)+'\nreturn {TimbreLink,changesLast};')({hid:{}});
// Idle since it was plugged in.
const health={mute:true,running:false,rate:0,frames:0};
const diagnostics={released:false,pair_fault:0,pads:0,blocks:0,shutdown:0,disable_requested:false,
  session:{stream:{generation:0},stop:{disable_requested:false,reset_attempted:false,state:'none',cause:'none'}}};
function dac(caps,state,reason=0) {
  const sent=[], link=Object.create(TimbreLink.prototype);
  Object.assign(link,{caps,uac:2,sent,
    snapshot:async()=>({discovery:{capabilities:caps,uac:2},health,diagnostics,
      settings:{selected:1,brightness:25},profiles:{USER1:{revision:0}}}),
    begin:async()=>{},
    async ask(op) {
      sent.push(op);
      const a=new Uint8Array(64);
      if(op===6) a[26]=1;
      if(op===11) a.set([1,0,0,0,25,1,state,reason],26);
      if(op===13) {a[26]=1;a[29]=25;}
      if(op===25) a.set(new TextEncoder().encode('ACCEPTED'),26);
      return a;
    }});
  return link;
}
(async()=>{
  assert.match(changesLast(null),/until power off/);
  assert.match(changesLast({discovery:{capabilities:24}}),/until power off/);
  assert.match(changesLast({discovery:{capabilities:56}}),/saves changes/);
  for(const caps of [24,88]) {
    const link=dac(caps);
    await link.enterROM();
    assert.deepEqual(link.sent,[25],'no question about saved settings');
  }
  for(const caps of [56,120]) for(const [state,ok] of [[1,true],[2,false],[3,false],[4,true]]) {
    const link=dac(caps,state,state===2?1:0);
    if(ok) await link.enterROM();
    else await assert.rejects(link.enterROM(),/not saved in the DAC yet/);
    assert.equal(link.sent.includes(25),ok);
  }
  console.log('PASS: firmware page with and without settings saved in the DAC');
})().catch(e=>{console.error(e);process.exit(1);});
