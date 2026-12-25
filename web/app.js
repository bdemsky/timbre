// SPDX-License-Identifier: Apache-2.0
'use strict';
const el = id => document.getElementById(id);
const node = (tag, text, cls) => {
  const n = document.createElement(tag);
  if (text != null) n.textContent = text;
  if (cls) n.className = cls;
  return n;
};
const row = (name, value) => {
  const n = node('div', null, 'row');
  n.append(node('span', name), node('strong', value));
  return n;
};
const hex = n => Number.isInteger(n) ? '0x'+n.toString(16).padStart(2,'0').toUpperCase() : '—';
let classReturn=null;
let current, selected, ticket, connection, busy=false, restoreText=null, soundOps=null;
const filters=converterFilters;
const labNames=['',' room 30',' room 60'].flatMap(s=>['KEMAR direct','CIPIC 003','CIPIC 008','CIPIC 021'].map(x=>x+s))
  .concat(['Loudness','Bass','Expand','Mono','Loudness Room','Bass Room','Expand Room','Mono Room','Quiet','Live','Cinema','Personal']);
function friendly(id) {
  if(id>=15 && id<=38) return 'LAB '+String(id-14).padStart(2,'0')+' · '+labNames[id-15];
  const word=rendererNames[id];
  return ({direct15:'Direct ±15°',direct30:'Direct ±30°',direct75:'Direct ±75°',xl:'XL',panorama3d:'Panorama 3D'})[word] ||
    word[0].toUpperCase()+word.slice(1);
}


function compareProfiles(data) {
  const panel=el('bankDifferences');
  panel.replaceChildren();
  const rows=profileDifferences(data.profiles);
  const complete=!!(data.discovery.capabilities&16);
  const scope=complete?'profile':'EQ and scene';
  const title=rows.length+' '+scope+' difference'+(rows.length===1?'':'s');
  panel.append(node('summary','Compare all slots · '+title));
  if (!rows.length) return panel.append(node('p','All readable '+scope+' settings match.'));
  const table=node('table');
  table.setAttribute('aria-label','Differences between stored profiles');
  for(const [i,values] of [['Setting','USER1','USER2','USER3'],...rows].entries()) {
    const tr=node('tr');
    for(const [j,value] of values.entries()) {
      const cell=node(i && j?'td':'th',value);
      if(!i || !j) cell.setAttribute('scope',i?'row':'col');
      tr.append(cell);
    }
    table.append(tr);
  }
  const bypass=complete && data.settings.bypass?'EQ bypass is on. ':data.health?.genre?genreNames[data.health.genre]+' replaces the stored EQ. ':'';
  panel.append(node('p',bypass+'These are stored settings. The current sample rate may limit active effects.'),table);
}
function inspect(slot) {
  selected=slot;
  el('eqFrom').value=slot;
  for (const btn of el('slots').children)
    btn.setAttribute('aria-pressed', String(btn.textContent===slot));
  const record=current.profiles[slot], p=record?.profile;
  const expanded=el('editor').querySelector('[role=tabpanel]:not([hidden]) details[open]')?.id;
  editView(record);
  if(expanded && el(expanded)) el(expanded).open=true;
  const panel=el('profile');
  if (!p) return panel.replaceChildren(node('p','No profile available.'));
  const shape=node('div',null,'eqShape');
  panel.replaceChildren(node('strong', record.name),
    node('p', 'EQ '+(p.eq?'on':'off')+'  ·  Preamp '+p.preamp_db+' dB'+(record.renderer?'  ·  Soundstage: '+stageText(stageNow(record,current.settings),record):'')),
    shape);
  plotEQ(shape,p,{rate:current.health.rate || 48000});
  if (!p.bands.length) return panel.append(node('p','No EQ bands stored in this slot.'));
  const table=node('table');
  const add = (tag, values) => {
    const line=node('tr');
    for (const v of values) line.append(node(tag,v));
    table.append(line);
  };
  add('th',['Filter','Hz','Q','Gain (dB)']);
  for (const b of p.bands) add('td',[b.kind,b.hz,b.q,b.db]);
  const values=node('details');
  values.append(node('summary','Band values · '+p.bands.length),table);
  panel.append(values);
}
function bankPanel(banks) {
  const panel=node('div'), label=node('label','Compare cached readings with a post-install backup'),
    input=node('input'), result=node('p');
  input.type='file';
  result.setAttribute('role','status');
  for (const [i,b] of banks.entries()) {
    panel.append(row('Settings bank '+(i?'B':'A'),[b.status,b.reads+' reads',...b.crc.map(hex)].join(' · ')));
    if (b.raw) {
      const detail=node('details');
      detail.append(node('summary','Raw ROM results · bank '+(i?'B':'A')));
      for (const [name,value] of Object.entries(b.raw)) detail.append(row(name.replace('_',' '),hex(value)));
      panel.append(detail);
    }
  }
  label.append(input);
  panel.append(label,node('small','8 KiB bank pair or 256 KiB flash backup. Checked locally. No device writes.'),result);
  let request=0;
  input.onchange=async()=>{
    const id=++request, file=input.files?.[0];
    result.textContent=file?'Checking both banks…':'';
    if (!file) return;
    try {
      const distinct=await checkBankBackup(file,banks);
      if (id===request) result.textContent=distinct?'Both sector checksums match the backup.':
        'Both match. Identical checksums cannot distinguish bank addresses.';
    } catch(error) {
      if (id===request) result.textContent=error.message;
    }
  };
  return panel;
}
function render(d) {
  const h=d.health, a=d.diagnostics || {}, v=d.discovery;
  el('state').textContent=v.sound?(v.read?'Read from the DAC · '+v.read:'By sound · not confirmed by the DAC'):(v.simulated?'Simulation':'Connected')+' · '+new Date().toLocaleTimeString();
  el('device').textContent=v.simulated?'Timbre simulator':(connection?.device?.productName || 'SNOWSKY MELODY');
  el('version').textContent='OMEL '+v.version+' · '+hex(v.capabilities)+(v.uac?' · USB Audio Class '+v.uac:'');
  el('jump').hidden=false;
  el('techRow').hidden=false;
  for(const k of ['quickSpatial','quickVolume','watch','defaults']) el(k).hidden=!ticket;
  renderPlayback(h,d.settings);
  renderMeters({...h,buttons:a.session?.buttons},a.session?.stream);
  support(h);
  const metrics={'Sample rate':h.rate?h.rate/1000+' kHz':'—',
    'Host volume':h.host_loss===null?'—':(h.host_muted??h.mute)?'Muted':-(h.host_loss!=null?h.host_loss/2:h.loss_db)+' dB',
    'Gain at refresh':a.effective_db==null?'—':a.effective_db+' dB',
    'Output at refresh':a.released==null?'Unknown':a.released?'Released':'Inhibited'};
  el('transport').replaceChildren();
  for (const [name,value] of Object.entries(metrics)) {
    const cell=node('div',null,name.endsWith('at refresh')?'tech':null);
    cell.append(node('label',name),node('b',value));
    el('transport').append(cell);
  }
  el('chips').replaceChildren();
  for (const [i,addr] of ['0x31','0x33'].entries()) {
    const status=a.cadence?.[addr]?.after_filter_status;
    const error=Boolean(status & 10);
    const box=node('div',null,error?'chip warn':'chip');
    const flags=['Crystal ready','Crystal error','PLL ready','PLL error']
      .filter((_,i)=>status & (16>>i));
    box.append(row(addr,a.ids?.[i] || '—'),
      node('p',status==null?'No post-filter sample':'After filter '+hex(status)+' · '+(flags.join(', ')||'No clock flags')));
    el('chips').append(box);
  }
  for (const addr of ['0x31','0x33']) {
    const start=a.xti?.snapshots?.['start_'+addr.slice(2)];
    if (!start) continue;
    const hex32=n=>Number.isInteger(n)?'0x'+n.toString(16).padStart(8,'0').toUpperCase():'—';
    const details=node('details');
    details.append(node('summary','Clock registers at START · '+addr),
      row('Gate',hex32(start.gate)),row('Reset',hex32(start.reset)),
      row('Analog select',hex32(start.select)));
    const extra=a.start_domains?.[addr];
    if (extra?.values) {
      const names={timer_select:'Timer 0',timer_select1:'Timer 1',codec_gate:'Codec gate',
        codec_power:'Codec power',codec_ctrl:'Codec control',codec_aux:'Codec auxiliary',trim:'Trim'};
      for (const [k,label] of Object.entries(names))
        details.append(row(label,hex32(extra.values[k])));
    } else if (extra?.attempted) {
      details.append(node('p','Additional register reads incomplete.'));
    }
    el('chips').append(details);
  }
  const history=a.reset_history_us;
  if (history?.release!=null) {
    const details=node('details');
    details.append(node('summary','Startup timing · µs from reset release'));
    for (const [key,label] of Object.entries({first_id:'First ID request',ids_done:'IDs received',
          repeat_done:'IDs confirmed',defaults_done:'Defaults read',quiet_done:'Mute confirmed'}))
      if (history[key]!=null) details.append(row(label,String((history[key]-history.release)>>>0)));
    for (const addr of ['0x31','0x33']) {
      const edge=a.xti?.edges?.[addr];
      if (edge?.power_us!=null) details.append(row(addr+' power',String((edge.power_us-history.release)>>>0)));
      if (edge?.start_us!=null) details.append(row(addr+' START',String((edge.start_us-history.release)>>>0)));
    }
    el('chips').append(details);
  }
  const analog=a.analog_after_filter;
  if (analog?.attempted) {
    const details=node('details');
    details.append(node('summary','Analog registers after filter'));
    if (!analog.values) details.append(node('p','Register set incomplete.'));
    for (const [reg,value] of Object.entries(analog.values || {}))
      details.append(row(reg,'0x'+value.toString(16).padStart(8,'0').toUpperCase()));
    el('chips').append(details);
  }
  el('health').replaceChildren(row('Phase',h.phase ?? '—'),row('Fault',h.failure ?? '—'),
    row('DMA blocks',a.blocks ?? '—'),row('Underruns',h.underruns),row('PCM queue overruns',h.overruns),
    row('Clipped',h.clipped ?? '—'),row('Missed or unconfirmed key reports',h.lost_keys ?? '—'));
  if (a.banks) el('health').append(bankPanel(a.banks));
  if (d.diagnostics_error) el('health').append(row('Diagnostics',d.diagnostics_error));
  if (a.session) {
    const {stop,stream,boot_accessory:boot,gpio}=a.session;
    if(gpio) el('health').append(row('Last GPIO scan · low / high',
      hex(gpio.low)+' / '+hex(gpio.high)+' · '+gpio.stable_scans+' identical scans'));
    if(boot) el('health').append(row('ADC2 at boot',boot.timeout?'No sample · timeout':
      boot.adc2+' · '+(boot.headset_candidate?'headset candidate':'outside headset range')));
    const us=value=>value==null?'—':value.toFixed(1)+' µs';
    el('health').append(
      row('DSD',!stream.dsd?'Unavailable':stream.dsd.locked?'Playing':
        stream.dsd.active?'Waiting for the converters':stream.dsd.found?'Found, switching over':'Not in use'),
      row('Stream underruns',stream.underruns),row('Stream queue overruns',stream.overruns),
      row('Shortages at normal cadence',stream.input_shortages),
      row('Shortages after service delay',stream.late_shortages),
      row('Quiet blocks',stream.quiet_blocks),
      row('Ring lead',stream.min_blocks==null?'—':stream.min_blocks+'–'+stream.max_blocks+' blocks'),
      row('Current lead / queued frames',stream.ahead_blocks+' blocks / '+stream.queued_frames),
      row('Longest pre-publication interval',us(stream.max_pre_publish_us)),
      row('Longest service gap',us(stream.max_gap_us)),
      row('Longest audio packet gap',us(stream.max_out_gap_us || null)),
      row('Last stop',stop.cause+' · '+stop.state),
      row('Stop duration',us(stop.start_us?stop.elapsed_us:null)));
    if(stream.ep7){
      const ep=stream.ep7;
      el('health').append(row('USB audio packets',ep.packets),
        row('USB overrun flags',ep.overrun_flags),row('USB data error flags',ep.data_error_flags),
        row('USB gaps ≥200 µs',ep.gaps_200us));
      if(v.uac===1)
        el('health').append(node('small','Normal Class 1 packet spacing exceeds 200 µs.'));
      if(ep.first){
        const f=ep.first;
        el('health').append(row('First overrun flag','Packet '+f.packet+' · gap '+us(f.gap_us || null)),
          row('Prior USB / ring work',f.prior_usb_cycles+' / '+f.prior_ring_cycles+' cycles'),
          row('Converter phase / last register',f.pair_phase+' / 0x'+f.last_register.toString(16)));
      }
    }
    if (stream.cpu || stream.workload) {
      const rate=stream.ep7?.dma_rate;
      const source=!h.running?'Previous stream':rate && rate!==h.rate?'Rate transition':'Latest complete window';
      el('health').append(row('CPU snapshot at refresh',source+(rate?' · '+rate/1000+' kHz':'')));
    }
    if (stream.workload) {
      const w=stream.workload;
      renderWorkload(el('health'),w);
    }
    if (stream.cpu) {
      const c=stream.cpu, pct=v=>v.toFixed(1)+'%';
      el('health').append(
        row('Audio work · last complete second',pct(c.productive_pct)),
        row('USB receive passes',pct(c.usb_pct)),
        row('Render',pct(c.render_pct)),
        row('Other ring work',pct(c.ring_other_pct)),
        row('Other audio pass work',pct(c.other_productive_pct)),
        row('Cycles per stereo frame',c.productive_cycles_per_frame.toFixed(1)),
        row('Peak service time in window',us(c.peak_pass_us)));
    }
    renderBudget(el('health'),stream.cpu,stream.workload);
    if (stop.serial_parked && stop.state==='incomplete' && a.pads===0 && !a.released) {
      const update=(v.uac!==1 || [152,184].includes(v.capabilities)) && canRequestROM(h,a)
        ? 'Software recovery can be requested. The device rechecks before reset.'
        : 'Software recovery unavailable at refresh.';
      el('health').append(node('p','Rail controls low. Serial clocks running. Power-down event missing. '+update,'warn'));
    } else if (stop.state==='incomplete') {
      el('health').append(node('p','Shutdown incomplete. Keep both jacks empty and disconnect power.','warn'));
    }
    if (stop.cause!=='none') {
      el('health').append(row('Silent blocks written / consumed',stop.quiet_published+' / '+stop.quiet_consumed));
      el('health').append(row('DMA disable requested',stop.disable_requested?'Yes':'No'),
        row('Reset attempted',stop.reset_attempted?'Yes':'No'));
      for(const addr of ['0x31','0x33']) {
        const chip=stop[addr],count=chip.status.length;
        if(!count && chip.asp_before==null) continue;
        const detail=node('details');
        detail.append(node('summary',addr+' · '+(count>1?'Last status '+hex(chip.last):'No post-request sample')),
          row('Mask / power readback',hex(chip.mask)+' / '+hex(chip.power)),
          row('Status reads including initial sample',count+(chip.truncated?'+':'')));
        if(chip.asp_before!=null) detail.append(
          row('Serial status before / after mute wait',hex(chip.asp_before)+' / '+hex(chip.asp_after)),
          row('Mute / prior power',hex(chip.mute)+' / '+hex(chip.old_power)));
        if(chip.request_us!=null) detail.append(
          row('First read after request',us(chip.first_us==null?null:chip.first_us-chip.request_us)),
          row('Acknowledgement after request',us(chip.done_us==null?null:chip.done_us-chip.request_us)));
        el('health').append(detail);
      }
    }
    if (stop.lower3_us!=null) el('health').append(
      row('Pad 3 / 4 low after stop',us(stop.lower3_us)+' / '+us(stop.lower4_us)));
    if (stop.terminal && !stop.serial_parked) el('health').append(row('Shutdown fault',
      stop.terminal+' · phase '+stop.phase+' · '+hex(stop.address)));
  }
  el('health').append(row('New underruns since refresh',d.newUnderruns ?? '—'));
  const active='USER'+h.active_slot;
  const requested=ticket?'USER'+d.settings.selected:null;
  el('slots').replaceChildren();
  for (const slot of Object.keys(d.profiles)) {
    const button=node('button',slot);
    button.onclick=()=>{
      if(slot!==selected && allowDraftReset('Switch to '+slot)) inspect(slot);
    };
    el('slots').append(button);
  }
  compareProfiles(d);
  inspect(selected || requested || (h.active_slot?active:'USER1'));
  el('stack').hidden=!ticket;
  el('stackStatus').textContent=ticket?'Stop playback before checking the high-water mark.':'';
  el('stackStatus').className='';
  el('raw').textContent=JSON.stringify(d,null,2);
}
el('stack').onclick=async()=>{
  const link=connection, snapshot=current, status=el('stackStatus');
  if(busy || !ticket || !link || !snapshot) return;
  lock(true);
  status.className='';
  status.textContent='Checking stack guard…';
  delete snapshot.diagnostics.stack;
  try {
    const result=await link.stackUsage();
    if(link!==connection || snapshot!==current) return;
    snapshot.diagnostics.stack=result;
    status.textContent=result.used_bytes+' B used · '+result.untouched_bytes+' B untouched · '+
      result.guard_bytes+' B guard intact · '+result.reserved_bytes+' B reserved';
  }catch(e){
    status.className='chip warn';
    status.textContent=e.message;
  }finally{
    if(link===connection && snapshot===current) el('raw').textContent=JSON.stringify(snapshot,null,2);
    lock(false);
  }
};
el('save').onclick=()=>{
  const link=node('a');
  link.href=URL.createObjectURL(new Blob([el('raw').textContent],{type:'application/json'}));
  link.download=current.discovery.simulated?'timbre-simulation.json':'timbre-snapshot.json';
  link.click();
  setTimeout(()=>URL.revokeObjectURL(link.href),1000);
};
// Inspection is local. A tab switch only hides DOM, so a draft survives
// a trip to the other tab. A new device snapshot rebuilds both panels.
const profileViews=new Map();
function profileTabs(box,slot) {
  const tabs=node('div',null,'profileTabs');
  tabs.setAttribute('role','tablist');
  tabs.setAttribute('aria-label',slot+' settings');
  box.append(tabs);
  const choices=['Basic','Advanced'];
  const panels=choices.map((name,i)=>{
    const tab=node('button',name), panel=node('div',null,'profilePane');
    tab.id='tab'+name;
    panel.id='pane'+name;
    tab.setAttribute('role','tab');
    tab.setAttribute('aria-controls',panel.id);
    panel.setAttribute('role','tabpanel');
    panel.setAttribute('aria-labelledby',tab.id);
    tabs.append(tab);
    box.append(panel);
    tab.onclick=()=>activate(i);
    tab.onkeydown=event=>{
      const key=event.key;
      if(!['ArrowLeft','ArrowRight','Home','End'].includes(key)) return;
      event.preventDefault();
      const to=key==='Home'?0:key==='End'?1:1-i;
      activate(to);
      tabs.children[to].focus();
    };
    return panel;
  });
  function activate(i) {
    profileViews.set(slot,i);
    panels.forEach((panel,j)=>{
      panel.hidden=i!==j;
      tabs.children[j].tabIndex=i===j?0:-1;
      tabs.children[j].setAttribute('aria-selected',String(i===j));
    });
  }
  activate(profileViews.get(slot)??0);
  return panels;
}
// Compare actual form values, including hidden panels and dynamic rows.
// A field restored to its original value no longer counts as a change.
function draftValues(box) {
  return JSON.stringify([...box.querySelectorAll('input,select,textarea')].map(field=>
    [field.type,field.type==='checkbox'?field.checked:field.value,!!field.validity?.badInput]));
}
let editorBaseline=null;
function editorChanged() {
  const box=el('editor');
  return !!ticket && !box.hidden && editorBaseline!==null && draftValues(box)!==editorBaseline;
}
function allowDraftReset(action) {
  return !editorChanged() || window.confirm(action+' and discard unapplied edits in '+selected+
    ' and shared controls? Cancel to keep editing. Only applied settings are on the DAC.');
}
function trackEditor(box) {
  const status=node('p',null,'draftStatus');
  status.setAttribute('role','status');
  box.querySelector('.profileTabs').before(status);
  editorBaseline=draftValues(box);
  const update=()=>{
    const dirty=editorChanged();
    status.hidden=!dirty;
    status.textContent=dirty?'Unapplied edits · Apply one section at a time. Other edits will be discarded.':'';
  };
  box.oninput=box.onchange=box.onclick=update;
  update();
}
// Every soundstage choice, grouped by what it does to the music. Numbers are
// positions in rendererNames.
const stageGroups=[
  ['No effect',[[1,'Off','Your music as recorded, with your EQ.']]],
  ['Wider stereo',[[12,'Natural','A little wider. A good first choice for music.'],[13,'Wide','Clearly wider.'],
    [14,'Expansive','As wide as it gets without speakers.']]],
  ['Speakers in front of you',[[2,'Close · 15°','Speakers 15° to each side. Narrow and focused.'],
    [3,'Normal · 30°','Speakers 30° to each side, the usual stereo setup.'],[4,'Far apart · 75°','Speakers 75° to each side, almost beside you.']]],
  ['Speakers in a room',[[5,'Studio','Speakers in a small, dry room.'],[9,'Front','Speakers ahead of you, a bit wider than Studio.'],
    [6,'Room','Speakers with more room sound around them.'],[8,'Deep','Like Room, but further away.'],
    [7,'Panorama','Wide, with room sound.'],[11,'Panorama 3D','Wide and spacious, and eases off when a recording is already wide.'],
    [10,'XL','The widest and most dramatic.']]]
];
const ears=['Dummy head','Ears A','Ears B','Ears C'], boosts=['Loudness','Bass','Expand','Adaptive width'];
const labGroups=[
  ['Different ears','The same speakers heard through different measured ears. Pick the one that sounds most real to you.',15,ears],
  ['Different ears, room 30°','With reflections arriving from 30° to each side.',19,ears],
  ['Different ears, room 60°','With reflections arriving from 60° to each side.',23,ears],
  ['Enhancers',['More bass and treble in quiet passages.','Adds harmonics so deep bass is easier to hear.','Makes quiet passages a little quieter.',
    'Adjusts the width to suit the recording.'],27,boosts],
  ['Enhancers with a room',['More bass and treble in quiet passages, in a room.','Bass harmonics, in a room.','Quieter quiet passages, in a room.',
    'Adjusts the width to suit the recording, in a room.'],31,boosts],
  ['Combinations','Several enhancers together.',35,['Quiet','Live','Cinema']],
  ['Your own','Speakers with a separate EQ for each ear. Set it under Advanced, LAB 24.',38,['Personal']],
  ['Other methods','Another way to process stereo, for comparison.',39,['Classic','Split','Virtual']]
];
const labChoices=labGroups.map(([title,about,first,names])=>[title,names.map((name,i)=>
  [first+i,name,Array.isArray(about)?about[i]:about,first<39?'LAB '+(first+i-14):name])]);
const labInfo=id=>labChoices.flatMap(g=>g[1].map(c=>[...c,g[0]])).find(c=>c[0]===id);
const stageInfo=id=>stageGroups.flatMap(g=>g[1]).find(c=>c[0]===id);
const stageName=id=>{
  const lab=labInfo(id);
  return stageInfo(id)?.[1] ?? (lab?(id<39?lab[3]+' · ':'')+lab[1]:friendly(id));
};
// What a profile plays now: a position in rendererNames, or the name of an
// older effect that the picker does not offer.
function stageNow(record,settings) {
  const id=rendererNames.indexOf(record.renderer?.selected ?? 'off'), slot=Number(selected.slice(-1));
  if(id>0) return {id};
  if(slot===1 && settings.reference) return {id:settings.reference===1?12:13,old:'the Reference setting'};
  if(record.listening.mode===1) return {id:1};
  if(record.listening.mode>1) return {old:'the older listening mode '+modeLabels[record.listening.mode]};
  if(record.profile.scene?.enabled) return {old:'a custom scene'};
  if(settings.spatial===slot || settings.width!==100 || settings.crossfeed || record.listening.room || record.listening.depth)
    return {old:'the shared stereo settings'};
  return {id:1,plain:true};
}
function stageText(now,record) {
  return now.id?stageName(now.id)+(now.id>=5 && now.id<=14 && record.renderer.strength?' · '+record.renderer.strength+'%':''):now.old;
}
function stagePicker(panel,record,settings,input,btn,apply) {
  const now=stageNow(record,settings), r=record.renderer;
  panel.id='soundstage';
  const heading=node('p',null,'stageNow'), picker=node('div',null,'stages'), about=node('p',null,'stageAbout');
  const choice=Object.assign(node('input'),{type:'hidden',value:String(now.id ?? 0)});
  heading.append('Now: ',node('strong',stageText(now,record)));
  if(now.old) heading.append(now.id?', from '+now.old+'.':'. Choosing anything here replaces it.');
  picker.dataset.sound='';
  about.setAttribute('role','status');
  panel.append(heading,picker,choice,about);
  function group(parent,title,choices,text=c=>c[1]) {
    const line=node('div',null,'stageGroup');
    line.setAttribute('role','group');
    line.setAttribute('aria-label',title);
    line.append(node('span',title));
    for(const c of choices) {
      if(c[0]===14 && selected!=='USER3') continue;
      const b=node('button',text(c));
      b.type='button';
      b.dataset.mode=c[0];
      b.onclick=()=>pick(c[0]);
      line.append(b);
    }
    parent.append(line);
  }
  for(const [title,choices] of stageGroups) group(picker,title,choices);
  const labs=node('details',null,'labs'), title=node('summary','Lab effects · 27 more to try');
  addHelp(title,'Lab effects');
  labs.append(title);
  for(const [name,choices] of labChoices) group(labs,name,choices,c=>c[0]<39?c[0]-14+' · '+c[1]:c[1]);
  labs.open=now.id>=15;
  picker.append(labs);
  const sliders=node('div',null,'fields stageStrength'), fine=node('details'), fineFields=node('div',null,'fields');
  const strength=input(sliders,'Strength',r.strength||100,[20,40,60,80,100].map(i=>[i,i+'%']));
  fine.append(node('summary','Fine-tune'),fineFields);
  const level=input(fineFields,'Level (dB)',-r.trim_tenths/10,{min:-12,max:0,step:.1});
  const sends=[['direct','Direct sound (%)'],['early','Reflections (%)'],['late','Reverb (%)']].map(([key,label])=>
    input(fineFields,label,r.selected==='off'?100:r[key],{min:0,max:100,step:1}));
  panel.append(sliders,fine);
  const send=btn(panel,'',()=>{
    const id=+choice.value, scaled=id>=5 && id<=14;
    // With nothing older to override, Off leaves the shared stereo settings working.
    const none=id===1 && (now.plain || (!record.listening.mode && !record.profile.scene?.enabled &&
      !(selected==='USER1' && settings.reference)));
    apply('renderer','Set the '+selected+' soundstage to '+stageName(id),
      [1,none?0:id,scaled?+strength.value:id===1?0:100,Math.round(-level.value*10)||0,
      // A hidden control must not change the sound.
      ...sends.map(x=>x.closest('label').hidden?100:+x.value)]);
  });
  send.dataset.sound='';
  function draw() {
    const id=+choice.value;
    for(const b of picker.querySelectorAll('[data-mode]')) b.setAttribute('aria-pressed',String(+b.dataset.mode===id));
    sliders.hidden=!(id>=5 && id<=14);
    fine.hidden=id<2;
    sends.forEach(x=>{x.closest('label').hidden=id<5 || (id>=12 && id<=14);});
    about.textContent=!id?'':(stageInfo(id) ?? labInfo(id))[2]+' '+
      (id===1?'':id>=12 && id<=14 || id===39 || id===40?'Works up to 192 kHz.':'Works up to 96 kHz. Above that you hear plain stereo.');
    send.textContent='Use '+(id?stageName(id):'this')+' on '+selected;
    send.disabled=!id;
  }
  function pick(id) {
    if(id!==+choice.value) level.value=id>=15 && id<=38?-3:({3:-.2,4:-.8})[id] ?? 0;
    choice.value=String(id);
    draw();
  }
  draw();
}
function editView(record) {
  const box=el('editor');
  box.hidden=!ticket || !record?.listening;
  box.oninput=box.onchange=box.onclick=null;
  editorBaseline=null;
  box.replaceChildren();
  if (box.hidden) return;
  const {settings, discovery}=current;
  function btn(parent,label,fn,primary=true) {
    const b=node('button',label,primary?'apply':null);
    b.onclick=fn;
    parent.append(b);
    return b;
  }
  function group(parent,label) {
    const d=node('details');
    const title=node('summary',label);
    addHelp(title,label);
    d.append(title);
    parent.append(d);
    return d;
  }
  function input(parent,label,value,options) {
    const wrap=node('label',label);
    const field=node(Array.isArray(options)?'select':'input');
    if (Array.isArray(options)) {
      for (const [index,text] of options) field.add(new Option(text,index));
    } else {
      Object.assign(field,{type:'number',required:true,...options});
    }
    field.value=value;
    wrap.append(field);
    addHelp(wrap,label);
    parent.append(wrap);
    return field;
  }
  const apply=(cmd,label,value=null,slot=selected)=>{
    const invalid=[...box.querySelectorAll('input')].find(x=>!x.validity.valid && x.closest('details')?.open && !x.closest('[hidden]'));
    if (invalid) return invalid.reportValidity();
    let notice=editorChanged()?' Other unapplied edits will be discarded.':'';
    try { if(connection?.sound) notice+=soundCost([[cmd,slot,value]]); }
    catch(e) { issue(e.message);el('notice').scrollIntoView({block:'nearest'});return; }
    if (window.confirm(label+'? This may increase playback level. Lower the host volume first.'+notice))
      submitEdit(cmd,slot,value);
  };
  if(!discovery.simulated && (discovery.capabilities&32)) {
    const panel=node('div'), note=node('p','The DAC saves applied changes by itself after audio has been stopped for about ten seconds. Everything except volume and mute comes back at the next start. Unapplied drafts are not saved. To start once without saved settings, hold volume up while plugging in.');
    const status=node('p');
    status.setAttribute('role','status');
    panel.append(note);
    const describe=j=>({saved:'Settings saved',pending:'Changes not saved yet',failed:'Saving failed',held:'Not saving by itself'})[j.state]+(j.reason?' ('+j.reason+')':'')+' · '+
      (j.generation?'Generation '+j.generation+' · startup USER'+j.slot+' · brightness '+j.brightness+'%':'No saved generation');
    async function persist(write) {
      const link=connection,before=current;
      if(!link || busy) return;
      lock(true);
      status.className='';
      status.textContent='Checking device storage…';
      try {
        if(!write) {
          status.textContent=describe(await link.journal(before));
          return;
        }
        const result=await link.saveProfiles(before,prior=>{
          if(connection!==link || current!==before) return false;
          const ok=window.confirm(describe(prior)+'\n\nSave all applied settings now? Startup will use USER'+settings.selected+
            ' with brightness '+settings.brightness+'%. Unapplied drafts, host volume and mute are excluded. Keep the DAC connected.');
          if(ok) status.textContent='Saving and checking the device reply…';
          return ok;
        });
        status.textContent=result?(result.changed?'Saved · ':'Already saved · ')+describe(result):'Save canceled.';
      } catch(e) {
        status.className='warn';
        status.textContent=e.message;
      } finally {lock(false);}
    }
    btn(panel,'Check saved settings',()=>persist(false),false);
    btn(panel,'Save to DAC',()=>persist(true));
    panel.append(status);
    box.append(panel);
  } else box.append(node('p',discovery.simulated?'Simulation resets after each edit.':changesLast(current)+' Each Apply sends one edit to the Melody.'));
  const quick=node('div',null,'shortcuts');
  box.append(quick);
  btn(quick,'Activate '+selected,()=>apply('select','Activate '+selected+' and clear bypass')).dataset.sound='';
  btn(quick,'Edit EQ',()=>{loadEQ(selected);openPanel('autoeq');},false).dataset.sound='';
  const [basic,advanced]=profileTabs(box,selected);
  function scope(panel,title) {
    const area=node('div',null,'settingGroup');
    area.append(node('h3',title));
    panel.append(area);
    return area;
  }
  if(record.renderer) {
    const stage=scope(basic,'');
    const title=stage.querySelector('h3');
    title.textContent='Soundstage · '+selected;
    addHelp(title,'Soundstage');
    stagePicker(stage,record,settings,input,btn,apply);
  }
  const profile=scope(basic,selected+' · Equalizer');
  const device=scope(basic,'All profiles · Device');
  const setup=scope(advanced,'All profiles · Stereo & routing');
  const effects=scope(advanced,selected+' · Older effects');
  const stage=stageNow(record,settings);
  effects.append(node('p',rendererNames.indexOf(record.renderer?.selected)>0?
    'You can ignore these. They are not heard while Soundstage is set to '+stageName(stage.id)+'.':
    'You can ignore these. Soundstage in Basic does the same job more simply and replaces them. They work up to 96 kHz. Above that you hear plain stereo.'));
  const output=group(device,'Output & device preferences');
  output.id='output';
  const h=current.health;
  if(h.host_muted) quick.append(node('small','Muted · use your host to unmute'));
  else if(h.host_muted===false) btn(quick,'Mute DAC',()=>{
    if(window.confirm('Mute playback without changing the volume? Use your host to unmute.'))
      submitEdit('mute','USER1',1);
  },false).dataset.usb='Mute with the volume buttons on your device.';
  const volumeRow=node('div',null,'row');
  volumeRow.dataset.usb='Use the volume buttons on your device.';
  output.append(node('p','Volume affects playback. Host mute stays unchanged. The next host adjustment can replace this value.'),volumeRow);
  const steps=settings.steps, unknown=h.host_loss==null, position=unknown?null:volumeStep(h.host_loss,steps);
  const db=input(volumeRow,'Volume (dB)',unknown || h.host_loss>120?'':-h.host_loss/2,{min:-60,max:0,step:0.01});
  db.placeholder='−60 to 0';
  db.required=false;
  const step=input(volumeRow,'Step (0–'+steps+')',position??'',{min:0,max:steps,step:1});
  step.placeholder='0–'+steps;
  step.required=false;
  const note=node('small');
  note.textContent=unknown?'Volume unknown':h.host_loss>120?'Below the local range · '+(-h.host_loss/2)+' dB':
    'Requested '+(-h.host_loss/2)+' dB · '+(position===null?'between steps':position+' of '+steps);
  const valid=field=>field.validity.valid && Number.isFinite(field.valueAsNumber);
  const fromDb=()=>Math.ceil(-db.valueAsNumber*(steps/60))*(120/steps);
  db.oninput=()=>{
    step.value=valid(db)?volumeStep(fromDb(),steps):'';
    note.textContent=valid(db)?'Will set '+(-fromDb()/2)+' dB':'Enter −60 to 0 dB.';
  };
  step.oninput=()=>{
    db.value=valid(step)?-stepLoss(step.valueAsNumber,steps)/2:'';
    note.textContent=valid(step)?'Will set '+db.value+' dB':'Enter a whole step from 0 to '+steps+'.';
  };
  btn(volumeRow,'Set volume',()=>{
    if(!db.reportValidity() || !valid(db)) { db.focus(); return; }
    const loss=fromDb();
    apply('loss','Change playback volume to '+(-loss/2)+' dB',loss,'USER1');
  });
  output.append(note,node('p','Each step is '+(60/steps)+' dB. Step 0 is −60 dB. Mute is separate. The last step is 0 dB. Intermediate entries round quieter.'));
  if(h.range_mask){
    const range=['Low','High'];
    output.append(row('Active converter range',h.active_range?range[h.active_range-1]:'No active readback'));
    if(h.range_mask===3){
      const line=node('div',null,'row preference');
      const field=input(line,'Requested range',h.gain,[[0,'Low'],[1,'High']]);
      line.append(node('small','The loudness stays the same. High leaves more room to turn it up. Your volume slider moves to match, and sound pauses for a moment.'));
      btn(line,'Apply',()=>apply('gain','Switch to '+range[+field.value]+' output range',+field.value,'USER1'),false);
      output.append(line);
    }else output.append(node('p','Low range only. High range is unavailable on this board.'));
  }
  const dreNote=h.commanded_dre==null?'Staged for next stream':
    ('Commanded '+(h.commanded_dre?'on':'off')+' · Effect unverified'+
      (h.commanded_dre===settings.dre?'':' · Change pending'));
  const status=bit=>h.preference_available&bit?h.preference_verified&bit?'Applied':'Staged for next stream':'Preference only';
  for(const [key,title,value,choices,note] of [
    ['filter','DAC filter',h.filter,filters.map((x,i)=>[i,x]),status(32)],
    ['class_ab','Supply',settings.class_ab,[[0,'Class H · adaptive'],[1,'Class AB · fixed']],status(8)],
    ['dre','DRE',settings.dre,[[0,'Off'],[1,'On']],h.preference_available&16?dreNote:status(16)],
    ['brightness','Playback indicator',settings.brightness ? 100 : 0,[[0,'Off'],[100,'On']],h.preference_available&4?'Rate and slot pulses':'Preference only']
  ]){
    if(value==null) continue;
    const line=node('div',null,'row preference'), field=input(line,title,value,choices);
    const active=h['active_'+key];
    const activeLabel=choices.find(([id])=>id===active)?.[1];
    line.append(node('small',activeLabel && active!==value ?
      'Active · '+activeLabel+' · Change pending for next stream' : note));
    btn(line,'Apply',()=>apply(key,'Change '+title+' to '+(field.selectedOptions?.[0]?.textContent||field.value),+field.value,'USER1'),false);
    output.append(line);
  }
  output.append(node('p','Preferences without hardware support only change the value in RAM. Profile backups include the filter on supported devices. Changes take effect on the next converter initialization.'));
  if(!discovery.simulated && discovery.uac) {
    const digital=group(setup,'Digital output · Untested');
    digital.dataset.usb='Needs USB. Use Chrome or Edge on a computer.';
    digital.append(node('p','Sends S/PDIF from the 3.5 mm jack to a receiver through a coaxial adapter. Nobody has tried this on a real receiver yet, so it may not work. It is off unless you turn it on.'),
      node('p','Unplug headphones from the 3.5 mm jack first. The DAC cannot tell them from an adapter. EQ and volume apply, so turn the volume up for full level. The 4.4 mm jack keeps playing. DSD is not sent.'));
    const digitalNote=node('p','Stop playback before changing it.');
    digitalNote.setAttribute('role','status');
    digital.append(digitalNote);
    for(const on of [true,false]) btn(digital,on?'Turn on':'Turn off',()=>changeDigital(on,digitalNote),false);
    const next=3-discovery.uac;
    const mode=group(setup,'USB Audio · Class '+discovery.uac);
    mode.dataset.usb='Needs USB. Use Chrome or Edge on a computer.';
    mode.append(node('p','Class 1 supports older hosts up to 96 kHz. Class 2 supports up to 384 kHz. Switching requires dual-class firmware'+(savesSettings(current)?'.':' and lasts until power off.')));
    const note=node('p','Stop playback and choose another sound output. The DAC will disconnect briefly. It then looks like a new device, so allow it if your computer asks.');
    note.setAttribute('role','status');
    mode.append(note);
    btn(mode,'Check compatibility for Class '+next,()=>changeUSBClass(next,note),false);
  }
  if(current.health.microphone) {
    const mic=current.health.microphone;
    const panel=group(setup,'Headset microphone · '+(mic.requested?'On':'Off'));
    panel.id='micPanel';
    if(mic.diagnosticsUnavailable) panel.append(node('p','Microphone timing unavailable. Permission read successfully.'));
    const stats=mic.diagnostics;
    const details=node('div',null,'tech usbOnly');
    panel.append(details);
    if(stats) details.append(row('Capture',stats.fault?'Stopped · '+stats.fault:stats.phase),
      row('Packets sent',stats.packets+' · '+stats.late+' late intervals'),
      row('Peak service',stats.peak_us.toFixed(1)+' µs · DMA wait '+stats.max_poll_us+' µs'),
      row('Clock adjustments',stats.corrections+' · last delta '+stats.last_delta));
    details.append(row('Headset',mic.checking?'Checking…':!mic.valid?'Unknown':mic.detected?'Detected':'Absent'),
      row('Accessory ADC2',mic.valid?String(mic.raw):'No current reading'),
      row('Inline key band',['None','Low','Middle','High'][mic.key_band]),
      row('Source',mic.available?'Available':'Unavailable'),
      row('Host request',mic.alternate?([0,16,24][mic.alternate]+' bit · '+mic.rate_hz+' Hz'):'Idle'),
      row('Requested gain',mic.requested_gain_db+' dB'),
      row('Capture',mic.armed?(mic.packet_pending?'Packet queued':'Armed'):'Inactive'),
      row('Overruns',mic.overruns));
    if (mic.requested)
      panel.append(node('p','Your computer or phone decides which apps can record. Choose Disable microphone to turn it off on the DAC.'));
    if (mic.available && mic.valid && mic.detected && !mic.checking)
      panel.append(node('p','Your computer lists the microphone separately from playback. Each can run at 44.1 or 48 kHz.'));
    if (!mic.available || !mic.valid || mic.checking)
      panel.append(node('p',!mic.available?'Reconnect with a microphone headset attached to check again.':
        'Recording is paused. Refresh to check the headset before allowing recording again.'));
    const action=btn(panel,mic.requested?'Disable microphone':'Enable microphone',()=>{
      if(mic.requested && connection.sound) {
        if(window.confirm('Turn off the headset microphone? Apps then record silence. Read from DAC still works.'+soundCost([['mic','USER1',false]])))
          submitEdit('mic','USER1',false);
        return;
      }
      if(mic.requested) return stopMicrophone();
      if(window.confirm('Turn on the headset microphone? Apps allowed to use it can then record.'+(connection.sound?soundCost([['mic','USER1',true]]):'')))
        submitEdit('mic','USER1',true);
    },false);
    const unavailable=!mic.available || !mic.valid || !mic.detected || mic.checking || mic.exhausted;
    if(mic.refused) panel.append(node('small','It was turned off over USB. Turn it on there, or unplug the DAC.'));
    action.disabled=!mic.requested && (unavailable || !!mic.refused);
    const level=input(panel,'Microphone gain',mic.requested_gain_db,
      Array.from({length:17},(_,i)=>[(i-16)*1.5,((i-16)*1.5)+' dB']));
    level.disabled=unavailable;
    const setLevel=btn(panel,'Apply microphone gain',()=>{
      if(!window.confirm('Set microphone gain to '+level.value+' dB? This briefly interrupts a recording. The input level on your computer can change it again.'+
        (connection.sound?soundCost([['mic-gain','USER1',Number(level.value)]]):''))) return;
      submitEdit('mic-gain','USER1',Number(level.value));
    },false);
    setLevel.disabled=true;
    level.addEventListener('change',()=>{setLevel.disabled=unavailable || Number(level.value)===mic.requested_gain_db;});
  }
  const label=group(profile,'Profile name · '+selected);
  const name=input(label,'Name',record.name,{type:'text',maxLength:8,minLength:1});
  btn(label,'Rename',()=>apply('name','Rename '+selected,name.value.toUpperCase()));
  const global=group(device,'Global balance & bypass');
  const fields=node('div',null,'fields');
  global.append(fields);
  const balance=input(fields,'Balance (dB)',(settings.balance-12)/2,{min:-6,max:6,step:0.5});
  global.append(node('p','Negative attenuates left. Positive attenuates right.'));
  btn(global,'Apply balance',()=>apply('balance','Set balance to '+balance.value+' dB',Number(balance.value)*2,'USER1'));
  const bypass=settings.bypass?'Disable bypass':'Enable bypass';
  btn(global,bypass,()=>apply('bypass',bypass,!settings.bypass,'USER1'),false).dataset.sound='';

  const controls=group(setup,'Stereo & speakers');
  if(rendererNames.indexOf(record.renderer?.selected)>0) controls.append(node('p','Mostly not used by '+selected+' while its Soundstage is '+stageName(stage.id)+'.'));
  const buttons=group(device,'Volume buttons & steps');
  const choices=labels=>labels.map((v,i)=>[i,v]);
  if(Number.isInteger(current.health.genre)){
    const panel=group(device,'EQ presets');
    const field=input(panel,'Temporary EQ',current.health.genre,choices(genreNames));
    panel.append(node('p','Replaces the active EQ while keeping its spatial settings. Backups keep your original EQ. Choose USER EQ to return. Applying clears bypass.'));
    btn(panel,'Apply preset',()=>apply('genre','Use '+genreNames[field.value],+field.value,'USER1'));
  }
  for(const [key,title,options] of [
    ['speakers','Speaker rendering',choices(['Off','On'])],
    ['width','Stereo width (%)',{min:0,max:200,step:1}],
    ['crossfeed','Crossfeed',choices(['Off','Light','Medium','Strong'])],
    ['spatial','Spatial slot',choices(['Off','USER1','USER2','USER3'])],
    ['reference','Reference',choices(['Off','Natural','Wide'])],
    ['local_keys','Volume keys',choices(['Host HID','Device volume'])],
    ['steps','Volume steps',[[60,'60'],[120,'120']]]
  ]) {
    const line=node('div',null,'row');
    const field=input(line,title,settings[key],options);
    btn(line,'Apply',()=>{
      const rounding=key==='steps' && +field.value===60 && h.host_loss%2 && !connection?.sound;
      apply(key,'Change '+title.toLowerCase()+(rounding?' and lower volume by 0.5 dB':''),+field.value,'USER1');
    },false);
    (key==='steps'||key==='local_keys'?buttons:controls).append(line);
  }
  const personal=group(effects,'LAB 24 · Personal EQ · '+selected);
  personal.append(node('p','Three peaking bands per ear. Choose 24 · Personal under Soundstage, Lab effects to hear them.'));
  const ears=record.personal.map(([hz,q,db],i)=>{
    const fields=node('div',null,'fields');
    const enabled=input(fields,(i<3?'Left ':'Right ')+(i%3+1),+!!hz,[[0,'Off'],[1,'On']]);
    const freq=input(fields,'Hz',hz||1000,{min:20,max:20000,step:1});
    const quality=input(fields,'Q',q?q/10:1,{min:0.1,max:20,step:0.1});
    const gain=input(fields,'Gain (dB)',db/10,{min:-12,max:12,step:0.1});
    enabled.onchange=()=>{freq.disabled=quality.disabled=gain.disabled=enabled.value==='0';};
    enabled.onchange();
    personal.append(fields);
    return ()=>+enabled.value?[+freq.value,Math.round(+quality.value*10),Math.round(+gain.value*10)]:[0,0,0];
  });
  btn(personal,'Apply personal EQ',()=>apply('personal','Replace both ears on '+selected,ears.map(f=>f())));
  const l=record.listening;
  const listen=group(effects,'Listening mode · '+selected);
  const f=node('div',null,'fields');
  listen.append(f);
  listen.id='listening';
  const modes=modeLabels;
  const mode=input(f,'Mode',l.mode,modes.map((name,i)=>[i,name]).filter(([i])=>i!==4 || selected==='USER3'));
  const levels=[0,20,40,60,80,100].map(i=>[i,i+'%']);
  const strength=input(f,'Strength',l.strength,levels);
  const trim=input(f,'Trim (dB)',-l.trim_tenths/10,{min:-12,max:0,step:0.1});
  const eq=input(f,'EQ strength',l.eq,levels);
  const depth=input(f,'Depth',l.depth,levels);
  const room=input(f,'Room',l.room,levels);
  mode.onchange=()=>{
    const direct=Number(mode.value)>=12, dry=Number(mode.value)<=1;
    strength.disabled=direct||dry;
    strength.options[0].disabled=!dry;
    strength.value=dry?0:direct?100:Number(strength.value)||100;
  };
  mode.onchange();
  btn(listen,'Apply listening',()=>apply('listen','Change listening on '+selected,{
    mode:+mode.value,strength:+strength.value,trim_tenths:Math.round(-trim.value*10)||0,
    eq:+eq.value,depth:+depth.value,room:+room.value
  }));

  sceneEditor(group(effects,'Custom spatial scene · '+selected),record,settings,selected,input,btn,apply);
  const p=record.profile, param=group(profile,'Equalizer · '+selected);
  param.id='equalizer';
  param.append(node('p',(p.eq?'On':'Off')+' · '+p.bands.length+' band'+(p.bands.length===1?'':'s')+' · '+p.preamp_db+' dB preamp'));
  btn(param,'Edit EQ',()=>{loadEQ(selected);openPanel('autoeq');}).dataset.sound='';
  if(p.bands.length) btn(param,p.eq?'Turn EQ off':'Turn EQ on',()=>
    apply('eq','Turn EQ '+(p.eq?'off':'on')+' in '+selected,{...p,eq:!p.eq}),false);
  btn(param,'Reset EQ',()=>apply('eq','Flatten EQ and reset preamp on '+selected,{eq:false,preamp_db:0,bands:[]}),false).dataset.sound='';
  trackEditor(box);
  soundLimits();
}

function issue(message) {
  el('notice').hidden=!message;
  el('notice').textContent=message || '';
}
function micNotice(message) {
  el('micBanner').hidden=!message;
  el('micState').textContent=message || '';
}
async function stopMicrophone() {
  if(busy || classReturn) return;
  lock(true);
  let temporary=null;
  try {
    let link=connection;
    if(!link) {
      const devices=(await navigator.hid.requestDevice({filters:vendorFilters})).filter(isTimbre);
      requireOK(devices.length===1,'Select the DAC you want to stop.');
      temporary=link=new TimbreLink(devices[0]);
      if(!link.device.opened) await link.device.open();
    }
    const state=await link.stopMicrophone();
    requireOK(temporary || link===connection,'DAC disconnected.');
    if(current && !temporary) {
      current.health.microphone=state;
      // Keep unapplied edits, even if the microphone panel is stale.
      if(ticket && !editorChanged()) editView(current.profiles[selected]);
      else if(el('micPanel')) el('micPanel').hidden=true;
    }
    micNotice('');
    el('state').textContent='Microphone off · confirmed by DAC';
  } catch(e) {
    micNotice('Microphone state unknown');
    issue(e.message+' If you cannot confirm the stop, unplug USB to clear permission.');
  } finally {
    if(temporary) await temporary.close().catch(()=>{});
    lock(false);
  }
}
el('micStop').onclick=stopMicrophone;
function show(data) {
  micNotice(data.health.microphone?.armed?'Microphone in use':'');
  if(current && data.health.underruns>=current.health.underruns &&
     data.diagnostics.elapsed_ms>=current.diagnostics.elapsed_ms)
    data.newUnderruns=data.health.underruns-current.health.underruns;
  document.body.classList.remove('offline');
  current=data;
  ticket=!!(data.discovery.capabilities&16);
  el('resetLasts').hidden=savesSettings(current);
  el('backup').hidden=!ticket;
  el('compare').hidden=!ticket;
  el('match').hidden=!ticket;
  resetMatch();
  restoreText=soundOps=null;
  el('restore').hidden=true;
  el('comparison').textContent='Reads all three slots. No settings will be changed.';
  el('access').textContent=ticket?'EDITABLE':'READ ONLY';
  el('content').hidden=true;
  render(data);
  el('welcome').hidden=true;
  el('summary').hidden=false;
  updateDestinations();
  if(!eqEdited) loadEQ(eqLoaded || selected);
  el('content').hidden=false;
  el('result').textContent='';
}
let focusBefore=null;
function lock(on) {
  // Inert areas lose the focus. Give it back when they work again.
  if(on) focusBefore=document.activeElement;
  busy=on;
  if(on) stopWatching();
  el('micStop').disabled=on;
  el('classCancel').disabled=on;
  el('jump').inert=on;
  el('connect').disabled=el('connectNow').disabled=el('refresh').disabled=on;
  el('content').inert=el('autoeq').inert=on;
  if(on) return;
  soundLimits();
  if(focusBefore?.isConnected && [null,document.body].includes(document.activeElement)) focusBefore.focus({preventScroll:true});
  focusBefore=null;
}
async function detach() {
  stopWatching();
  el('jump').hidden=true;
  el('techRow').hidden=true;
  document.body.classList.add('offline');
  const old=connection;
  micNotice('');
  connection=current=selected=ticket=null;
  profileViews.clear();
  resetMatch();
  support({});
  soundLimits(false);
  el('content').hidden=el('refresh').hidden=el('soundNote').hidden=true;
  el('welcome').hidden=false;
  el('summary').hidden=true;
  updateDestinations();
  el('state').textContent='No device connected';
  el('access').textContent='OFFLINE';
  el('connect').textContent='Connect DAC';
  if(old) await old.close().catch(()=>{});
}
function clearClassReturn(){
  classReturn=null;
  el('classReturn').hidden=true;
}
el('classCancel').onclick=()=>{
  if(busy) return;
  clearClassReturn();
  el('welcome').hidden=false;
  el('connect').textContent='Connect DAC';
  issue('Verification stopped. Reconnect to inspect the current class.');
};
async function changeDigital(on,note){
  const link=connection;
  if(!link || busy) return;
  if(on && !window.confirm('Turn on the untested digital output? Make sure that a coaxial adapter, not headphones, is in the 3.5 mm jack.')) return;
  lock(true);
  try {
    const state=await link.changeSpdif(on);
    note.textContent=state.requested?'On. It starts with the next playback.':'Off.';
  } catch(e) {
    note.textContent=e.message.startsWith('No reply')?'This firmware has no digital output.':e.message;
  } finally {lock(false);}
}
async function changeUSBClass(next,note){
  const link=connection;
  if(!link || busy || classReturn || !allowDraftReset('Change USB class')) return;
  lock(true);
  let sent=false;
  try {
    note.textContent='Checking playback and firmware support…';
    const granted=await navigator.hid.getDevices?.().catch(()=>null);
    const pending=await link.changeClass(next,()=>{
      sent=connection===link && window.confirm('Switch to USB Audio Class '+next+'? The DAC will briefly disconnect and look like a new device. Allow it if your computer asks. Keep the host volume low when reconnecting.');
      return sent;
    });
    if(!pending) {note.textContent='Canceled. USB mode unchanged.';return;}
    classReturn=pending;
    await detach();
    issue('');
    const panel=el('classReturn'), state=el('classState');
    panel.hidden=false;
    el('welcome').hidden=true;
    state.textContent='Waiting for Class '+next+'… If your computer asks to allow a new accessory, allow it.';
    el('connect').textContent='Verify Class '+next;
    // A changed PID often requires a fresh user gesture. Look for a
    // single granted match first, then offer a filtered browser chooser.
    for(let i=0;i<12 && granted;i++){
      await new Promise(resolve=>setTimeout(resolve,250));
      const matches=(await navigator.hid.getDevices().catch(()=>[]))
        .filter(d=>!granted.includes(d) && isTimbre(d) && d.productId===classPID(next));
      if(matches.length===1) {
        lock(false);
        return await refresh(matches[0]);
      }
    }
    state.textContent='Choose Verify Class '+next+' above and allow access to the reconnected DAC.';
  } catch(e) {
    if(sent){
      await detach();
      issue('Switch unconfirmed. Reconnect to check the current class. '+e.message);
    } else {
      note.textContent='No switch requested. '+(e.message.startsWith('No reply') ?
        'No response to the compatibility check. The current firmware may not support switching.' : e.message);
    }
  } finally { lock(false); }
}
function classPID(target){return target===1?0x127:0x126;}
async function refresh(device=null) {
  if(busy) return;
  lock(true);issue('');
  try {
    if(device) {
      connection=new TimbreLink(device);
      if(!device.opened) await device.open();
    }
    el('state').textContent='Reading device…';
    const active=connection;
    if(classReturn) await active.verifyClass(classReturn);
    const snapshot=await active.snapshot();
    requireOK(connection===active,'DAC disconnected during refresh.');
    show(snapshot);
    if(classReturn) {
      clearClassReturn();
      el('state').textContent='Verified USB Audio Class '+active.uac;
    }
    el('connect').textContent='Disconnect';
    el('refresh').hidden=false;
  } catch(e) {
    if(connection?.caps&64) micNotice('Refresh failed · microphone state unknown');
    await detach();
    if(classReturn) {
      el('welcome').hidden=true;
      el('connect').textContent='Verify Class '+classReturn.expected;
      el('classState').textContent=e.message+' Choose Verify Class '+classReturn.expected+' to try again.';
    } else issue(e.message);
  } finally { lock(false); }
}
async function submitEdit(command,slot,value,extra=[]) {
  if(!ticket || busy || !connection) return;
  const link=connection;
  lock(true);issue('');
  try {
    if(!link.sound) el('state').textContent='Checking readback…';
    let next=link.sound?await link.editAll(slot,[[command,value],...extra]):await link.edit(current,command,slot,value);
    if(!link.sound) for(const [cmd,arg] of extra){
      requireOK(link===connection,'Device disconnected.');
      next=await link.edit(next,cmd,slot,arg);
    }
    requireOK(link===connection,'Device disconnected.');
    show(next);
    if(link.sound) {
      el('result').textContent='Sent by sound. If nothing changed, send it again'+
        (next.discovery.features?'':', or check that the DAC has the newest firmware')+'. '+changesLast(current);
      return;
    }
    el('result').textContent='Device readback confirmed. '+changesLast(current);
    if(command==='mic')
      el('result').textContent=value?'Microphone on. Your computer or phone decides which apps can use it.':'Microphone disabled.';
    if(command==='mic-gain')
      el('result').textContent='Input gain request confirmed. The host can change it. Recording permission is unchanged.';
    if(command==='mute')
      el('result').textContent='Mute confirmed. Volume is unchanged. Use your host to unmute at a low level.';
    if(command==='autoeq') {
      inspect(slot);
      el('eqTarget').textContent=slot+' EQ confirmed by device readback. '+changesLast(current);
    }
  } catch(e) {
    if(link!==connection) return issue('The DAC was disconnected before it confirmed the change. Reconnect and check the settings.');
    if(link.sound) {el('state').textContent='Not sent';return issue(e.message);}
    ticket=false;
    updateDestinations();
    el('editor').hidden=true;
    el('state').textContent='Refresh required';
    if(command==='mic' || command==='mic-gain') micNotice('Microphone state unknown');
    issue('Edit unconfirmed. '+(extra.length?'Some changes may have applied. ':'')+e.message);
    el('notice').scrollIntoView({block:'nearest'});
  } finally { lock(false); }
}
el('compareFile').onchange=async event=>{
  const file=event.target.files[0], link=connection;
  event.target.value='';
  if(!file || busy || !ticket || !link || !allowDraftReset('Compare the backup')) return;
  lock(true);issue('');
  const result=el('comparison');
  restoreText=soundOps=null;
  el('restore').hidden=true;
  result.textContent='Comparing profiles…';
  try {
    requireOK(file.size<=262144,'Backup exceeds 256 KiB.');
    const text=await file.text();
    requireOK(link===connection,'Device disconnected.');
    const data=await link.snapshot();
    const changes=await compareBackup(text,data);
    if(data.health.genre) changes.push('Clear temporary EQ preset');
    requireOK(link===connection,'Device disconnected.');
    show(data);
    result.textContent=changes.length ? 'Changed fields · '+changes.join(', ') :
      'All saved profiles, supported preferences and selection match. Revision counters are ignored.';
    const version=JSON.parse(text).version;
    if(version<3 && data.health.filter!==undefined)
      result.textContent+=' This backup leaves the current filter unchanged.';
    if(version===3 && data.health.filter===undefined)
      result.textContent+=' The default filter cannot be checked on this device.';
    if(link.sound){
      const ops=await soundRestore(text,data);
      if(!data.discovery.read) result.textContent='This page has not read the DAC, so it will send the whole backup.';
      if(ops.length){
        result.textContent+=soundCost(ops);
        soundOps=ops;
        el('restore').hidden=false;
      }
    } else if(changes.length){
      const ops=await planRestore(text,data);
      const staged=ops.filter(([cmd])=>['class_ab','dre','filter','brightness'].includes(cmd));
      if(staged.length){
        const labels={class_ab:['Class H','Class AB'],dre:['DRE off','DRE on'],filter:filters};
        result.textContent+=' Requested preferences · '+staged.map(([k,,v])=>
          k==='brightness'?'Indicator '+v+'%':labels[k][v]).join(', ')+'.';
        if(staged.some(([cmd])=>cmd==='dre')) result.textContent+=data.health.preference_available&16?
          ' DRE is staged for muted setup. Its effect is unverified.':' DRE is a preference only.';
        if(staged.some(([cmd])=>cmd==='filter'||cmd==='class_ab'))
          result.textContent+=' Converter changes take effect at the next muted setup.';
      }
      restoreText=text;
      el('restore').hidden=false;
    }
  } catch(e) { result.textContent=(result.textContent.startsWith('Changed fields')?result.textContent+' · Restore unavailable. ':'')+e.message; } finally { lock(false); }
};
el('backup').onclick=async()=>{
  if(busy || !ticket || !connection || !allowDraftReset('Back up applied settings')) return;
  if(connection.sound && !current.discovery.read) {
    issue(readFirst+' A backup needs the settings the DAC is using.');
    return el('notice').scrollIntoView({block:'nearest'});
  }
  lock(true);issue('');
  try {
    const link=connection, data=await stableProfiles(link);
    requireOK(connection===link,'Device disconnected.');
    const text=await profileBackup(data);
    requireOK(connection===link,'Device disconnected.');
    show(data);
    downloadProfiles(text,'timbre-profiles.json');
  } catch(e) { issue(e.message); } finally { lock(false); }
};
// File-only comparison is independent of the device and update sessions.
{
  const before=el('backupBefore'), after=el('backupAfter');
  const button=el('diffBackups'), result=el('backupResult');
  let version=0;
  before.onchange=after.onchange=()=>{
    ++version;
    result.textContent='';
    button.disabled=!before.files?.length || !after.files?.length;
  };
  button.onclick=async()=>{
    if(button.disabled) return;
    const attempt=++version;
    button.disabled=true;
    result.textContent='Checking both backups…';
    try {
      const files=[before.files[0],after.files[0]];
      requireOK(files.every(f=>f.size && f.size<=65536),'Choose two JSON backups up to 64 KiB each.');
      const report=await compareProfileFiles(...await Promise.all(files.map(f=>f.text())));
      if(attempt!==version) return;
      const summary=report.same_configuration?'All profiles and settings match.':
        'Changed fields · '+report.changes.join(', ')+'.';
      const revisions=Object.entries(report.revisions).map(([slot,[a,b]])=>slot+' '+(a===b?a:a+' → '+b));
      result.textContent=summary+' Revisions (shown separately) · '+revisions.join(' · ');
    } catch(e) {
      if(attempt===version) result.textContent='Cannot compare backups. '+e.message;
    } finally { if(attempt===version) button.disabled=false; }
  };
}
function downloadProfiles(text,name) {
    const link=node('a');
    link.download=name;
    link.href=URL.createObjectURL(new Blob([text],{type:'application/json'}));
    link.click();
    setTimeout(()=>URL.revokeObjectURL(link.href),1000);
}
el('connectNow').onclick=()=>el('connect').click();
el('refresh').onclick=()=>{if(!busy && allowDraftReset('Refresh from DAC')) return refresh();};
el('connect').onclick=async()=>{
  if(busy) return;
  if(connection) return allowDraftReset('Disconnect')?detach():undefined;
  issue('');
  try {
    const filters=classReturn ? vendorFilters.filter(f=>f.productId===classPID(classReturn.expected)) : dacFilters;
    const picked=await navigator.hid.requestDevice({filters}), devices=picked.filter(isTimbre);
    if(picked.length && !devices.length) {
      issue('This DAC does not run Timbre yet. ');
      const link=node('a','Install it on the Flash firmware page.');
      link.href='flash.html';
      el('notice').append(link);
      return;
    }
    requireOK(devices.length===1,'Select one DAC running Timbre.');
    await refresh(devices[0]);
  } catch(e) { issue(e.message); }
};
if(!navigator.hid) {
  el('connect').disabled=true; // sound.js connects by sound instead
} else {
  navigator.hid.addEventListener('disconnect',e=>{
    if(e.device===connection?.device) {detach();issue('Melody disconnected.');}
  });
  window.addEventListener('pagehide',()=>detach());
  // Connect without a click to a DAC this browser may already use, both when
  // the page opens and when the DAC is plugged in.
  const autoConnect=async()=>{
    const ready=()=>!busy && !connection && !classReturn;
    if(!ready()) return;
    const found=(await navigator.hid.getDevices()).filter(isTimbre);
    if(found.length===1 && ready()) await refresh(found[0]);
  };
  navigator.hid.addEventListener('connect',e=>{if(isTimbre(e.device)) setTimeout(autoConnect,700);});
  setTimeout(autoConnect);
}

// Decorative linework only. The response plot below is computed from EQ settings.
function vector(tag,attrs,parent,text) {
  const n=document.createElementNS('http://www.w3.org/2000/svg',tag);
  for(const key of Object.keys(attrs)) n.setAttribute(key,attrs[key]);
  if(text!=null) n.textContent=text;
  parent.append(n);
  return n;
}
for(let i=0;i<43;i++){
  const k=i/42;
  vector('path',{d:'M0 125 C145 '+(147-210*k)+' 164 '+(172+64*k)+' 290 '+(86+21*k)+
    ' S433 '+(185*k-94)+' 630 '+(163-120*k),fill:'none',
    stroke:i<27?'#80ffd5':'#aac0ff','stroke-opacity':.26+k*.55,'stroke-width':.9},el('wave'));
}

const bandColors=['#ff9f8a','#ffca82','#e8e07a','#a8e07f','#6fe0a8','#6fd9e0','#7fb8ff','#a7a2ff','#d79bff','#ff9bd2'];
const hzText=hz=>hz<1000?Math.round(hz)+' Hz':(hz/1000).toFixed(hz<10000?2:1)+' kHz';
const dbText=db=>(db>=.05?'+':db<=-.05?'−':'')+Math.abs(db).toFixed(1)+' dB';
// Draw the EQ shape around 0 dB. Preamp only shifts the level, so it is left
// out. With move, every band has a point that can be dragged.
function plotEQ(host,profile,{prior,ideal,rate=48000,move}={}) {
  let plot=host.plot;
  if(!plot?.svg.isConnected){
    host.replaceChildren();
    const svg=vector('svg',{role:'img'},host);
    plot=host.plot={svg,art:vector('g',{},svg),points:vector('g',{},svg),probe:vector('g',{},svg)};
    if(move) svg.classList.add('editable');
    const at=e=>{
      const box=svg.getBoundingClientRect(), {W,H}=plot;
      return [(e.clientX-box.left)*W/box.width,(e.clientY-box.top)*H/box.height];
    };
    svg.addEventListener('pointerdown',e=>{
      const point=e.target.closest('[data-band]');
      if(!point || !plot.move) return;
      e.preventDefault();
      plot.drag=+point.dataset.band;
      plot.pointer=e.pointerId;
      // Keep the grab offset, so a point does not jump when touched off center.
      const [px,py]=at(e), {e:cx,f:cy}=point.transform.baseVal.consolidate().matrix;
      plot.grab=[cx-px,cy-py];
      svg.setPointerCapture(e.pointerId);
      plot.probe.replaceChildren();
    });
    svg.addEventListener('pointermove',e=>{
      const [px,py]=at(e);
      if(plot.drag!=null){
        if(e.pointerId!==plot.pointer) return;
        const hz=Math.min(20000,Math.max(20,plot.hz(px+plot.grab[0])));
        const db=Math.min(18,Math.max(-18,plot.db(py+plot.grab[1])));
        plot.move(plot.drag,Math.round(+hz.toPrecision(3)),Math.round(db*10)/10);
      } else if(e.pointerType==='mouse') plot.read(px);
    });
    const drop=()=>{
      if(plot.drag==null) return;
      plot.drag=null;
      plot.redraw();
    };
    svg.addEventListener('pointerup',drop);
    svg.addEventListener('pointercancel',drop);
    svg.addEventListener('pointerleave',()=>plot.probe.replaceChildren());
    new ResizeObserver(()=>{if(svg.isConnected && host.clientWidth && host.clientWidth!==plot.W) plot.redraw();}).observe(host);
  }
  plot.redraw=()=>plotEQ(host,profile,{prior,ideal,rate,move});
  plot.move=move;
  const {svg,art,points,probe}=plot, on=p=>({...p,eq:true,preamp_db:0});
  const W=host.clientWidth || 640, H=Math.round(Math.min(340,Math.max(230,W*.5)));
  Object.assign(plot,{W,H});
  svg.setAttribute('viewBox','0 0 '+W+' '+H);
  svg.setAttribute('aria-label','EQ shape without preamp, 20 Hz to 20 kHz at '+rate+' Hz');
  const bands=profile.bands, drag=bands[plot.drag], lines=[profile,...[prior,ideal].filter(Boolean)].map(p=>p.eq || p===profile?on(p):{...p,preamp_db:0});
  // While a band is dragged, also trace what it does by itself.
  const curves=eqCurves([...lines,...(drag?[on({bands:[drag]})]:[])],rate), held=drag && curves.pop();
  const peak=Math.max(...curves.flat().map(v=>Math.abs(v[1])),...bands.map(b=>Math.abs(b.db)));
  let range=[6,9,12,18,24,36,60].find(r=>peak<=r-1) || 3*Math.ceil(peak/3+1);
  if(plot.drag!=null) range=Math.max(range,plot.range); // hold still while dragging
  plot.range=range;
  const left=38, right=W-12, top=14, low=H-26, mid=(top+low)/2, span=Math.log(1000);
  const x=hz=>left+(right-left)*Math.log(hz/20)/span, y=db=>mid-(mid-top)*db/range;
  plot.hz=px=>20*Math.exp(span*(px-left)/(right-left));
  plot.db=py=>(mid-py)*range/(mid-top);
  const path=c=>'M'+c.map(([hz,db])=>x(hz).toFixed(1)+' '+y(db).toFixed(1)).join('L');
  art.replaceChildren();
  const labels=W<480?[20,100,1000,10000]:[20,50,100,200,500,1000,2000,5000,10000,20000];
  for(const decade of [10,100,1000,10000]) for(let k=1;k<10;k++){
    const hz=k*decade;
    if(hz<20 || hz>20000) continue;
    vector('line',{x1:x(hz),x2:x(hz),y1:top,y2:low,stroke:'#8fb3b0','stroke-opacity':k===1?.22:.08},art);
    if(labels.includes(hz)) vector('text',{x:x(hz),y:H-8,'text-anchor':hz===20000?'end':hz===20?'start':'middle'},art,
      hz<1000?hz:hz/1000+'k');
  }
  for(const k of [-1,-2/3,-1/3,0,1/3,2/3,1]){
    const db=k*range;
    vector('line',{x1:left,x2:right,y1:y(db),y2:y(db),stroke:'#8fb3b0','stroke-opacity':k?.1:.5},art);
    vector('text',{x:left-7,y:y(db)+4,'text-anchor':'end'},art,(db>0?'+':db<0?'−':'')+Math.abs(db));
  }
  if(held) vector('path',{d:path(held),fill:'none',stroke:bandColors[plot.drag%10],'stroke-opacity':.7,'stroke-width':1.25},art);
  for(let i=curves.length-1;i>0;i--){
    const target=ideal && i===curves.length-1;
    vector('path',{d:path(curves[i]),fill:'none',stroke:target?'#ffca82':'#afbbff','stroke-width':1.75,
      'stroke-dasharray':target?'2 4':'6 4'},art);
  }
  vector('path',{d:path(curves[0]),fill:'none',stroke:'#83ecc9','stroke-width':2.75,'stroke-linejoin':'round',
    'stroke-linecap':'round','stroke-opacity':profile.eq?1:.45},art);
  // Points keep their elements, so a finger or pen stays on the one it holds.
  const count=move?bands.length:0;
  while(points.childElementCount>count) points.lastChild.remove();
  while(points.childElementCount<count){
    const i=points.childElementCount, g=vector('g',{'data-band':i},points);
    vector('circle',{r:18,fill:'transparent'},g);
    vector('circle',{r:9,fill:'#10201f',stroke:bandColors[i%10],'stroke-width':2},g);
    vector('text',{y:4,'text-anchor':'middle'},g,i+1);
  }
  if(move) bands.forEach((b,i)=>points.children[i].setAttribute('transform',
    'translate('+x(b.hz).toFixed(1)+' '+y(b.db).toFixed(1)+')'));
  plot.read=px=>{
    probe.replaceChildren();
    if(px<left || px>right) return;
    const hz=plot.hz(px), c=curves[0], k=c.findIndex(v=>v[0]>=hz), db=c[k<0?c.length-1:k][1];
    vector('line',{x1:px,x2:px,y1:top,y2:low,stroke:'#d7e6e5','stroke-opacity':.35},probe);
    vector('circle',{cx:px,cy:y(db),r:4,fill:'#83ecc9'},probe);
    const end=px>W/2;
    vector('text',{x:px+(end?-8:8),y:top+12,'text-anchor':end?'end':'start','class':'reading'},probe,
      hzText(hz)+'  '+dbText(db));
  };
}
function drawResponse(profile,prior,ideal) {
  plotEQ(el('eqPlot'),profile,{prior,ideal,rate:+el('eqRate').value,move(i,hz,db){
    bandList.children[i]?.move(hz,db);
  }});
}

const demoEQ='Preamp: -4 dB\nFilter 1: ON LS Fc 105 Hz Gain 3.5 dB Q 0.7\nFilter 2: ON PK Fc 400 Hz Gain -1.5 dB Q 1\nFilter 3: ON PK Fc 2300 Hz Gain 2.5 dB Q 1.25\nFilter 4: ON PK Fc 5500 Hz Gain -3 dB Q 2.1\nFilter 5: ON HS Fc 9500 Hz Gain 1 dB Q 0.8';
// Text of the equalizer above, in AutoEQ format. Empty while it is invalid.
let draftText='', eqEdited=false, eqLoaded=null, eqChosen=null; // eqChosen: slot picked under Save to
let importSerial=0, preview=null, idealCurve=null;
function previewResponse() {
  const slot=el('eqSlot').value;
  const record=ticket && current?.profiles[slot];
  const display=preview;
  const saved=preview && record?.profile, prior=saved?.bands.length?saved:null;
  if(display){
    drawResponse(display,prior,idealCurve);
    el('eqLegend').replaceChildren(node('span','Equalizer'),
      ...(prior?[node('span',slot)]:[]),...(idealCurve?[node('span','Before fit','targetTrace')]:[]),
      node('small','Preamp not drawn'));
  } else {
    el('eqPlot').replaceChildren(node('span','Waiting for valid filters','eqWaiting'));
    el('eqLegend').replaceChildren(node('small','20 Hz – 20 kHz'));
  }
  el('eqExport').disabled=!preview;
  el('eqApply').disabled=!(record && preview && connection);
  el('setSave').disabled=!preview?.bands.length;
  el('setStatus').textContent=preview?.bands.length?
    'Measured effects run at 44.1, 48, 88.2 and 96 kHz. Higher rates bypass them.':
    'Add at least one band above.';
  el('eqTarget').textContent=!connection?'Connect your DAC to save this EQ to a profile.':!ticket?'This DAC does not accept changes.':
    !record?'Choose a profile to save to.':
    (current.settings.selected===Number(slot.slice(-1))?'Selected slot. ':'')+
    (current.settings.bypass?'Bypass is on. ':'')+'Saving replaces only the EQ in '+slot+(savesSettings(current)?'':', until power off')+'. The graph leaves out speaker effects and EQ strength.';
}
el('setSave').onclick=async()=>{
  const profile=preview, start=el('setStart').value, match=el('setMatch').checked;
  if(!profile || busy) return;
  el('setSave').disabled=true;
  try{
    el('setStatus').textContent=match?'Measuring all three profiles locally…':'Preparing backup…';
    const text=await listeningSet(profile,start,match);
    if(preview!==profile || start!==el('setStart').value || match!==el('setMatch').checked) return;
    const banks=JSON.parse(text).user_slots;
    const trims=userSlots.map(k=>k+' '+(-banks[k].renderer[3]/10)+' dB').join(' · ');
    downloadProfiles(text,'timbre-listening-set.json');
    el('setStatus').textContent=trims+'. Backup prepared. Use Compare or restore to load it into the DAC.';
  }catch(e){el('setStatus').textContent=e.message;}
  finally{el('setSave').disabled=!preview?.bands.length;}
};
el('setStart').onchange=el('setMatch').onchange=()=>{el('setStatus').textContent='Download a new backup to include these choices.';};
function updateDestinations(){
  el('options').hidden=!ticket;
  el('eqRename').value='';
  el('eqActivate').checked=false;
  el('options').open=false;
  const field=el('eqSlot');
  field.replaceChildren(new Option('Choose a slot',''));
  field.disabled=!ticket;
  const source=el('eqFrom');
  source.replaceChildren();
  el('eqSource').hidden=!ticket;
  if(ticket) for(const name of ['USER1','USER2','USER3']){
    const p=current.profiles[name];
    const label=name+(p.name===name?'':' · '+p.name);
    field.add(new Option(label,name));
    source.add(new Option(label,name));
  }
  if(ticket) {
    source.value=eqLoaded || selected || 'USER1';
    field.value=eqEdited && eqChosen || source.value;
  }
  previewResponse();
}
function showImport(message=''){
  idealCurve=null;
  const status=el('eqStatus');
  preview=null;
  status.className='';
  const text=draftText;
  try {
    if(message) throw Error(message);
    if(text.trim()){
      const profile=parseAutoEQ(text);
      validateEQ(encodeEQ(new Uint8Array(102),profile));
      preview=profile;
      const count=profile.bands.length;
      status.textContent=count+' active band'+(count===1?'':'s')+' · '+profile.preamp_db+' dB preamp with headroom correction';
    } else status.textContent='Add a band, load a profile or import AutoEQ.';
  }catch(e){status.className='error';status.textContent=e.message;}
  previewResponse();
}
for(const rate of [44100,48000,88200,96000,176400,192000,352800,384000])
  el('eqRate').add(new Option(rate/1000+' kHz',rate));
el('eqRate').value='48000';
el('eqRate').onchange=previewResponse;
el('eqSlot').onchange=()=>{eqChosen=el('eqSlot').value;previewResponse();};
function populateEQ(text,error=''){
  draftText=text;
  showImport(error);
}
// Every edit passes through the same parser as imported AutoEQ text.
const bandList=el('eqBands');
function changedBand(){
  eqEdited=true;
  const rows=[...bandList.children];
  el('eqAdd').disabled=rows.length>=10;
  el('eqCount').textContent=rows.length+' / 10 bands';
  let text;
  try {
    text=autoEQText({eq:true,preamp_db:el('eqGain').valueAsNumber,bands:rows.map((row,i)=>{
      row.number.textContent=String(i+1).padStart(2,'0');
      row.setAttribute('aria-label','Band '+(i+1));
      return row.read();
    })});
  } catch(e){
    const invalid=el('eqDesigner').querySelector(':invalid');
    const range=invalid?'Enter a value from '+invalid.min+' to '+invalid.max+' in steps of '+invalid.step+'.':e.message;
    populateEQ('',range);
    return;
  }
  populateEQ(text);
}
function insertBand(b){
  const line=node('div',null,'tuneBand');
  line.setAttribute('role','group');
  line.number=node('b');
  line.append(line.number);
  function field(name,value,min,max,step){
    const label=node('label',name), entry=node(step?'input':'select');
    if(step) Object.assign(entry,{type:'number',min,max,step,required:true});
    else for(const [type,title] of [['PK','Peak'],['LSC','Low shelf'],['HSC','High shelf']])
      entry.add(new Option(title,type));
    entry.value=value;
    label.append(entry);
    line.append(label);
    entry.oninput=changedBand;
    return entry;
  }
  const kind=field('Filter',b.kind), hz=field('Hz',b.hz,20,20000,1);
  const gain=field('dB',b.db,-18,18,.01), q=field('Q',b.q,.1,20,.001);
  const remove=node('button','×'), slider=node('input');
  remove.setAttribute('aria-label','Remove band');
  remove.title='Remove band';
  remove.onclick=()=>{
    const next=line.nextElementSibling || line.previousElementSibling;
    line.remove();
    changedBand();
    (next?.querySelector('select') || el('eqAdd')).focus();
  };
  Object.assign(slider,{type:'range',min:-18,max:18,step:.01,value:b.db});
  slider.setAttribute('aria-label','Gain in dB');
  slider.oninput=()=>{gain.value=slider.value;changedBand();};
  gain.oninput=()=>{slider.value=gain.value;changedBand();};
  line.read=()=>({kind:kind.value,hz:hz.valueAsNumber,db:gain.valueAsNumber,q:q.valueAsNumber});
  // Drag on the graph.
  line.move=(f,db)=>{hz.value=f;gain.value=slider.value=db;changedBand();};
  line.append(remove,slider);
  bandList.append(line);
  return hz;
}
const flatBand=()=>({kind:'PK',hz:1000,db:0,q:1});
function designEQ({preamp_db=0,bands=[]}={}){
  el('eqGain').value=preamp_db;
  bandList.replaceChildren();
  for(const b of bands.length?bands:[flatBand()]) insertBand(b);
  changedBand();
}
el('eqGain').oninput=changedBand;
el('eqAdd').onclick=()=>{
  if(bandList.childElementCount>=10) return;
  const hz=insertBand(flatBand());
  changedBand();
  hz.focus();
  hz.select();
};
el('eqFlat').onclick=()=>{
  if(!eqEdited || window.confirm('Replace the EQ you are editing with a flat one?')) designEQ();
};
// Replace the equalizer with a copy of one profile's EQ.
function loadEQ(slot){
  const source=current?.profiles[slot];
  if(!ticket || !source?.profile) return;
  if(eqEdited && !window.confirm('Replace the EQ you are editing with '+slot+'?')) return;
  if(!source.profile.eq && source.profile.bands.length){
    bandList.replaceChildren();
    el('eqAdd').disabled=false;
    el('eqCount').textContent='0 / 10 bands';
    populateEQ('','EQ is off in '+slot+'. Turn it on in the profile settings to load it.');
  } else designEQ(source.profile);
  eqEdited=false;
  eqChosen=null;
  eqLoaded=slot;
  el('eqFrom').value=el('eqSlot').value=slot;
  previewResponse();
}
el('eqLoad').onclick=()=>loadEQ(el('eqFrom').value);
el('eqExport').onclick=()=>{
  if(!preview) return;
  const link=node('a');
  link.download='Timbre-AutoEQ.txt';
  link.href=URL.createObjectURL(new Blob([autoEQText(preview)],{type:'text/plain'}));
  link.click();
  setTimeout(()=>URL.revokeObjectURL(link.href),1000);
};
// Import pop-up. Nothing changes in the equalizer until Use these filters.
let importIdeal=null;
function setImport(text,error='',ideal=null){
  ++importSerial;
  el('eqText').value=text;
  importIdeal=ideal;
  const status=el('eqImportStatus');
  status.className='';
  el('eqUse').disabled=true;
  try {
    if(error) throw Error(error);
    if(!text.trim()) return void(status.textContent='');
    const {bands,preamp_db}=parseAutoEQ(text);
    status.textContent=bands.length+' filter'+(bands.length===1?'':'s')+' · '+preamp_db+' dB preamp with headroom correction';
    el('eqUse').disabled=false;
  } catch(e){status.className='error';status.textContent=e.message;}
}
el('eqText').oninput=()=>setImport(el('eqText').value);
el('eqImportOpen').onclick=()=>el('eqImport').showModal();
el('eqCancel').onclick=()=>el('eqImport').close();
el('eqUse').onclick=()=>{
  if(el('eqUse').disabled) return;
  if(eqEdited && !window.confirm('Replace the EQ you are editing with the imported filters?')) return;
  designEQ(autoEQDraft(el('eqText').value));
  idealCurve=importIdeal;
  previewResponse();
  el('eqImport').close();
};
for(const id of ['targetSource','targetGoal','targetFit']) el(id).onchange=()=>{
  ++importSerial;
  el('targetStatus').textContent='Press Combine to include these choices.';
};
el('targetPreview').onclick=async()=>{
  const serial=++importSerial, status=el('targetStatus');
  const files=[el('targetSource').files?.[0],el('targetGoal').files?.[0]];
  const fit=el('targetFit').checked;
  try {
    if(files.some(f=>!f || !f.size || f.size>65536)) throw Error('Choose two AutoEQ files up to 64 KiB each.');
    status.textContent='Comparing corrections…';
    const [a,b]=await Promise.all(files.map(f=>f.text()));
    if(serial!==importSerial) return;
    const result=headphoneTarget(a,b,fit);
    setImport(autoEQText(result.profile),'',result.ideal);
    status.textContent=(result.required>10?'Fit from '+result.required+' bands':'Combined correction')+
      ' · Modeled error at 48 kHz excluding preamp · '+result.rms.toFixed(2)+' dB RMS · '+
      result.peak.toFixed(2)+' dB peak'+(result.peak>0.005?' at '+Math.round(result.peakHz)+' Hz':'')+'.';
  } catch(e) {if(serial===importSerial) status.textContent=e.message;}
};
el('eqExample').onclick=()=>setImport(demoEQ);
el('eqClear').onclick=()=>{setImport('');el('targetStatus').textContent='';};
el('eqFile').onchange=async event=>{
  const file=event.target.files[0];
  event.target.value='';
  if(!file) return;
  setImport('');
  const serial=importSerial;
  try {
    if(file.size>65536) throw Error('Select a text file no larger than 64 KiB.');
    const text=await file.text();
    if(serial===importSerial) setImport(text);
  }catch(e){if(serial===importSerial) setImport('',e.message);}
};
el('eqApply').onclick=async()=>{
  const slot=el('eqSlot').value;
  if(!ticket || !connection || busy || !slot || !preview) return;
  const user=current.profiles[slot];
  const name=el('eqRename'), label=name.value.trim().toUpperCase(), extra=[];
  name.setCustomValidity(!name.value || (label && /^[ -~]{1,8}$/.test(name.value))?'':'Use up to eight printable ASCII characters.');
  if(!name.validity.valid) el('options').open=true;
  if(!name.reportValidity()) return;
  if(label) extra.push(['name',label]);
  if(el('eqActivate').checked) extra.push(['select',null]);
  if(!allowDraftReset('Save EQ')) return;
  const draft=draftText;
  let cost='';
  try { if(connection.sound) cost=soundCost([['autoeq',slot,draft],...extra.map(([c,v])=>[c,slot,v])]); }
  catch(e) { el('eqTarget').textContent=e.message;return; }
  if(window.confirm('Replace the EQ in '+slot+' ('+user.name+') with '+preview.bands.length+
      ' filters at '+preview.preamp_db+' dB preamp'+(label?', rename to '+label:'')+
      (el('eqActivate').checked?', switch to it and turn EQ on':'')+'? Lower playback volume first. '+changesLast(current)+cost))
  {
    // A verified save shows new readings and reloads the stored EQ. After a
    // failure the edits stay in the equalizer.
    const before=current;
    eqEdited=false;
    await submitEdit('autoeq',slot,draft,extra);
    if(!current || current===before) eqEdited=true;
    else {
      loadEQ(slot);
      el('eqTarget').textContent=connection?.sound?
        'Sent to '+slot+' by sound. If nothing changed, send it again. '+changesLast(current):
        'Saved to '+slot+' and checked. '+changesLast(current);
    }
  }
};
for(const n of document.querySelectorAll('[data-help]')) addHelp(n,n.dataset.help);
el('helpClose').onclick=()=>el('help').close();
el('help').onclick=e=>{if(e.target===el('help')) el('help').close();};
designEQ();
eqEdited=false;
updateDestinations();

function openPanel(id){
  const panel=el(id);
  if(!panel) return;
  if(panel.tagName==='DETAILS'){
    const pane=panel.closest('[role=tabpanel]');
    if(pane){
      if(pane.hidden) el(pane.getAttribute('aria-labelledby')).click();
      for(const other of pane.querySelectorAll('details')) other.open=false;
    }
    panel.open=true;
  }
  panel.scrollIntoView({block:'start'});
  panel.querySelector('summary,button')?.focus({preventScroll:true});
}
el('quickEQ').onclick=()=>openPanel('autoeq');
el('quickProfiles').onclick=()=>openPanel('banks');
el('quickSpatial').onclick=()=>{if(el('paneBasic')?.hidden) el('tabBasic').click();openPanel(el('soundstage')?'soundstage':'banks');};
el('quickVolume').onclick=()=>openPanel('output');
// Meters, converter readings and diagnostics help with faults, not listening.
el('techToggle').onclick=()=>{
  const on=document.body.classList.toggle('showTech');
  el('techToggle').setAttribute('aria-pressed',on);
  el('techToggle').textContent=on?'Hide technical details':'Show technical details';
  if(!on && monitorTimer) stopWatching();
};
// The browser asks once more unless the link has already asked.
let leaving=false;
window.addEventListener('beforeunload',e=>{
  if(!leaving && (eqEdited || editorChanged())) e.preventDefault();
});
el('flashLink').onclick=()=>{
  leaving=!busy && allowDraftReset('Open the firmware page') &&
    (!eqEdited || window.confirm('Leave this page and discard the EQ you are editing?'));
  if(leaving) setTimeout(()=>{leaving=false;},1000);
  return leaving;
};
el('quickMeters').onclick=()=>openPanel('monitor');
function support(h) {
  const panel=el('limits');
  panel.replaceChildren(node('p','Availability depends on the connected firmware.'));
  for(const [title,reason] of [
    ['Gain range',h.range_mask===3?'Low or high':h.range_mask===1?'Low only':
      current?'No range report from this build':'Connect to check support'],
    ['Microphone',h.microphone?'Permission controls available':'No capture control on this build'],
    ['USB serial',h.usb_serial===undefined ? (current?'Unavailable on this build':'Connect to check') :
      h.usb_serial || 'None configured'],
    ['Stack usage','Check while idle in Diagnostics on supported firmware'],
    ['EQ presets',Number.isInteger(h.genre)?'Seven temporary curves and three USER slots':'Three USER slots and bypass'],
    ['Level matching','Local WAV or built-in reference with EQ and soundstage.']
  ]) panel.append(row(title,reason));
  if(h.filter==null) panel.append(row('DAC filters',current?'Unsupported by this firmware':'Connect to check support'));
}
support({});

function renderPlayback(h,settings){
  const chosen=ticket?'USER'+settings.selected:null;
  const active=h.active_slot?'USER'+h.active_slot:null;
  const dsp=h.live_dsp;
  const switching=h.pending || dsp?.pending || dsp?.eq_transition || dsp?.spatial_transition;
  const state=active?active+(switching?' switching':' active')+' · Rev '+h.active_revision:'Idle';
  el('runtime').replaceChildren(
    node('span',chosen?chosen+' selected'+(settings.bypass?' · EQ bypass':''):'Read only'),
    node('span',state),node('span',!ticket?'':savesSettings(current)?'Edits are saved when idle':'Edits last until power off'));
  el('active').textContent=active || !chosen?state:chosen+' selected for next playback';
}
function renderTiming(panel,h,stream,previous) {
  if(!stream) return;
  const ep=stream.ep7, w=stream.workload, cpu=stream.cpu;
  const label=!h.running?'Previous stream':ep?.dma_rate && ep.dma_rate!==h.rate?'Rate transition':'Latest stream';
  if(!ep && !w && !cpu && !stream.passes) return;
  panel.append(row('Audio timing',label+(ep?.dma_rate?' · '+ep.dma_rate/1000+' kHz':'')));
  if(stream.first_shortage){
    const f=stream.first_shortage;
    panel.append(row('First shortage','Packet '+f.packet+' · '+f.pcm_age_us+' µs since PCM'),
      row('DMA lead',f.ahead_blocks*6+' frames · '+f.queued_frames+' queued'),
      row('After shortage',f.later_pcm_observed?'More PCM received':
        h.running===false && h.rate===0 && f.packet && f.packet===f.packets_now && f.packet===ep?.packets
          ?'Stream stopped · shortage after final USB packet':'No later PCM observed yet'));
  }
  if(w) renderWorkload(panel,w);
  if(cpu) {
    panel.append(row('Peak pass · last window',cpu.peak_pass_us.toFixed(2)+' µs'));
  }
  renderBudget(panel,cpu,w);
  const history=stream.passes;
  if(history){
    for(const [name,group] of [['Without control',history.ordinary],['With control',history.control]]){
      panel.append(row(name+' · stream peak',group.count?
        group.peak_us.toFixed(2)+' µs · '+group.at_limit.toLocaleString()+' of '+
        group.count.toLocaleString()+' ≥ '+history.interval_us+' µs':'No passes'));
    }
    if(history.ordinary.at_limit || history.control.at_limit)
      panel.append(node('p','At least one playback pass reached the USB interval. Check endpoint flags before attributing a packet loss.','warn'));
  }
  if(!ep) return;
  const delta=endpointDelta(previous,stream);
  panel.append(row('USB overrun / data flags',ep.overrun_flags+' / '+ep.data_error_flags),
    row('USB gaps ≥200 µs',ep.gaps_200us));
  if(cpu?.usb_interval_us===1000)
    panel.append(node('small','Class 1 packets arrive every 1 ms. Normal spacing counts toward the 200 µs total.'));
  if(delta) panel.append(row('Since last poll',delta.packets+' packets · '+
    (delta.overrun_flags+delta.data_error_flags)+' flags'+
    (cpu?.usb_interval_us===1000?'':' · '+delta.gaps_200us+' gaps')));
  if(ep.overrun_flags || ep.data_error_flags)
    panel.append(node('p','USB errors recorded in this stream. These flags are separate from queue overruns and do not count lost samples.','warn'));
}
function renderWorkload(panel,w) {
  const full=Number.isFinite(w.packet_ring_cycles_per_frame);
  const kind=w.frames===w.ten_frames?'10-band EQ':w.frames===w.plain_frames?'Plain PCM':'Mixed / other';
  const cost=full?w.packet_ring_pct:w.combined_pct;
  const cycles=full?w.packet_ring_cycles_per_frame:w.combined_cycles_per_frame;
  const parts=[['Packet','packet'],['DSP','dsp'],['Render overhead','render_overhead'],['Ring','ring_other']];
  const card=node('figure',null,'audioCost');
  const caption=node('figcaption');
  caption.append(node('strong',kind),node('b',cost.toFixed(1)+'%'));
  const bar=node('span',null,'costBar');
  bar.setAttribute('aria-hidden','true');
  const labels=node('ul');
  for(const [name,key] of parts){
    const pct=w[key+'_pct'];
    if(!Number.isFinite(pct)) continue;
    const segment=node('span',null,key);
    segment.style.width=pct+'%';
    bar.append(segment);
    const item=node('li',null,key);
    item.append(node('span',name),node('b',pct.toFixed(1)+'%'));
    labels.append(item);
  }
  card.append(caption,bar,labels);
  if(Number.isFinite(cycles)) card.append(node('small',cycles.toFixed(1)+' cycles per stereo frame · '+
    (full?'USB packet and full ring service':'Excludes render overhead')));
  card.append(node('small',w.ten_frames.toLocaleString()+' of '+w.frames.toLocaleString()+' frames with 10-band EQ'));
  panel.append(card);
}
function renderBudget(panel,cpu,w) {
  if(Number.isFinite(w?.combined_cycles_per_frame)) {
    const breakdown=[w.packet_cycles_per_frame,w.dsp_cycles_per_frame,w.ring_other_cycles_per_frame];
    panel.append(row('Packet / DSP / ring cycles',breakdown.map(v=>v.toFixed(1)).join(' / ')));
    if(Number.isFinite(w.render_overhead_cycles_per_frame))
      panel.append(row('Render overhead cycles',w.render_overhead_cycles_per_frame.toFixed(1)));
  }
  if(!Number.isFinite(cpu?.peak_margin_us)) return;
  const margin=cpu.peak_margin_us, interval=cpu.usb_interval_us+' µs';
  const difference=Math.abs(margin)<0.01 && margin!==0?'<0.01':Math.abs(margin).toFixed(2);
  panel.append(row('Last window vs '+interval,margin===0?'At limit':
    difference+' µs '+(margin<0?'over':'remaining')));
  if(margin<=0) panel.append(node('p','A pass used the full USB interval or longer. Check endpoint flags and gaps for signs of lost data.','warn'));
}
function renderMeters(h,stream,previous){
  const panel=el('levels');
  panel.replaceChildren();
  if(!h.peaks_dbfs){panel.append(node('p','Peak meters unavailable'));return;}
  for(const [i,db] of h.peaks_dbfs.entries()){
    const line=node('div',null,'meter'), label=i?'Right':'Left';
    const bar=node('meter');
    Object.assign(bar,{min:-60,max:0,value:db??-60});
    bar.setAttribute('aria-label',label+' peak in dBFS');
    line.append(node('span',label),bar,node('small',db==null?'−∞ dBFS':db.toFixed(1)+' dBFS'));
    panel.append(line);
  }
  panel.append(row('Headroom',h.headroom_db==null?'—':h.headroom_db.toFixed(1)+' dB'),
    row('Active preamp',h.active_slot?h.effective_preamp_db+' dB':'—'),
    row('EQ',!h.active_slot?'Idle':h.eq_bypassed?'Bypassed at this rate':h.live_dsp?
      h.live_dsp.bands+' loaded '+(h.live_dsp.bands===1?'band':'bands'):h.genre?genreNames[h.genre]:'See active profile'),
    row('Clips / underruns',h.clipped+' / '+h.underruns),
    row('Crossfades',h.crossfades));
  if(h.live_dsp){
    const d=h.live_dsp;
    const processing=d.measured==='off'?'Measured effects bypassed at this rate':
      d.measured?friendly(rendererNames.indexOf(d.measured)):
      [d.scene?'Scene':'',d.crossfeed?'Crossfeed':''].filter(Boolean).join(' + ') || 'No scene or crossfeed';
    panel.append(row('Spatial processing',processing));
    const changes=[d.pending?'Profile queued':'',d.eq_transition?'EQ fade':'',
      d.spatial_transition?'Spatial fade':'',d.gain_ramp?'Volume ramp':''].filter(Boolean);
    if(changes.length) panel.append(row('Changing',changes.join(' · ')));
  }
  const keys=h.buttons;
  if(keys){
    const last=keys.gesture?'USER'+keys.slot+' · '+keys.gesture:'None yet';
    const delivery=keys.inflight?(keys.neutral?'Release':'Press')+(keys.late?' delayed':' pending'):
      keys.neutral?'Release queued':keys.extended?'Checking gesture':'Idle';
    panel.append(row('Button contacts',keys.ready?keys.contacts:'Disabled'),
      row('Last gesture',last),row('Media report',delivery),
      row('Missed or unconfirmed reports',keys.lost_keys),
      row('Invalid scans',keys.invalid+' of '+keys.scans));
  }
  renderTiming(panel,h,stream,previous);
  if(h.converter_status){
    const label=value=>({adaptive:'Class H',fixed:'Class AB',low:'Low',high:'High',true:'On',false:'Off'}[value]??value);
    for(const [key,title] of [['filter','DAC filter'],['supply','Supply'],['gain','Output range'],['dre','DRE']]){
      const {requested,active,state,commanded}=h.converter_status[key];
      if(state==='unavailable') continue;
      const parts=[];
      if(active!=null) parts.push(label(active)+' active');
      if(commanded!=null) parts.push(label(commanded)+' commanded · Effect unverified');
      if(state!=='commanded' && (state!=='applied' || active==null))
        parts.push(label(requested)+' · '+(state==='pending'?'Next stream':state));
      panel.append(row(title,parts.join(' · ')));
    }
  }
  const r=current?.profiles['USER'+h.active_slot]?.renderer;
  if(h.selected){
    const requested=h.renderer?stageName(h.renderer):modeLabels[h.mode];
    panel.append(row('Selected profile','USER'+h.selected+' · '+requested),
      row('Host volume',h.host_muted?'Muted':-h.host_loss/2+' dB'));
    if(h.renderer) panel.append(row('Soundstage',h.render_status===0?stageName(h.rendering):
      ['Ready','Inactive','Pending','Unsupported rate','Transition','Speakers disabled'][h.render_status]));
    if(h.latency!=null) panel.append(
      row('Renderer delay',h.latency+' frames · '+h.latency_ms.toFixed(3)+' ms'),
      row('Limiter attacks',String(h.limiter_attacks)));
    const saved=current.profiles['USER'+h.selected];
    if(h.selected!==current.settings.selected || h.mode!==saved.listening.mode ||
        rendererNames[h.renderer]!==saved.renderer.selected || h.genre!==current.health.genre || h.bypass!==!!current.settings.bypass)
      panel.append(node('p','Device settings changed. Refresh to reload the editor.','warn'));
  } else if(r)panel.append(row('Renderer at refresh',r.rendering+' · '+r.status),row('Limiter attacks at refresh',r.limiter_attacks??'Unavailable'));
  el('sampled').textContent=(h.running?'Reported peaks':'Idle · retained meters')+' · '+new Date().toLocaleTimeString();
}
let monitorTimer;
function stopWatching(){
  clearTimeout(monitorTimer);
  monitorTimer=null;
  el('watch').textContent='Watch meters';
}
el('watch').onclick=async()=>{
  if(monitorTimer) return stopWatching();
  const link=connection;
  if(!link || !ticket || busy) return;
  el('watch').textContent='Stop watching';
  let previous=null;
  const poll=async()=>{
    const mine=monitorTimer;
    if(link!==connection || busy || !ticket) return stopWatching();
    try {
      const h=await link.watchControls(true);
      if(mine===monitorTimer) {
        renderPlayback(h,h);
        renderMeters(h,h.stream,previous);
        previous=h.stream;
        const cells=el('transport').querySelectorAll('b');
        cells[0].textContent=h.rate?h.rate/1000+' kHz':'—';
        cells[1].textContent=h.host_muted?'Muted':-h.host_loss/2+' dB';
      }
    }catch(e){if(mine===monitorTimer) {stopWatching();issue(e.message);}}
    if(mine===monitorTimer) monitorTimer=setTimeout(poll,1000);
  };
  monitorTimer=setTimeout(poll,1);
};
async function bulkEdit(text,matching=false){
  if(!connection || busy || !ticket) return;
  const link=connection, before=current;
  const action=matching?'Apply the estimated trims to the three profiles':text===null?'Reset all three profiles and preferences to defaults':'Restore the reviewed profiles and settings';
  if(!allowDraftReset(action)) return;
  if(!window.confirm(action+'? Pause and mute first. A backup will download. Interrupted restores can leave partial edits. '+changesLast(current))) return;
  lock(true);issue('');
  try {
    const backup=await profileBackup(await stableProfiles(link,before));
    requireOK(link===connection,'Device disconnected.');
    await link.checkIdle(before);
    downloadProfiles(backup,'timbre-before-edit.json');
    el('state').textContent='Verifying settings…';
    const result=await restoreOrReset(link,before,text);
    requireOK(link===connection,'Device disconnected.');
    show(result);
    el('result').textContent='Readback confirmed for all three profiles and supported preferences. '+changesLast(current);
    el('result').scrollIntoView({block:'nearest'});
  }catch(e){
    ticket=false;
    el('editor').hidden=el('restore').hidden=el('defaults').hidden=true;
    updateDestinations();
    issue(link===connection?e.message+' Refresh to inspect any partial changes.':
      'The DAC was disconnected. Some changes may have applied. Reconnect and check the settings.');
    el('notice').scrollIntoView({block:'nearest'});
  }finally{lock(false);}
}
el('restore').onclick=()=>{
  if(soundOps) return soundBulk('Restore the backup',soundOps);
  if(restoreText) bulkEdit(restoreText);
};
el('resetAll').onclick=()=>connection?.sound?soundBulk('Reset all three profiles and preferences to defaults',[['reset','USER1',null]]):bulkEdit(null);

let matchPlan=null, matchGeneration=0;
async function presentMatch(data,pcm=null){
  const generation=++matchGeneration;
  const valid=()=>generation===matchGeneration && current===data && ticket;
  matchPlan=null;
  el('applyMatch').hidden=true;
  try {
    if(data.discovery?.sound && !data.discovery.read) throw Error(readFirst+' Matching needs the settings the DAC is using.');
    if(data.health?.genre) throw Error('Select USER EQ before matching levels.');
    el('estimate').textContent='Analyzing locally…';
    const plan=el('firmwareMatch').checked?await firmwareLevelPlan(data,pcm,valid):dryLevelPlan(data,pcm);
    if(!valid() || !plan) return;
    if(el('firmwareMatch').checked){
      el('estimate').replaceChildren(...userSlots.map((key,i)=>{
        const b=data.profiles[key], old=b[trimOwner(b)].trim_tenths;
        const name=b.name===key?key:key+' · '+b.name;
        return row(name,(-old/10)+' dB'+(old===plan[i]?' · unchanged':' → '+(-plan[i]/10)+' dB'));
      }));
    }else el('estimate').textContent=plan.map((t,i)=>'USER'+(i+1)+' '+(-t/10)+' dB').join(' · ');
    if(plan.every((t,i)=>{const b=data.profiles[userSlots[i]];return t===b[trimOwner(b)].trim_tenths;}))
      el('estimate').append(' Already matched');
    else {
      matchPlan=plan;
      el('applyMatch').hidden=false;
    }
  }catch(e){if(valid()) el('estimate').textContent=e.message;}
}
function resetMatch(){
  ++matchGeneration;
  matchPlan=null;
  el('applyMatch').hidden=true;
  el('matchFile').value='';
  el('matchSource').textContent='Built-in reference · 48 kHz';
  if(current && ticket && el('match').open) return presentMatch(current);
}
el('flatMatch').onclick=resetMatch;
el('match').ontoggle=resetMatch;
el('firmwareMatch').onchange=()=>el('matchFile').onchange();
el('matchFile').onchange=async()=>{
  const field=el('matchFile'), file=field.files[0], before=current;
  if(!file || !before || !ticket) return resetMatch();
  const generation=++matchGeneration;
  const valid=()=>generation===matchGeneration && field.files[0]===file && current===before && ticket;
  matchPlan=null;
  el('applyMatch').hidden=true;
  el('matchSource').textContent=file.name;
  el('estimate').textContent='Analyzing locally…';
  try {
    if(file.size>10*1024*1024) throw Error('Choose a WAV excerpt up to 10 MiB.');
    const bytes=new Uint8Array(await file.arrayBuffer());
    if(!valid()) return;
    const pcm=stereoWav(bytes);
    el('matchSource').textContent+=' · '+(pcm.length/192000).toFixed(2)+' s';
    await presentMatch(before,pcm);
  }catch(e){if(valid()) el('estimate').textContent=e.message;}
};
el('applyMatch').onclick=async()=>{
  const before=current;
  if(!ticket || busy || !before) return;
  try {
    const plan=matchPlan;
    if(!plan) return;
    if(connection.sound) return await soundBulk('Apply the estimated trims to the three profiles',soundTrims(before,withMatchedTrims(before,plan)));
    const text=await profileBackup(withMatchedTrims(before,plan));
    if(before===current && plan===matchPlan) await bulkEdit(text,true);
  }catch(e){issue(e.message);}
};

// Offline profile arrangement has no USB session or live revision dependency.
function setupArrangement(){
  const base=el('baseProfile'), extra=el('extraProfiles'), board=el('arrangeBoard');
  const status=el('arrangeStatus'), save=el('arrangeSave'), start=el('arrangeStart');
  let generation=0, sources=[], rows=[];
  function changed(){
    ++generation;
    save.disabled=false;
    status.textContent='Download a new backup to keep this order.';
  }
  function buildRow(dest){
    const card=node('article'), source=node('select'), label=node('input'), eq=node('input');
    const summary=node('small');
    label.type='text';
    label.maxLength=8;
    eq.type='checkbox';
    const field=(caption,control)=>{
      const group=node('label',caption);
      group.append(control);
      return group;
    };
    const use=node('label');
    use.append(eq,' Use editor EQ');
    card.append(node('strong',dest),field('Source profile',source),summary,field('Profile name',label),use);
    el('arrangeSlots').append(card);
    const pick=()=>{
      const index=Number(source.value);
      return {source:sources[Math.floor(index/3)].snapshot,slot:userSlots[index%3]};
    };
    function describe(){
      const {source,slot}=pick(), bank=source.profiles[slot];
      label.value=bank.name;
      const renderer=bank.renderer.selected;
      summary.textContent=(bank.profile.eq?bank.profile.bands.length+' EQ bands':'EQ off')+
        ' · '+(renderer==='off'?modeLabels[bank.listening.mode]:friendly(rendererNames.indexOf(renderer)));
    }
    source.onchange=()=>{describe();changed();};
    label.oninput=eq.onchange=changed;
    return {source,describe,read:()=>({...pick(),name:label.value,
      eqText:eq.checked ? draftText : undefined})};
  }
  async function loadFiles(reset){
    const serial=++generation;
    const files=Array.from(reset?base.files:extra.files);
    if(reset){
      board.hidden=true;
      sources=[];
      rows=[];
      extra.value='';
      el('arrangeSlots').replaceChildren();
    }
    board.inert=extra.disabled=save.disabled=true;
    status.textContent='Checking backups…';
    try{
      if(!files.length){status.textContent='';return;}
      const checked=[];
      for(const file of files){
        requireOK(file.size<=65536,'Choose a profile backup up to 64 KiB.');
        checked.push({name:file.name,snapshot:await backupSnapshot(await file.text())});
        if(serial!==generation) return;
      }
      if(reset) rows=userSlots.map(buildRow);
      for(const entry of checked){
        const index=sources.push(entry)-1;
        for(const row of rows) userSlots.forEach((slot,i)=>{
          const bank=entry.snapshot.profiles[slot];
          const option=new Option(bank.name+' · '+slot+' · '+(index+1)+' '+entry.name,String(3*index+i));
          if(row!==rows[2] && (bank.listening.mode===4 || bank.renderer.selected==='expansive'))
            option.disabled=true;
          row.source.add(option);
        });
      }
      if(reset){
        const s=sources[0].snapshot.settings;
        start.value=userSlots[s.selected-1];
        el('arrangePrefs').textContent=s.steps+' volume steps · '+(s.local_keys?'Local':'Host')+
          ' volume · '+(s.bypass?'EQ bypass on':'EQ bypass off')+' · '+(s.class_ab?'Class AB':'Class H')+
          ' · '+(s.dre?'DRE on':'DRE off');
        rows.forEach((row,i)=>{row.source.value=String(i);row.describe();});
        board.hidden=false;
      }
      status.textContent=sources.length+' backup'+(sources.length===1?'':'s')+' available. No changes sent to the DAC.';
    }catch(e){if(serial===generation) status.textContent=e.message;}
    finally{
      if(serial===generation){
        board.inert=false;
        extra.disabled=save.disabled=!sources.length;
        extra.value='';
      }
    }
  }
  base.onchange=()=>loadFiles(true);
  extra.onchange=()=>loadFiles(false);
  start.onchange=changed;
  save.onclick=async()=>{
    const serial=++generation, draft=preview;
    save.disabled=true;
    try{
      const choices=rows.map(row=>row.read());
      const useDraft=choices.some(c=>c.eqText!==undefined);
      if(useDraft && !draft) throw Error('Set up the equalizer above first.');
      const text=await arrangeProfiles(sources[0].snapshot,choices,start.value);
      if(serial!==generation) return;
      if(useDraft && preview!==draft) throw Error('The EQ draft changed. Download again.');
      downloadProfiles(text,'timbre-arranged.json');
      status.textContent='Backup ready. Load it under Compare or restore a backup. To start with these profiles, then use Flash firmware and update Timbre.';
    }catch(e){if(serial===generation) status.textContent=e.message;}
    finally{if(serial===generation) save.disabled=false;}
  };
}
setupArrangement();
