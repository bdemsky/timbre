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
// ticket: this DAC accepts changes. busy: something is on its way to it.
let current=null, ticket=false, connection=null, busy=false, restoreText=null, soundOps=null;
const labNames=['',' room 30',' room 60'].flatMap(s=>['KEMAR direct','CIPIC 003','CIPIC 008','CIPIC 021'].map(x=>x+s))
  .concat(['Loudness','Bass','Expand','Mono','Loudness Room','Bass Room','Expand Room','Mono Room','Quiet','Live','Cinema','Personal']);
function friendly(id) {
  if(id>=15 && id<=38) return 'LAB '+String(id-14).padStart(2,'0')+' · '+labNames[id-15];
  const word=rendererNames[id];
  return ({direct15:'Direct ±15°',direct30:'Direct ±30°',direct75:'Direct ±75°',xl:'XL',panorama3d:'Panorama 3D'})[word] ||
    word[0].toUpperCase()+word.slice(1);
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
  const h=d.health, v=d.discovery;
  el('state').textContent=v.sound?(v.read?'Read from the DAC · '+v.read:'By sound · not confirmed by the DAC'):v.simulated?'Simulation':'Connected';
  el('device').textContent=v.simulated?'Timbre simulator':(connection?.device?.productName || 'SNOWSKY MELODY');
  el('version').textContent=v.timbre?'Timbre '+v.timbre:v.sound && !v.read?'':'Older Timbre firmware';
  el('version').title='OMEL '+v.version+' · '+hex(v.capabilities)+(v.uac?' · USB Audio Class '+v.uac:'');
  renderSummary();
  renderPlayback(h,d.settings);
}
function renderSummary() {
  const {health:h,settings:s}=current, cells={'Profile':nameOf(current),
    'Sample rate':h.rate?h.rate/1000+' kHz':'—','Volume':h.host_loss==null?'—':h.host_muted?'Muted':-h.host_loss/2+' dB'};
  el('transport').replaceChildren(...Object.entries(cells).map(([name,value])=>{
    const cell=node('div');
    cell.append(node('label',name),node('b',value));
    if(name==='Profile' && h.changed) cell.append(node('small','changed, not saved'));
    if(name==='Volume' && h.volume_top_db>0 && !h.host_muted && h.host_loss<=2*h.volume_top_db)
      cell.append(node('small','at maximum for this EQ'));
    return cell;
  }));
}
// Everything behind Show technical details.
function renderTech(d) {
  const h=d.health, a=d.diagnostics || {}, v=d.discovery;
  renderMeters({...h,buttons:a.session?.buttons},a.session?.stream);
  support(h);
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
const playing=()=>'USER'+current.settings.selected;
const settled=async()=>{while(busy) await soundWait(20);};
function say(text) { el('result').textContent=text; }

// Changes take effect at once. The newest one of a kind replaces any that
// still waits, and the page shows it as chosen until the DAC confirms.
const queue=new Map();
let sending=null;
const wanted=(key,actual)=>queue.has(key)?queue.get(key).value:sending?.has(key)?sending.get(key).value:actual;
function change(key,value,ops=[[key,'USER1',value]]) {
  if(!connection || !ticket) return;
  connection.prepare?.();
  queue.set(key,{value,ops});
  issue('');
  if(connection.sound) soundButton('');
  sync();
  void pump();
}
const changeProfile=(key,value)=>change(key,value,[[key,playing(),value]]);
async function pump() {
  if(busy || !queue.size) return;
  const link=connection, before=current, jobs=new Map(queue), ops=[...jobs.values()].flatMap(j=>j.ops);
  busy=true;
  sending=jobs;
  queue.clear();
  let next=null;
  try {
    next=link.sound?await sendSound(link,ops):await sendUSB(link,before,ops);
  } catch(e) {
    if(link!==connection) issue('The DAC was disconnected before it confirmed the change. Reconnect to see what it uses.');
    else if(link.sound) {
      el('state').textContent='Not sent';
      issue(e.message);
      soundButton('Send again',()=>{for(const [k,j] of jobs) if(!queue.has(k)) queue.set(k,j);issue('');soundButton('');link.prepare();sync();void pump();});
    } else {
      issue(e.message);
      eqShown=null;
      next=await link.snapshot(before).catch(()=>null);
      if(!next && link===connection) {
        await detach();
        issue('The DAC stopped answering. Reconnect it. '+e.message);
      }
    }
  } finally {
    sending=null;
    busy=false;
  }
  if(link!==connection) return;
  if(next) show(next);
  else sync();
  void pump();
}
async function sendUSB(link,before,ops) {
  let now=await link.snapshot(before);
  if(now.settings.selected!==before.settings.selected && ops.some(([command,slot])=>profileEdits.includes(command) && slot===playing())) {
    say(nameOf(now)+' plays now, chosen on the DAC. Your last change was not used.');
    eqShown=null;
    return now;
  }
  let note='';
  const rise=louder(now,ops), loss=now.health.host_loss;
  if(rise>6 && loss!=null && loss<120 && !ops.some(op=>op[0]==='loss')) {
    const lower=Math.min(120,loss+2*Math.ceil(rise));
    now=await link.edit(now,'loss','USER1',lower);
    note='Volume lowered by '+(lower-loss)/2+' dB first, because this plays louder.';
  }
  for(const [command,slot,value] of ops) now=await link.edit(now,command,slot,value);
  say(note);
  return now;
}
async function sendSound(link,ops) {
  const rise=louder(current,ops);
  if(rise>6 && !window.confirm('This plays about '+Math.round(rise)+' dB louder. Turn the volume down first, then choose OK.')) {
    eqShown=null;
    say('Nothing was sent.');
    return current;
  }
  const next=await link.sendAll(ops,true);
  say('Sent by sound. If you hear no change, send it again.');
  return next;
}
const profileEdits=['renderer','eq','profile','listen','name'];
const nameOf=state=>state.profiles['USER'+state.settings.selected].name;
// The equalizer as the DAC plays it, with the preset on top. Older firmware
// plays the preset instead.
function heard(s,p=s.profiles['USER'+s.settings.selected].profile) {
  const mine=p.bands.filter(b=>b.db), preset=s.settings.bypass || crowded(s,p)?[]:genreBands[s.health.genre || 0];
  const own=p.eq && !s.settings.bypass && (!preset.length || layers(s));
  return {eq:own || !!preset.length,preamp_db:own?p.preamp_db:0,bands:[...(own?mine:[]),...preset]};
}
// Above 192 kHz the DAC has time for ten filters. The user's come first.
const crowded=(s,p)=>s.health.rate>192000 && layers(s) && p.eq && p.bands.filter(b=>b.db).length>7;
const layers=s=>!(s.discovery.features<2) && s.health.changed!=null;
// From 0.3 on the DAC keeps the loudness the same with any EQ and preset.
// Without a version the page has not read the DAC and expects a current one.
function steady(state) {
  const {timbre,sound}=state.discovery, [major,minor]=(timbre || '').split('.').map(Number);
  return timbre?major>0 || minor>=3:!!sound && !(state.discovery.features<2);
}
// How much louder ordinary music plays after a change, in dB. Only trims
// count, and with older firmware the EQ and its preamp. Every soundstage has
// roughly the same loudness.
function louder(state,ops) {
  const level=s=>{
    const r=s.profiles['USER'+s.settings.selected], p=r.profile, trim=r[trimOwner(r)].trim_tenths/10;
    if(steady(state)) return -trim;
    const curve=eqCurves([heard(s)],48000)[0].filter(([hz])=>hz>=60 && hz<=8000);
    return 10*Math.log10(curve.reduce((n,[,db])=>n+10**(db/10),0)/curve.length)-trim;
  };
  const kinds=[...profileEdits,'select','save','genre','bypass'], parts=ops.filter(op=>kinds.includes(op[0]));
  if(!parts.length) return 0;
  const model=new SoundLink();
  model.state=state;
  return level(model.plan(parts).next)-level(state);
}

// One line of buttons for one setting. The colored one is in use.
const controls=[];
function choice(parent,title,options,{key,now,pick=v=>change(key,v),note=()=>'',usb}) {
  const line=node('div',null,'choice'), label=node('span',title), set=node('div',null,'buttons'), small=node('small');
  line.setAttribute('role','group');
  line.setAttribute('aria-label',title);
  if(usb) line.dataset.usb=usb;
  addHelp(label,title);
  const buttons=options.map(([value,text])=>{
    const b=node('button',text);
    b.type='button';
    b.onclick=()=>{if(wanted(key,now())!==value) pick(value);};
    set.append(b);
    return [value,b];
  });
  line.append(label,set,small);
  parent.append(line);
  controls.push(()=>{
    const used=wanted(key,now());
    for(const [value,b] of buttons) b.setAttribute('aria-pressed',String(value===used));
    small.textContent=note();
    small.hidden=!small.textContent;
  });
  return line;
}
// A slider sends when it is let go.
function slider(parent,title,range,{key,now,pick=v=>change(key,v),text,note=()=>'',usb}) {
  const line=node('div',null,'choice'), label=node('span',title), field=node('input'), value=node('output'), small=node('small');
  if(usb) line.dataset.usb=usb;
  addHelp(label,title);
  Object.assign(field,{type:'range',...range});
  field.setAttribute('aria-label',title);
  let held=false;
  field.oninput=()=>{held=true;value.textContent=text(+field.value);};
  field.onchange=()=>{held=false;pick(+field.value);};
  line.append(label,field,value,small);
  parent.append(line);
  controls.push(()=>{
    if(held) return;
    const used=wanted(key,now());
    field.value=used ?? field.min;
    value.textContent=used==null?'Unknown':text(used);
    small.textContent=note();
    small.hidden=!small.textContent;
  });
  return line;
}
function signed(db) { return (db>0?'+':db<0?'−':'')+Math.abs(db)+' dB'; }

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
// What plays now: a position in rendererNames, or the name of an older
// effect that this page does not offer.
function stageNow(record,settings,slot) {
  const id=rendererNames.indexOf(record.renderer?.selected ?? 'off'), l=record.listening;
  if(id===38) return {old:'the older LAB 24 effect'};
  if(id>1 && !settings.speakers) return {id:1,old:'an older switch that turns speaker effects off'};
  if(id>0) return {id};
  if(slot===1 && settings.reference) return {id:settings.reference===1?12:13,old:'an older setting'};
  if(l.mode===1) return {id:1};
  if(l.mode>1) return {old:'the older listening mode '+modeLabels[l.mode]};
  if(record.profile.scene?.enabled) return {old:'a custom scene'};
  if(record.profile.spatial || record.profile.crossfeed || settings.spatial===slot || settings.width!==100 || settings.crossfeed || l.room || l.depth)
    return {old:'older stereo settings'};
  return {id:1,plain:true};
}
const stageOf=state=>stageNow(state.profiles['USER'+state.settings.selected],state.settings,state.settings.selected);
const scaled=id=>id>=5 && id<=14;
function stageText(state,slot) {
  const record=state.profiles['USER'+slot], now=stageNow(record,state.settings,slot), r=record.renderer;
  return now.id?stageName(now.id)+(scaled(now.id) && r.strength && r.strength<100?' '+r.strength+'%':''):now.old;
}
// Choosing a soundstage also clears every older effect that would hide it.
function sendStage(id,{strength=100,trim=0,direct=100,early=100,late=100}={}) {
  const slot=current.settings.selected, name=playing(), record=current.profiles[name], s=current.settings;
  const now=stageNow(record,s,slot), l=record.listening, p=record.profile, ops=[];
  if(p.scene?.enabled || p.spatial || p.crossfeed) ops.push(['profile',name,{...p,spatial:false,crossfeed:0,scene:null}]);
  if(l.mode || l.strength || l.trim_tenths || l.depth || l.room)
    ops.push(['listen',name,{mode:0,strength:0,trim_tenths:0,eq:l.eq,depth:0,room:0}]);
  for(const [key,plain] of [['speakers',1],['width',100],['crossfeed',0],['spatial',0],['reference',0]])
    if(s[key]!==plain) ops.push([key,'USER1',plain]);
  const value=id===1?[1,0,0,0,0,0,0]:[1,id,scaled(id)?strength:100,trim,direct,early,late];
  if(id!==1 || now.id!==1 || !now.plain) ops.push(['renderer',name,value]);
  if(ops.length) change('renderer',value,ops);
}
// The soundstage the page shows: a waiting choice or what plays.
function stageShown() {
  const w=wanted('renderer',null), r=current.profiles[playing()].renderer, now=stageOf(current);
  if(w) return {id:w[1] || 1,strength:w[2] || 100,trim:w[3],direct:w[4],early:w[5],late:w[6]};
  const own=r.selected!=='off';
  return {id:now.id,old:now.old,strength:own && r.strength || 100,trim:own?r.trim_tenths:0,
    direct:own?r.direct:100,early:own?r.early:100,late:own?r.late:100};
}
function buildStage(panel) {
  const heading=node('p',null,'stageNow'), picker=node('div',null,'stages'), about=node('p',null,'stageAbout');
  about.setAttribute('role','status');
  panel.append(heading,picker,about);
  function group(parent,title,choices,text=c=>c[1]) {
    const line=node('div',null,'choice'), set=node('div',null,'buttons');
    line.setAttribute('role','group');
    line.setAttribute('aria-label',title);
    line.append(node('span',title),set);
    for(const c of choices) {
      const b=node('button',text(c));
      b.type='button';
      b.dataset.mode=c[0];
      b.title=c[2];
      // Bring effects to a similar loudness. Strength stays as it was.
      b.onclick=()=>{
        const now=stageShown();
        if(now.id!==c[0] || now.old) sendStage(c[0],{strength:now.strength,trim:c[0]>=15 && c[0]<=38?30:({3:2,4:8})[c[0]] ?? 0});
      };
      set.append(b);
    }
    parent.append(line);
  }
  for(const [title,choices] of stageGroups) group(picker,title,choices);
  const labs=node('details',null,'labs'), title=node('summary','Lab effects · 26 more to try');
  addHelp(title,'Lab effects');
  labs.append(title);
  for(const [name,choices] of labChoices) group(labs,name,choices);
  labs.open=stageOf(current).id>=15;
  picker.append(labs);
  const again=part=>{const {id,...rest}=stageShown();sendStage(id,{...rest,...part});};
  const strength=choice(panel,'Strength',[20,40,60,80,100].map(n=>[n,n+'%']),
    {key:'strength',now:()=>stageShown().strength,pick:n=>again({strength:n})});
  const fine=node('details'), extra=node('div');
  fine.append(node('summary','Fine-tune'),extra);
  panel.append(fine);
  slider(extra,'Level',{min:-12,max:0,step:.1},{key:'level',now:()=>-stageShown().trim/10,text:signed,pick:n=>again({trim:Math.round(-n*10)})});
  const sends=[['direct','Direct sound'],['early','Reflections'],['late','Reverb']].map(([key,name])=>
    slider(extra,name,{min:0,max:100,step:1},{key,now:()=>stageShown()[key],text:n=>n+'%',pick:n=>again({[key]:n})}));
  controls.push(()=>{
    const now=stageShown(), id=now.id;
    for(const b of picker.querySelectorAll('[data-mode]')) {
      b.setAttribute('aria-pressed',String(+b.dataset.mode===id && !now.old));
      if(+b.dataset.mode===14) b.hidden=!saves() && current.settings.selected!==3;
    }
    heading.hidden=!now.old;
    heading.textContent='Now: '+now.old+'. Choosing anything here replaces it.';
    strength.hidden=!!now.old || !scaled(id);
    fine.hidden=!!now.old || !(id>1);
    for(const x of sends) x.hidden=id<5 || (id>=12 && id<=14);
    about.textContent=now.old?'':(stageInfo(id) ?? labInfo(id))[2]+' '+
      (id===1?'':id>=12 && id<=14 || id===39 || id===40?'Works up to 192 kHz.':'Works up to 96 kHz. Above that you hear plain stereo.');
  });
}

// Firmware before 0.2.0 stores every edit in the profile right away.
const saves=()=>connection?.sound?connection.keeps:current?.health.changed!=null;
function buildProfiles(panel) {
  for(const slot of userSlots) {
    const n=+slot.slice(-1), line=node('div',null,'profileRow'), text=node('div'), title=node('strong'), badge=node('span',null,'badge');
    const about=node('small'), rename=node('input'), load=node('button','Load'), save=node('button','Save');
    const field=node('label','Name');
    Object.assign(rename,{type:'text',maxLength:8});
    field.append(rename);
    text.append(node('span',n,'slotNumber'),title,badge,about);
    line.append(text,field,load,save);
    panel.append(line);
    load.dataset.sound='';
    load.onclick=()=>{queue.clear();clearTimeout(eqTimer);eqTimer=null;eqShown=null;change('select',n,[['select',slot,null]]);};
    save.onclick=()=>{flushEQ();change('save',n,[['save',slot,null]]);};
    rename.onchange=()=>{
      const name=rename.value.trim().toUpperCase();
      rename.setCustomValidity(/^[ -~]{1,8}$/.test(name)?'':'Use up to eight plain letters, digits or signs.');
      if(rename.reportValidity() && name!==current.profiles[slot].name) changeProfile('name',name);
    };
    controls.push(()=>{
      const p=current.profiles[slot], on=wanted('select',wanted('save',current.settings.selected))===n;
      const changed=on && current.settings.selected===n && current.health.changed;
      title.textContent=p.name;
      line.classList.toggle('playing',on);
      badge.hidden=!on;
      badge.textContent=changed?'Playing · changed':'Playing';
      about.textContent=stageText(current,n)+' · '+(p.profile.eq && p.profile.bands.length?p.profile.bands.length+' EQ bands':'EQ off');
      field.hidden=!on;
      if(document.activeElement!==rename) rename.value=p.name;
      load.disabled=on && !changed;
      load.setAttribute('aria-label','Load '+p.name);
      load.title=changed?'Go back to the saved version':'';
      save.hidden=!saves();
      save.disabled=on && !changed;
      save.classList.toggle('apply',!!changed);
      save.setAttribute('aria-label','Save what is playing as '+slot);
    });
  }
  controls.push(()=>{el('oldFirmware').hidden=saves();});
}
function buildEQSwitch(panel) {
  choice(panel,'EQ',[[true,'On'],[false,'Off']],{key:'eq',now:eqIsOn,pick:on=>sendEQ(on)});
  if(Number.isInteger(current.health.genre)) choice(panel,'EQ presets',genreNames.map((name,i)=>[i,i?name:'None']),
    {key:'genre',now:()=>current.health.genre,note:()=>!wanted('genre',current.health.genre)?'':layers(current)?crowded(current,current.profiles[playing()].profile)?
      'Not playing. At this sample rate the DAC has no time for a preset on top of more than seven bands.':'Added to the equalizer below. Load turns it off.':
      'This firmware plays the preset instead of the equalizer below.'});
  const note=node('p',null,'note'), full=node('button','Use full strength');
  full.type='button';
  note.append(node('span'),' ',full);
  panel.append(note);
  full.onclick=()=>{const l=current.profiles[playing()].listening;changeProfile('listen',{...l,eq:100});};
  controls.push(()=>{
    const {eq}=current.profiles[playing()].listening;
    note.hidden=eq===100;
    note.firstChild.textContent='An older setting plays this EQ at '+eq+'% strength.';
  });
}
function buildOutput(panel) {
  const h=()=>current.health, s=()=>current.settings;
  // In half dB. With 60 volume steps only whole dB exist.
  slider(panel,'Volume',{min:0,max:120,step:1},{key:'loss',usb:'Use the volume buttons on your device.',
    now:()=>h().host_loss==null || h().host_loss>120?null:120-h().host_loss,text:n=>signed(-(120-n)/2),
    pick:n=>change('loss',n,[['loss','USER1',s().steps===60?2*Math.round((120-n)/2):120-n]]),
    note:()=>h().host_muted?'Muted by your computer. Unmute it there.':''});
  slider(panel,'Balance',{min:-6,max:6,step:.5},{key:'balance',now:()=>(s().balance-12)/2,pick:n=>change('balance',n,[['balance','USER1',n*2]]),
    text:n=>n?(n<0?'Left':'Right')+' −'+Math.abs(n)+' dB':'Centered'});
  if(h().range_mask===3) choice(panel,'Output range',[[0,'Low'],[1,'High']],{key:'gain',now:()=>h().gain,
    note:()=>'The loudness stays the same. High leaves more room to turn it up.'});
  // The converters take some settings only while they start.
  const later=(key,value)=>()=>h()['active_'+key]!=null && h()['active_'+key]!==value()?'Starts with the next playback.':'';
  if(h().filter!=null) choice(panel,'DAC filter',converterFilters.map((x,i)=>[i,x]),{key:'filter',now:()=>h().filter,note:later('filter',()=>h().filter)});
  choice(panel,'Supply',[[0,'Class H'],[1,'Class AB']],{key:'class_ab',now:()=>s().class_ab,note:later('class_ab',()=>s().class_ab)});
  choice(panel,'DRE',[[0,'Off'],[1,'On']],{key:'dre',now:()=>s().dre,
    note:()=>h().commanded_dre!=null && h().commanded_dre!==s().dre?'Starts with the next playback.':''});
}
function buildDevice(panel) {
  const h=()=>current.health, s=()=>current.settings;
  choice(panel,'Playback indicator',[[0,'Off'],[25,'Dim'],[100,'Bright']],{key:'brightness',now:()=>s().brightness});
  choice(panel,'Volume keys',[[0,'Your device'],[1,'The DAC']],{key:'local_keys',now:()=>s().local_keys});
  choice(panel,'Volume steps',[[60,'60'],[120,'120']],{key:'steps',now:()=>s().steps});
  if(h().microphone) {
    const mic=()=>h().microphone;
    const missing=()=>{const m=mic();return !m.available || !m.valid || !m.detected || m.checking || m.exhausted;};
    choice(panel,'Headset microphone',[[true,'On'],[false,'Off']],{key:'mic',now:()=>mic().requested,
      pick:on=>on || connection.sound?change('mic',on):void stopMicrophone(),
      note:()=>mic().refused?'It was turned off over USB. Turn it on there, or unplug the DAC.':mic().checking?'Checking the headset.':
        missing()?'Plug in a headset with a microphone.':''});
    slider(panel,'Microphone gain',{min:-24,max:0,step:1.5},{key:'mic-gain',now:()=>mic().requested_gain_db,text:signed});
  }
  if(!current.discovery.uac) return;
  const usb='Needs USB. Use Chrome or Edge on a computer.';
  let digital=null;
  const out=choice(panel,'Digital output',[[true,'On'],[false,'Off']],{key:'spdif',usb,now:()=>digital,
    pick:on=>changeDigital(on,note,state=>{digital=state;sync();})});
  const note=node('small','Untested. Sends S/PDIF from the 3.5 mm jack through a coaxial adapter. Unplug headphones from that jack first, and stop playback.');
  note.setAttribute('role','status');
  out.append(note);
  const mode=choice(panel,'USB Audio',[[1,'Class 1'],[2,'Class 2']],{key:'uac',usb,now:()=>current.discovery.uac,pick:next=>changeUSBClass(next,classNote)});
  const classNote=node('small','Stop playback first. The DAC reconnects and looks like a new device.');
  classNote.setAttribute('role','status');
  mode.append(classNote);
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
  if(classReturn) return;
  await settled();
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
      sync();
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
let built='';
// Draw once per connection, then only change values, so that nothing moves
// or loses the focus under a finger.
function sync() {
  if(!built || !current) return;
  for(const update of controls) update();
  soundLimits();
  syncEQ();
}
function clearPanels() {
  controls.length=0;
  for(const id of ['slots','eqSwitch','soundstage','outputRows','deviceRows']) el(id).replaceChildren();
}
function show(data) {
  const last=current;
  micNotice(data.health.microphone?.armed?'Microphone in use':'');
  if(last && data.health.underruns>=last.health.underruns &&
     data.diagnostics.elapsed_ms>=last.diagnostics.elapsed_ms)
    data.newUnderruns=data.health.underruns-last.health.underruns;
  document.body.classList.remove('offline');
  current=data;
  ticket=!!(data.discovery.capabilities&16);
  el('access').textContent=ticket?'EDITABLE':'READ ONLY';
  // A read by sound can find other parts than the page assumed.
  const h=data.health, parts=ticket?[!!h.microphone,Number.isInteger(h.genre),h.range_mask].join():'';
  if(built!==parts) {
    clearPanels();
    built=parts;
    if(ticket) {
      buildProfiles(el('slots'));
      buildEQSwitch(el('eqSwitch'));
      buildStage(el('soundstage'));
      buildOutput(el('outputRows'));
      buildDevice(el('deviceRows'));
    }
  }
  render(data);
  renderTech(data);
  resetMatch();
  restoreText=soundOps=null;
  el('restore').hidden=true;
  el('comparison').textContent='Nothing changes until you choose Restore.';
  el('welcome').hidden=true;
  el('summary').hidden=el('techRow').hidden=false;
  el('live').hidden=!ticket;
  if(!ticket) issue('This firmware shows its state but accepts no changes. Update it on the Flash firmware page.');
  sync();
}
let focusBefore=null;
function lock(on) {
  // Inert areas lose the focus. Give it back when they work again.
  if(on) focusBefore=document.activeElement;
  busy=on;
  if(on) stopWatching();
  el('micStop').disabled=el('classCancel').disabled=on;
  el('connect').disabled=el('connectNow').disabled=el('refresh').disabled=on;
  el('live').inert=on;
  if(on) return;
  soundLimits();
  if(focusBefore?.isConnected && [null,document.body].includes(document.activeElement)) focusBefore.focus({preventScroll:true});
  focusBefore=null;
  void pump();
}
async function detach() {
  stopWatching();
  document.body.classList.add('offline');
  const old=connection;
  micNotice('');
  connection=current=null;
  ticket=false;
  built='';
  queue.clear();
  clearTimeout(eqTimer);
  eqTimer=eqShown=null;
  clearPanels();
  resetMatch();
  support({});
  soundLimits();
  say('');
  el('live').hidden=el('refresh').hidden=el('soundNote').hidden=el('techRow').hidden=el('summary').hidden=true;
  el('welcome').hidden=false;
  el('state').textContent='No device connected';
  el('access').textContent='OFFLINE';
  el('connect').textContent='Connect DAC';
  if(old) await old.close().catch(()=>{});
}
// Notice the buttons on the DAC and the volume without being asked.
let missed=0;
setInterval(async()=>{
  const link=connection, before=current;
  if(!link?.glance || !ticket || busy || monitorTimer || document.hidden || plotDragged()) return;
  try {
    const g=await link.glance();
    missed=0;
    if(link!==connection || before!==current || busy) return;
    const h=current.health, s=current.settings, p=current.profiles[playing()];
    if(g.selected!==s.selected || g.changed!==h.changed || g.revision!==p.revision || g.genre!==h.genre || g.bypass!==s.bypass ||
        g.soundstage!==p.renderer.selected) {
      busy=true;
      let next=null;
      try { next=await link.snapshot(current); } finally { busy=false; }
      if(link===connection) show(next);
      return void pump();
    }
    if(g.rate===h.rate && g.host_loss===h.host_loss && g.host_muted===h.host_muted && g.volume_top_db===h.volume_top_db) return;
    Object.assign(h,{rate:g.rate,volume_top_db:g.volume_top_db,host_loss:g.host_loss,host_muted:g.host_muted});
    renderSummary();
    sync();
  } catch(e) {
    if(link===connection && ++missed===5) issue('The DAC stopped answering. Click Refresh, or reconnect it.');
  }
},2000);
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
async function changeDigital(on,note,confirmed){
  const link=connection;
  await settled();
  if(link!==connection) return;
  if(on && !window.confirm('Turn on the untested digital output? Make sure that a coaxial adapter, not headphones, is in the 3.5 mm jack.')) return;
  lock(true);
  try {
    const state=await link.changeSpdif(on);
    confirmed(state.requested);
    note.textContent=state.requested?'On. It starts with the next playback.':'Off.';
  } catch(e) {
    note.textContent=e.message.startsWith('No reply')?'This firmware has no digital output.':e.message;
  } finally {lock(false);}
}
async function changeUSBClass(next,note){
  const link=connection;
  await settled();
  if(link!==connection || classReturn) return;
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
  await settled();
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
    eqShown=null;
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
el('compareFile').onchange=async event=>{
  const file=event.target.files[0], link=connection;
  event.target.value='';
  await settled();
  if(!file || !ticket || link!==connection) return;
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
    if(data.health.genre) changes.push('EQ preset');
    requireOK(link===connection,'Device disconnected.');
    show(data);
    result.textContent=changes.length ? 'Different from the DAC · '+changes.join(', ')+'.' :
      'The DAC already has these profiles and settings.';
    if(link.sound){
      const ops=await soundRestore(text,data);
      if(!data.discovery.read) result.textContent='This page has not read the DAC, so it will send the whole backup.';
      if(ops.length){
        result.textContent+=soundCost(ops);
        soundOps=ops;
        el('restore').hidden=false;
      }
    } else if(changes.length){
      restoreText=text;
      el('restore').hidden=false;
    }
  } catch(e) { result.textContent=e.message; } finally { lock(false); }
};
el('backup').onclick=async()=>{
  await settled();
  if(!ticket || !connection) return;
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
el('refresh').onclick=()=>{if(!busy) return refresh();};
el('connect').onclick=async()=>{
  if(busy) return;
  if(connection) return detach();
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
    if(e.device===connection?.device) {detach();issue('The DAC was disconnected.');}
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
// out. Sound is what the line shows, by default the bands. With move, every band has a point that can be dragged.
function plotEQ(host,profile,{ideal,sound=profile,rate=48000,move,dropped}={}) {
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
      plot.dropped?.();
    };
    svg.addEventListener('pointerup',drop);
    svg.addEventListener('pointercancel',drop);
    svg.addEventListener('pointerleave',()=>plot.probe.replaceChildren());
    new ResizeObserver(()=>{if(svg.isConnected && host.clientWidth && host.clientWidth!==plot.W) plot.redraw();}).observe(host);
  }
  plot.redraw=()=>plotEQ(host,profile,{ideal,sound,rate,move,dropped});
  Object.assign(plot,{move,dropped});
  const {svg,art,points,probe}=plot, on=p=>({...p,eq:true,preamp_db:0});
  const W=host.clientWidth || 640, H=Math.round(Math.min(340,Math.max(230,W*.5)));
  Object.assign(plot,{W,H});
  svg.setAttribute('viewBox','0 0 '+W+' '+H);
  svg.setAttribute('aria-label','EQ shape without preamp, 20 Hz to 20 kHz at '+rate+' Hz');
  const bands=profile.bands, drag=bands[plot.drag], lines=[sound,...(ideal?[ideal]:[])].map(on);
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
    vector('path',{d:path(curves[i]),fill:'none',stroke:'#ffca82','stroke-width':1.75,'stroke-dasharray':'2 4'},art);
  }
  vector('path',{d:path(curves[0]),fill:'none',stroke:'#83ecc9','stroke-width':2.75,'stroke-linejoin':'round',
    'stroke-linecap':'round','stroke-opacity':sound.eq?1:.45},art);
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
const plotDragged=()=>el('eqPlot').plot?.drag!=null;
function drawResponse(profile,ideal,sound) {
  plotEQ(el('eqPlot'),profile,{ideal,sound,rate:current?.health.rate || 48000,dropped:scheduleEQ,
    move(i,hz,db){bandList.children[i]?.move(hz,db);}});
}

const demoEQ='Preamp: -4 dB\nFilter 1: ON LS Fc 105 Hz Gain 3.5 dB Q 0.7\nFilter 2: ON PK Fc 400 Hz Gain -1.5 dB Q 1\nFilter 3: ON PK Fc 2300 Hz Gain 2.5 dB Q 1.25\nFilter 4: ON PK Fc 5500 Hz Gain -3 dB Q 2.1\nFilter 5: ON HS Fc 9500 Hz Gain 1 dB Q 0.8';
// Text of the equalizer on the page, in AutoEQ format. Empty while invalid.
let draftText='', preview=null, idealCurve=null, importSerial=0;
// The EQ of the DAC that the page last drew, and a change about to be sent.
let eqShown=null, eqTimer=null, filling=false;
const eqMark=p=>{
  const bands=p.bands.filter(b=>b.db);
  return backupJSON({bands,preamp_db:p.preamp_db});
};
const eqIsOn=()=>{const p=current.profiles[playing()].profile;return p.eq && !current.settings.bypass;};
// The equalizer on the page as the DAC should play it.
function sendEQ(on=true) {
  clearTimeout(eqTimer);
  eqTimer=null;
  if(!preview || !current) return;
  const {profile}=current.profiles[playing()], ops=[];
  if(current.health.genre && !layers(current)) ops.push(['genre','USER1',0]);
  if(on && current.settings.bypass) ops.push(['bypass','USER1',false]);
  if(profile.eq!==on || eqMark(profile)!==eqMark(preview))
    ops.push(['eq',playing(),{eq:on,preamp_db:preview.preamp_db,bands:preview.bands.filter(b=>b.db)}]);
  if(ops.length) change('eq',on,ops);
}
// Wait until a value stops moving. A dragged point waits for its release.
function scheduleEQ() {
  if(filling || !ticket) return;
  clearTimeout(eqTimer);
  eqTimer=null;
  if(plotDragged() || !preview || eqMark(preview)===eqShown && eqIsOn()) return;
  connection.prepare?.();
  eqTimer=setTimeout(()=>sendEQ(),connection.sound?1000:300);
}
function flushEQ() { if(eqTimer) sendEQ(); }
// Bring the page to the EQ of the DAC, unless it is being changed here.
function syncEQ() {
  if(eqTimer || queue.has('eq') || sending?.has('eq') || plotDragged()) return;
  const {profile}=current.profiles[playing()], mark=eqMark(profile);
  if(mark!==eqShown && !(preview && eqMark(preview)===mark)) {
    idealCurve=null;
    filling=true;
    try { designEQ(profile); } finally { filling=false; }
  }
  eqShown=mark;
  el('eqDesigner').classList.toggle('unused',!eqIsOn() || !!current.health.genre && !layers(current));
  previewResponse();
}
function previewResponse() {
  if(preview){
    const sound=current?heard(current,{...preview,eq:eqIsOn()}):{...preview,eq:true};
    drawResponse(preview,idealCurve,sound.eq?sound:{...preview,eq:false});
    el('eqLegend').replaceChildren(node('span',current?.health.genre?'Equalizer with '+genreNames[current.health.genre]:'Equalizer'),...(idealCurve?[node('span','Before fit','targetTrace')]:[]),
      node('small','Preamp not drawn'));
  } else {
    el('eqPlot').replaceChildren(node('span','Waiting for valid filters','eqWaiting'));
    el('eqLegend').replaceChildren(node('small','20 Hz – 20 kHz'));
  }
  el('eqExport').disabled=!preview;
  el('setSave').disabled=!preview?.bands.length;
  el('setStatus').textContent=preview?.bands.length?'':'Add at least one EQ band above first.';
}
el('setSave').onclick=async()=>{
  const profile=preview, start=el('setStart').value, match=el('setMatch').checked;
  if(!profile || busy) return;
  el('setSave').disabled=true;
  try{
    el('setStatus').textContent=match?'Measuring all three profiles…':'Preparing backup…';
    const text=await listeningSet(profile,start,match);
    if(preview!==profile || start!==el('setStart').value || match!==el('setMatch').checked) return;
    const banks=JSON.parse(text).user_slots;
    const trims=userSlots.map(k=>k+' '+(-banks[k].renderer[3]/10)+' dB').join(' · ');
    downloadProfiles(text,'timbre-listening-set.json');
    el('setStatus').textContent=trims+'. Open the file under Compare or restore a backup to use it.';
  }catch(e){el('setStatus').textContent=e.message;}
  finally{el('setSave').disabled=!preview?.bands.length;}
};
el('setStart').onchange=el('setMatch').onchange=()=>{el('setStatus').textContent='';};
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
      status.textContent=count+' band'+(count===1?'':'s')+(!current || steady(current)?'':' · '+profile.preamp_db+' dB preamp in use');
    } else status.textContent='Add a band or import AutoEQ.';
  }catch(e){status.className='error';status.textContent=e.message;}
  previewResponse();
}
function populateEQ(text,error=''){
  draftText=text;
  showImport(error);
}
// Every edit passes through the same parser as imported AutoEQ text. Only
// firmware before 0.3 uses the preamp. The parser lowers it to fit the bands.
let preampAsked=0;
const bandList=el('eqBands');
function changedBand(){
  const rows=[...bandList.children];
  el('eqAdd').disabled=rows.length>=10;
  el('eqCount').textContent=rows.length+' / 10 bands';
  let text;
  try {
    text=autoEQText({eq:true,preamp_db:preampAsked,bands:rows.map((row,i)=>{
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
  scheduleEQ();
}
function insertBand(b){
  const line=node('div',null,'tuneBand');
  line.setAttribute('role','group');
  const head=node('div',null,'bandHead');
  line.number=node('b');
  line.append(head);
  // What the band changes: around its frequency, everything below or above.
  let kind=b.kind;
  const kinds=node('div',null,'buttons');
  kinds.setAttribute('role','group');
  kinds.setAttribute('aria-label','Filter type');
  const types=[['PK','Peak'],['LSC','Low'],['HSC','High']].map(([type,title])=>{
    const button=node('button',title);
    button.type='button';
    button.title=type==='PK'?'Around this frequency':type==='LSC'?'Everything below':'Everything above';
    button.onclick=()=>{kind=type;mark();changedBand();};
    kinds.append(button);
    return [type,button];
  });
  const mark=()=>{for(const [type,button] of types) button.setAttribute('aria-pressed',String(type===kind));};
  mark();
  const remove=node('button','×','remove'), slider=node('input');
  head.append(line.number,kinds,remove);
  function field(name,value,min,max,step){
    const label=node('label',name), entry=node('input');
    Object.assign(entry,{type:'number',min,max,step,required:true,value});
    label.append(entry);
    line.append(label);
    entry.oninput=changedBand;
    return entry;
  }
  const hz=field('Hz',b.hz,20,20000,1);
  const gain=field('dB',b.db,-18,18,.01), q=field('Q',b.q,.1,20,.001);
  remove.setAttribute('aria-label','Remove band');
  remove.title='Remove band';
  remove.onclick=()=>{
    const next=line.nextElementSibling || line.previousElementSibling;
    line.remove();
    changedBand();
    (next?.querySelector('input') || el('eqAdd')).focus();
  };
  Object.assign(slider,{type:'range',min:-18,max:18,step:.01,value:b.db});
  slider.setAttribute('aria-label','Gain in dB');
  slider.oninput=()=>{gain.value=slider.value;changedBand();};
  gain.oninput=()=>{slider.value=gain.value;changedBand();};
  line.read=()=>({kind,hz:hz.valueAsNumber,db:gain.valueAsNumber,q:q.valueAsNumber});
  // Drag on the graph.
  line.move=(f,db)=>{hz.value=f;gain.value=slider.value=db;changedBand();};
  line.append(slider);
  bandList.append(line);
  return hz;
}
const flatBand=()=>({kind:'PK',hz:1000,db:0,q:1});
function designEQ({preamp_db=0,bands=[]}={}){
  preampAsked=preamp_db;
  bandList.replaceChildren();
  for(const b of bands.length?bands:[flatBand()]) insertBand(b);
  changedBand();
}
el('eqAdd').onclick=()=>{
  if(bandList.childElementCount>=10) return;
  const hz=insertBand(flatBand());
  changedBand();
  hz.focus();
  hz.select();
};
el('eqFlat').onclick=()=>designEQ();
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
    const {bands}=parseAutoEQ(text);
    status.textContent=bands.length+' filter'+(bands.length===1?'':'s');
    el('eqUse').disabled=false;
  } catch(e){status.className='error';status.textContent=e.message;}
}
el('eqText').oninput=()=>setImport(el('eqText').value);
el('eqImportOpen').onclick=()=>el('eqImport').showModal();
el('eqCancel').onclick=()=>el('eqImport').close();
el('eqUse').onclick=()=>{
  if(el('eqUse').disabled) return;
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
for(const n of document.querySelectorAll('[data-help]')) addHelp(n,n.dataset.help);
el('helpClose').onclick=()=>el('help').close();
el('help').onclick=e=>{if(e.target===el('help')) el('help').close();};
designEQ();

// Meters, converter readings and diagnostics help with faults, not listening.
el('techToggle').onclick=()=>{
  const on=document.body.classList.toggle('showTech');
  el('techToggle').setAttribute('aria-pressed',on);
  el('techToggle').textContent=on?'Hide technical details':'Show technical details';
  if(!on && monitorTimer) stopWatching();
};
window.addEventListener('beforeunload',e=>{
  if(eqTimer || queue.size || sending) e.preventDefault();
});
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
    ['EQ presets',Number.isInteger(h.genre)?'Seven curves on top of three USER slots':'Three USER slots and bypass'],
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
    node('span',state));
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
    row('Loudest volume for this EQ',h.active_slot && h.volume_top_db!=null?-h.volume_top_db+' dB':'—'),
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
    if(link!==connection || !ticket) return stopWatching();
    if(!busy) try {
      const h=await link.watchControls(true);
      if(mine===monitorTimer) {
        renderPlayback(h,h);
        renderMeters(h,h.stream,previous);
        previous=h.stream;
        Object.assign(current.health,{rate:h.rate,volume_top_db:h.volume_top_db,host_loss:h.host_loss,host_muted:h.host_muted});
        renderSummary();
      }
    }catch(e){if(mine===monitorTimer) {stopWatching();issue(e.message);}}
    if(mine===monitorTimer) monitorTimer=setTimeout(poll,1000);
  };
  monitorTimer=setTimeout(poll,1);
};
// The DAC saves by itself. This shows how that went, and can save sooner.
async function journalStatus(write) {
  await settled();
  const link=connection, before=current, status=el('journalStatus');
  if(!link || link.sound) return;
  const describe=j=>({saved:'Saved',pending:'Not saved yet',failed:'Saving failed',held:'Not saving by itself'})[j.state]+
    (j.reason?' ('+j.reason+')':'')+(j.generation?' · generation '+j.generation:' · nothing saved so far');
  lock(true);
  status.textContent='Checking…';
  try {
    if(!(before.discovery.capabilities&32)) throw Error('This firmware does not save its settings.');
    status.textContent=describe(write?await link.saveProfiles(before,()=>link===connection):await link.journal(before));
  } catch(e) { status.textContent=e.message; } finally { lock(false); }
}
el('journalCheck').onclick=()=>journalStatus(false);
el('journalSave').onclick=()=>journalStatus(true);
async function bulkEdit(text,matching=false){
  await settled();
  if(!connection || !ticket) return;
  const link=connection, before=current;
  const action=matching?'Match the levels of the three profiles':text===null?'Reset all three profiles and settings to defaults':'Restore this backup';
  if(!window.confirm(action+'? Pause the music and mute the DAC on your computer first. A backup of the current settings downloads before anything changes.')) return;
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
    say('Done and checked.');
    el('result').scrollIntoView({block:'nearest'});
  }catch(e){
    issue(link===connection?e.message:'The DAC was disconnected. Some changes may have been made. Reconnect to see them.');
    if(link===connection) {const now=await link.snapshot(before).catch(()=>null);if(now && link===connection) show(now);}
    el('notice').scrollIntoView({block:'nearest'});
  }finally{lock(false);}
}
el('restore').onclick=()=>{
  if(soundOps) return soundBulk('Restore the backup',soundOps);
  if(restoreText) bulkEdit(restoreText);
};
el('resetAll').onclick=()=>connection?.sound?soundBulk('Reset all three profiles and settings to defaults',[['reset','USER1',null]]):bulkEdit(null);

let matchPlan=null, matchGeneration=0;
async function presentMatch(data,pcm=null){
  const generation=++matchGeneration;
  const valid=()=>generation===matchGeneration && current===data && ticket;
  matchPlan=null;
  el('applyMatch').hidden=true;
  try {
    if(data.discovery?.sound && !data.discovery.read) throw Error(readFirst+' Matching needs the settings the DAC is using.');
    if(data.health?.genre) throw Error('Choose None under EQ presets first.');
    if(data.health?.changed) throw Error('Save or load a profile first. What is playing has changes that are not saved.');
    el('estimate').textContent='Analyzing…';
    if(!steady(data)) throw Error('Install the newest firmware first.');
    const plan=await firmwareLevelPlan(data,pcm,valid);
    if(!valid() || !plan) return;
    el('estimate').replaceChildren(...userSlots.map((key,i)=>{
      const b=data.profiles[key], old=b[trimOwner(b)].trim_tenths;
      const name=b.name===key?key:key+' · '+b.name;
      return row(name,(-old/10)+' dB'+(old===plan[i]?' · unchanged':' → '+(-plan[i]/10)+' dB'));
    }));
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
el('matchFile').onchange=async()=>{
  const field=el('matchFile'), file=field.files[0], before=current;
  if(!file || !before || !ticket) return resetMatch();
  const generation=++matchGeneration;
  const valid=()=>generation===matchGeneration && field.files[0]===file && current===before && ticket;
  matchPlan=null;
  el('applyMatch').hidden=true;
  el('matchSource').textContent=file.name;
  el('estimate').textContent='Analyzing…';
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
  if(!ticket || !before) return;
  try {
    const plan=matchPlan;
    if(!plan) return;
    if(connection.sound) return await soundBulk('Match the levels of the three profiles',soundTrims(before,withMatchedTrims(before,plan)));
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
    use.append(eq,' Use the equalizer above');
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
      if(useDraft && preview!==draft) throw Error('The equalizer changed. Download again.');
      downloadProfiles(text,'timbre-arranged.json');
      status.textContent='Backup ready. Open it under Compare or restore a backup to use it.';
    }catch(e){if(serial===generation) status.textContent=e.message;}
    finally{if(serial===generation) save.disabled=false;}
  };
}
setupArrangement();
if(typeof location==='object' && (location.protocol==='https:' || location.hostname==='localhost')) navigator.serviceWorker?.register('offline.js').catch(()=>{});
