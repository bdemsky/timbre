// SPDX-License-Identifier: Apache-2.0
// Built from the same preset records that the native controller imports.
const sceneTable=__SCENE_TABLE__;
function scenePreset(name,matched) {
  const raw=new Uint8Array(102);
  raw[6]=1;
  raw.set(sceneTable[name][Number(matched)],68);
  return decodeEQ(raw).scene;
}
function sceneEditor(panel,record,settings,slot,input,button,apply) {
  const profile=record.profile;
  const superseded=[];
  if(record.renderer.selected!=='off') superseded.push('Soundstage');
  if(slot==='USER1' && settings.reference) superseded.push('Reference tuning');
  if(record.listening.mode) superseded.push('Listening mode');
  if(superseded.length)
    panel.append(node('p','Switch off '+superseded.join(' and ')+' to hear the custom scene.','warn'));
  if(settings.width!==100 || settings.crossfeed || settings.spatial===Number(slot.slice(-1)) ||
     !settings.speakers || record.listening.room || record.listening.depth)
    panel.append(node('p','Global stereo, speaker or listening settings override parts of this scene.','warn'));
  panel.append(node('p','Start from a preset or fine-tune this slot. EQ and the other slots stay unchanged. Test high-rate processing separately.'));
  const top=node('div',null,'fields'), form=node('div');
  panel.append(top,form);
  const preset=input(top,'Starting point','',[['','Current slot'],...Object.keys(sceneTable).map(n=>[n,n])]);
  const matched=input(top,'Preset level',0,[[0,'Original'],[1,'Matched']]);
  let collect;
  function show() {
    form.replaceChildren();
    matched.disabled=!preset.value;
    const s=preset.value?scenePreset(preset.value,+matched.value):profile.scene;
    if(!s?.enabled) {
      form.append(node('p','No custom processing. Choose a preset to edit its controls.'));
      collect=()=>s;
      return;
    }
    const readers=[];
    function section(title) {
      const grid=node('div',null,'fields');
      form.append(node('h4',title),grid);
      return grid;
    }
    function number(grid,key,label,min,max,step=1,factor=1) {
      const field=input(grid,label,s[key]*factor,{min,max,step});
      readers.push(o=>{o[key]=Math.round(+field.value/factor)||0;});
    }
    const stereo=section('Stereo width & bass');
    number(stereo,'width_low','Low (%)',0,200);
    number(stereo,'width_high','High (%)',0,200);
    number(stereo,'width_50hz','Split (Hz)',50,12750,50,50);
    number(stereo,'bass_10hz','Protect below (Hz)',0,500,10,10);
    const feed=section('Crossfeed');
    number(feed,'feed_low','Low (%)',0,50);
    number(feed,'feed_high','High (%)',0,50);
    number(feed,'feed_50hz','Split (Hz)',50,12750,50,50);
    const room=section('Speakers & room');
    const angle=input(room,'Angle',s.angle,[[0,'Off'],[15,'±15°'],[30,'±30°'],[75,'±75°']]);
    number(room,'depth','Depth (%)',0,100);
    number(room,'direct','Direct (%)',0,100);
    number(room,'early','Reflections (%)',0,100);
    number(room,'late','Reverb (%)',0,100);
    number(room,'decay_10ms','Decay (ms)',100,2000,10,10);
    number(room,'trim_quarter_db','Trim (dB)',-24,0,.25,-.25);
    for(const [key,title] of [['correction_half_db','Headphone correction'],['target_half_db','Target tuning']]){
      const grid=section(title);
      const fields=['Low','Mid','High'].map((label,i)=>input(grid,label+' (dB)',s[key][i]/2,{min:-12,max:12,step:.5}));
      readers.push(o=>{o[key]=fields.map(field=>+field.value*2);});
    }
    const rate=section('Processing quality by sample rate');
    const quality=['44.1–48','88.2–96','176.4–192','352.8–384'].map((label,i)=>
      input(rate,label+' kHz',s.quality[i],[[0,'Stereo'],[1,'Early'],[2,'Room'],[3,'Full']]));
    collect=()=>{
      const result={enabled:1,angle:+angle.value,quality:quality.map(v=>+v.value)};
      for(const read of readers) read(result);
      return result;
    };
  }
  preset.onchange=matched.onchange=show;
  show();
  button(panel,'Clear scene',()=>apply('profile','Clear the custom scene on '+slot,{...profile,scene:null}),false);
  button(panel,'Apply scene',()=>apply('profile','Replace the custom scene on '+slot,{...profile,scene:collect()}));
}
