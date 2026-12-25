// SPDX-License-Identifier: Apache-2.0
const sceneFields = ['enabled','width_low','width_high','width_50hz','feed_low','feed_high',
      'feed_50hz','bass_10hz','angle','depth','direct','early','late','decay_10ms','trim_quarter_db'];
// OMEL profile pages. Keep spatial fields byte-exact during a PEQ update.
function decodeEQ(raw) {
  if (!(raw instanceof Uint8Array) || raw.length !== 102) throw Error('Expected three profile pages');
  const v = new DataView(raw.buffer, raw.byteOffset, raw.length);
  const count = raw[0], flags = raw[1], pre = v.getInt16(2,true);
  const mix = v.getUint16(4,true), ext = v.getUint16(6,true);
  if (count > 10 || flags > 3 || pre < -6000 || pre > 0 || mix > 5000 || ext > 1 ||
      raw.subarray(8+count*6,ext ? 68 : 102).some(Boolean)) throw Error('Invalid profile header or padding');
  const bands = [];
  for (let i=0; i<count; ++i) {
    const b = 8+6*i, x = v.getUint16(b,true), y = v.getUint16(b+2,true);
    const kind = ['PK','LSC','HSC'][(x>>>15) | ((y>>>15)<<1)];
    const hz = x & 32767, q = (y & 32767)/1000, db = v.getInt16(b+4,true)/100;
    if (!kind || hz < 20 || hz > 20000 || q < .1 || q > 20 || Math.abs(db)>18)
      throw Error('Invalid filter '+(i+1));
    bands.push({kind,hz,q,db});
  }
  let scene = null;
  if (ext) {
    const page = raw.subarray(68);
    const limits = [1,200,200,255,50,50,255,50,75,100,100,100,100,200,96,3,3,3,3];
    const signed = Array.from(page.subarray(19,25),n=>n>127?n-256:n);
    if (limits.some((n,i)=>page[i]>n) || signed.some(n=>Math.abs(n)>24) || page.subarray(25).some(Boolean) ||
        (page.some(Boolean) && (!page[0] || !page[3] || !page[6] || ![0,15,30,75].includes(page[8]) || page[13]<10)))
      throw Error('Invalid spatial scene');
    scene = Object.fromEntries(sceneFields.map((k,i)=>[k,page[i]]));
    Object.assign(scene,{quality:Array.from(page.subarray(15,19)),correction_half_db:signed.slice(0,3),target_half_db:signed.slice(3)});
  }
  return {eq:Boolean(flags&1),spatial:Boolean(flags&2),preamp_db:pre/100,crossfeed:mix/10000,bands,scene};
}

function encodeEQ(oldRaw, profile) {
  decodeEQ(oldRaw);
  if (!profile || typeof profile.eq !== 'boolean' || !Array.isArray(profile.bands) || profile.bands.length>10)
    throw Error('Invalid equalizer');
  const bytes = new Uint8Array(oldRaw), v = new DataView(bytes.buffer);
  function scaled(value,scale,min,max) {
    const n = Math.round(value*scale);
    if (!Number.isFinite(value) || value<min || value>max || n/scale!==value)
      throw Error('Filter setting outside the allowed range or resolution');
    return n;
  }
  bytes[0] = profile.bands.length;
  bytes[1] = (bytes[1]&2) | Number(profile.eq);
  v.setInt16(2,scaled(profile.preamp_db,100,-60,0),true);
  bytes.fill(0,8,68);
  for (const [i,b] of profile.bands.entries()) {
    const off = 8+i*6;
    if (!['PK','LSC','HSC'].includes(b.kind)) throw Error('Unknown filter type');
    v.setUint16(off,scaled(b.hz,1,20,20000) | (b.kind==='LSC'?32768:0),true);
    v.setUint16(off+2,scaled(b.q,1000,.1,20) | (b.kind==='HSC'?32768:0),true);
    v.setInt16(off+4,scaled(b.db,100,-18,18),true);
  }
  return bytes;
}

// Full bank replacements are distinct from PEQ imports. Always start
// with zero padding so clearing a scene also clears the third page.
function encodeProfile(profile) {
  const raw=encodeEQ(new Uint8Array(102),profile);
  const mix=Math.round(profile.crossfeed*10000);
  if(typeof profile.spatial!=='boolean' || !Number.isInteger(mix) ||
      mix<0 || mix>5000 || mix/10000!==profile.crossfeed)
    throw Error('Invalid spatial switch or crossfeed.');
  raw[1]|=profile.spatial?2:0;
  new DataView(raw.buffer).setUint16(4,mix,true);
  const s=profile.scene;
  if(s!==null) {
    if(!s || typeof s!=='object' || Object.keys(s).length!==sceneFields.length+3)
      throw Error('Incomplete scene.');
    const page=sceneFields.map(k=>s[k]);
    if(page.some(x=>!Number.isInteger(x)||x<0||x>255))
      throw Error('Invalid spatial setting.');
    for(const [key,n,min,max] of [['quality',4,0,3],['correction_half_db',3,-24,24],['target_half_db',3,-24,24]]){
      const group=s[key];
      if(!Array.isArray(group) || group.length!==n ||
         Array.from(group).some(x=>!Number.isInteger(x)||x<min||x>max))
        throw Error('Invalid scene '+key);
      page.push(...group);
    }
    raw[6]=1;
    raw.set(page,68);
  }
  decodeEQ(raw);
  return raw;
}

// Bilinear transform of the same state-variable transfer functions used
// to estimate import headroom. Model in double precision, excluding preamp.
function bandShape({kind,hz,db,q},rate) {
  const a=10**(db/40), high=kind==='HSC', peak=kind==='PK';
  const g=Math.tan(Math.PI*hz/rate)*(peak?1:high?Math.sqrt(a):1/Math.sqrt(a));
  const k=1/(peak?q*a:q), dry=high?a*a:1;
  return {g,k,dry,mix:k*((peak?a*a:a)-dry),low:peak?0:(high?1:a*a)-dry};
}
function eqMagnitude(bands,rate) {
  const filters = bands.map(band=>{
      const {g,k,dry,mix,low}=bandShape(band,rate);
      return w=>{
        const x = w/g, re = 1-x*x, im = k*x;
        return Math.hypot(dry*re+low,dry*im+mix*x)/Math.hypot(re,im);
      };
    });
  return hz=>{
    const w=Math.tan(Math.PI*hz/rate);
    return filters.reduce((p,f)=>p*f(w),1);
  };
}

// Include every filter center in both traces to resolve narrow peaks.
function eqCurves(profiles,rate) {
  const frequencies=new Set(profiles.flatMap(p=>p.bands.map(b=>b.hz)));
  for(let i=0;i<=720;i++) frequencies.add(20*1000**(i/720));
  for(const p of profiles) if(p.eq && p.bands.length) eqPeakPower(p.bands,rate,frequencies);
  const x=[...frequencies].sort((a,b)=>a-b);
  return profiles.map(profile=>{
    const response=eqMagnitude(profile.bands,rate);
    return x.map(hz=>[hz,profile.eq ? profile.preamp_db+20*Math.log10(response(hz)) : 0]);
  });
}

function autoEQDraft(text) {
  if (typeof text!=='string' || text.length>65536) throw Error('Expected AutoEQ text up to 64 KiB');
  // Match the controller's half-away-from-zero decimal rounding, including negative ties.
  function quantize(s,places,lo,hi) {
    if (!/^[+-]?[0-9]{1,6}(?:\.[0-9]{1,8})?$/.test(s) || +s<lo || +s>hi)
      throw Error('AutoEQ number outside the supported range');
    const [whole,frac=''] = s.replace(/^[+-]/,'').split('.');
    const digits = frac.padEnd(places+1,'0');
    const n = Number(whole+digits.slice(0,places)) + Number(digits[places]>='5');
    return (n && s.startsWith('-') ? -n : n) / 10**places;
  }
  let pre;
  const bands = [], ids = new Set();
  const aliases = new Map([['PK','PK'],['PEQ','PK'],['LS','LSC'],['LSQ','LSC'],['LSC','LSC'],
    ['HS','HSC'],['HSQ','HSC'],['HSC','HSC']]);
  for (let line of text.split(/\r\n?|\n/)) {
    line = line.split('#')[0].trim().replace(/\s+/g,' ');
    if (!line) continue;
    const head = /^Preamp: (\S+) dB$/.exec(line);
    if (head && pre===undefined) {
      pre = quantize(head[1],2,-60,0);
      continue;
    }
    const row = /^Filter (\d+): (ON|OFF) (\S+)(.*)$/.exec(line);
    if (!row) throw Error('Invalid AutoEQ line');
    const index = row[1].replace(/^0+(?=\d)/,'');
    if (ids.has(index)) throw Error('Duplicate AutoEQ filter');
    ids.add(index);
    if (row[2]==='OFF') continue;
    const kind = aliases.get(row[3]);
    const args = /^ Fc (\S+) Hz Gain (\S+) dB Q (\S+)$/.exec(row[4]);
    if (!kind || !args || bands.length===10) throw Error('Expected up to ten peak or shelf filters');
    bands.push({kind,hz:quantize(args[1],0,20,20000),db:quantize(args[2],2,-18,18),q:quantize(args[3],3,.1,20)});
  }
  if (!bands.length) throw Error('No enabled AutoEQ filters');
  return {eq:true,preamp_db:pre??0,bands};
}

// The editor keeps the requested gain separate from the effective value,
// so removing a boost also removes any extra attenuation it required.
function autoEQText(profile) {
  encodeEQ(new Uint8Array(102),profile);
  if (!profile.eq || !profile.bands.length) throw Error('Add at least one active band.');
  return ['Preamp: '+profile.preamp_db+' dB',...profile.bands.map((b,i)=>
    'Filter '+(i+1)+': ON '+b.kind+' Fc '+b.hz+' Hz Gain '+b.db+' dB Q '+b.q)].join('\n')+'\n';
}
// Match control_files.peak_power. Accumulate squared magnitudes and
// refine the sampled maxima, including shelf resonances near Nyquist.
const eqGrids=new Map();
function eqPeakPower(bands,rate,plot) {
  if(!eqGrids.has(rate)){
    const base=[0];
    for(let i=0;i<4096;i++) base.push(10*(rate/20)**(i/4096));
    base.push(rate/2);
    eqGrids.set(rate,base);
  }
  const grid=eqGrids.get(rate).slice();
  const coefficients=bands.map(b=>{
    const {g,k,dry,mix,low}=bandShape(b,rate);
    grid.push(b.hz);
    grid.push(rate*Math.atan(g)/Math.PI);
    return {inv:1/(g*g),k2:k*k,dry,low,b2:(dry*k+mix)**2};
  });
  const power=hz=>{
    const w=Math.tan(Math.PI*hz/rate), w2=w*w;
    let gain=1;
    for(const {inv,k2,dry,low,b2} of coefficients){
      const t=w2*inv,re=1-t,a=dry*re+low;
      gain*=(a*a+b2*t)/(re*re+k2*t);
    }
    return gain;
  };
  const points=grid.sort((a,b)=>a-b).filter((f,i,a)=>!i || f!==a[i-1]);
  const values=points.map(power);
  let peak=Math.max(1,...values);
  for(let i=1;i<points.length-1;i++){
    const v=values[i];
    if(v<=1+1e-12 || v<values[i-1] || v<=values[i+1]) continue;
    let lo=points[i-1],hi=points[i+1];
    for(let j=0;j<20;j++){
      const delta=(hi-lo)/3,x=power(lo+delta),y=power(hi-delta);
      peak=Math.max(peak,x,y);
      if(x<y) lo+=delta;
      else hi-=delta;
    }
    const hz=(lo+hi)/2;
    if(plot && hz>=20 && hz<=20000) plot.add(hz);
  }
  return peak;
}

function parseAutoEQ(text) {
  const {preamp_db:pre,bands}=autoEQDraft(text);
  const rates=[44100,48000,88200,96000,176400,192000,352800,384000];
  const peak=Math.max(...rates.map(rate=>eqPeakPower(bands,rate)));
  const loss = Math.ceil(2*Math.max(-pre,10*Math.log10(peak))-1e-9)/2;
  if (!Number.isFinite(loss) || loss>60) throw Error('Insufficient preamp headroom');
  return {eq:true,preamp_db:loss?-loss:0,bands};
}

// Compare only stored signal settings. Ignore revisions, labels, live counters
// and active renderer status, which can differ while the preferences match.
const modeLabels=['Off','Dry','Natural','Wide','Expansive','Studio','Room','Panorama',
  'Deep','Front','XL','Panorama 3D','Direct 15°','Direct 30°','Direct 75°'];
function profileDifferences(profiles) {
  const slots=['USER1','USER2','USER3'].map(k=>profiles[k]);
  const rows=[];
  const add=(name,read)=>{
    const values=slots.map(read);
    if (new Set(values).size>1) rows.push([name,...values]);
  };
  const on=x=>x?'On':'Off';
  add('EQ',s=>on(s.profile.eq));
  add('Preamp',s=>s.profile.preamp_db+' dB');
  for(let i=0;i<10;i++) add('Band '+(i+1),s=>{
    const b=s.profile.bands[i];
    return b?b.kind+' · '+b.hz+' Hz · Q '+b.q+' · '+b.db+' dB':'—';
  });
  add('Spatial',s=>on(s.profile.spatial));
  add('Crossfeed',s=>String(s.profile.crossfeed));
  const keys=new Set(slots.flatMap(s=>Object.keys(s.profile.scene || {})));
  for (const key of keys) add('Scene · '+key.replaceAll('_',' '),s=>
    s.profile.scene?String(s.profile.scene[key]):'—');
  if(!slots.every(s=>s.listening && s.personal && s.renderer)) return rows;
  add('Listening mode',s=>modeLabels[s.listening.mode] ?? 'Unknown '+s.listening.mode);
  add('Mode strength',s=>s.listening.strength+'%');
  add('Mode trim',s=>-s.listening.trim_tenths/10+' dB');
  add('EQ strength',s=>s.listening.eq+'%');
  add('Depth',s=>s.listening.depth+'%');
  add('Room',s=>s.listening.room+'%');
  add('Renderer',s=>s.renderer.selected);
  add('Renderer trim',s=>-s.renderer.trim_tenths/10+' dB');
  for(const [key,title] of Object.entries({strength:'Renderer strength',direct:'Direct',early:'Early',late:'Late'}))
    add(title,s=>s.renderer[key]+'%');
  for(let i=0;i<6;i++) add('Personal · '+(i<3?'L':'R')+(i%3+1),s=>{
    const [hz,q,db]=s.personal[i];
    return hz?hz+' Hz · Q '+q/10+' · '+db/10+' dB':'Off';
  });
  return rows;
}

// Uniform-frequency integration of |H|² estimates relative white-input RMS.
// The current trims are included so matching can only lower the other slots.
function dryLevelPlan(snapshot,pcm=null){
  const s=snapshot.settings;
  if(s.width!==100 || s.balance!==12 || s.crossfeed || s.bypass || s.reference || s.spatial)
    throw Error('Center balance, use 100% width and disable global effects and bypass.');
  const slots=['USER1','USER2','USER3'].map(k=>snapshot.profiles[k]);
  const levels=slots.map(({profile:p,listening:l,renderer:r})=>{
    if(r.selected!=='off' || l.eq!==100 || l.mode>1 || (!l.mode && (l.depth || l.room || p.scene || p.spatial)) || p.crossfeed)
      throw Error('Use Off or Dry in all slots with 100% EQ strength and no renderer or spatial scene.');
    if(pcm) return wavLevel(p,pcm)-l.trim_tenths/10;
    const curve=eqMagnitude(p.bands,48000);
    let energy=0;
    for(let i=0;i<65536;i++) energy+=curve((i+.5)*24000/65536)**2;
    return (p.eq?10*Math.log10(energy/65536)+p.preamp_db:0)-l.trim_tenths/10;
  });
  const floor=Math.min(...levels);
  return slots.map((slot,i)=>{
    const n=slot.listening.trim_tenths+Math.floor(10*(levels[i]-floor)+1e-8);
    if(!Number.isInteger(n) || n<0 || n>120) throw Error('Required attenuation exceeds 12 dB.');
    return n;
  });
}

// RIFF chunks are length-prefixed and padded to even offsets. Reject
// ambiguous streams before placing any bytes in the analysis scratch area.
function stereoWav(bytes){
  const data=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);
  const u32=i=>data.getUint32(i,true), u16=i=>data.getUint16(i,true);
  const check=ok=>{if(!ok) throw Error('Choose an intact 48 kHz stereo PCM16 WAV file.');};
  check(bytes.length>=44 && u32(0)===0x46464952 && u32(4)===bytes.length-8 && u32(8)===0x45564157);
  let fmt=false,pcm=null;
  for(let offset=12;offset<bytes.length;){
    check(offset+8<=bytes.length);
    const id=u32(offset), size=u32(offset+4), start=offset+8;
    offset=start+size+(size&1);
    check(offset<=bytes.length);
    if(id===0x20746d66){
      check(!fmt && (size===16 || (size===18 && !u16(start+16))) &&
        u16(start)===1 && u16(start+2)===2 && u32(start+4)===48000 &&
        u32(start+8)===192000 && u16(start+12)===4 && u16(start+14)===16);
      fmt=true;
    }else if(id===0x61746164){
      check(fmt && !pcm && size>0 && size%4===0);
      pcm=bytes.subarray(start,start+size);
    }
  }
  check(pcm);
  return pcm;
}

function wavLevel(profile,pcm){
  const filters=profile.eq?profile.bands:[];
  const coefficients=new Float64Array(memory.buffer,4096,90);
  coefficients.fill(0);
  filters.forEach((band,i)=>{
    // Bilinear substitution s=(1-z^-1)/(g*(1+z^-1)) in the curve model.
    const {g,k,dry,mix,low}=bandShape(band,48000);
    const d=1+k*g+g*g, h=(dry+low)*g*g, v=(dry*k+mix)*g;
    coefficients.set([(dry+v+h)/d,2*(h-dry)/d,(dry-v+h)/d,
                      2*(g*g-1)/d,(1-k*g+g*g)/d],9*i);
  });
  const chunk=new Uint8Array(memory.buffer,8192,32768);
  let energy=0;
  for(let i=0;i<pcm.length;i+=chunk.length){
    const block=pcm.subarray(i,i+chunk.length);
    chunk.set(block);
    energy+=wasm.stereo_energy(8192,block.length/4,4096,filters.length);
  }
  if(!Number.isFinite(energy) || energy<=0) throw Error('Use a non-silent reference.');
  return 10*Math.log10(energy/(pcm.length/2)/32768**2)+(profile.eq?profile.preamp_db:0);
}

// The firmware analyzer is a distinct local module. It has no imports,
// transport or output stream. Each preview owns its state across yields.
let energyModule;
function analysisInstance(){
  energyModule??=new WebAssembly.Module(Uint8Array.from(atob('__ENERGY_WASM__'),c=>c.charCodeAt(0)));
  return new WebAssembly.Instance(energyModule).exports;
}
function trimOwner(slot){
  return slot.renderer.selected==='off'?'listening':'renderer';
}
function withMatchedTrims(snapshot,plan){
  const profiles={};
  for(const [i,key] of userSlots.entries()){
    const slot=snapshot.profiles[key], owner=trimOwner(slot), trim=plan[i];
    requireOK(Number.isInteger(trim) && trim>=slot[owner].trim_tenths && trim<=120,'Invalid attenuation.');
    profiles[key]={...slot,wire:slot.wire,[owner]:{...slot[owner],trim_tenths:trim}};
  }
  return {...snapshot,profiles};
}
// The same second of music-like noise as probe() in host/match.py.
// No waveform is played or exported.
function matchProbe(){
  const pcm=new Uint8Array(48000*4), v=view(pcm), state=[[0,0,0],[0,0,0]];
  let seed=1;
  for(let n=0;n<48000;n++){
    const pair=state.map(z=>{
      seed=Math.imul(seed,1664525)+1013904223>>>0;
      const white=(seed>>>16)-32768;
      [8,5,2].forEach((k,i)=>{z[i]+=white*256-z[i]>>k;});
      return 8*z[0]+3*z[1]+z[2]>>6;
    });
    const mid=pair[0]>>6, side=pair[1]*10>>11;
    v.setInt16(4*n,mid+side,true);
    v.setInt16(4*n+2,mid-side,true);
  }
  return pcm;
}
async function firmwareLevelPlan(snapshot,pcm=null,valid=()=>true){
  const s=snapshot.settings;
  requireOK(s.width===100 && s.balance===12 && !s.crossfeed && !s.bypass && !s.reference,
    'Center balance, use 100% width and disable crossfeed, reference and bypass.');
  pcm??=matchProbe();
  const engine=analysisInstance(), input=new Uint8Array(engine.memory.buffer,engine.energy_input(),4096);
  const levels=[], trims=[];
  let lastYield=performance.now();
  for(const [i,key] of userSlots.entries()){
    const slot=snapshot.profiles[key];
    requireOK(slot.listening.eq===100,'Set EQ strength to 100% in '+key+'.');
    input.set(startupRecord({...snapshot,settings:{...s,selected:i+1}}));
    const status=engine.energy_begin();
    requireOK(!status,key+(status===3?' renderer disabled. Check speaker settings.':' could not be initialized.'));
    for(let off=0;off<pcm.length;off+=input.length){
      if(performance.now()-lastYield>=12){
        await new Promise(done=>setTimeout(done,0));
        lastYield=performance.now();
      }
      if(!valid()) return null;
      const chunk=pcm.subarray(off,off+input.length);
      input.set(chunk);
      requireOK(!engine.energy_push(chunk.length),key+' clipped or triggered the limiter. Use a quieter reference.');
    }
    const sum=engine.energy_total(), owner=trimOwner(slot), trim=slot[owner].trim_tenths;
    requireOK(Number.isFinite(sum) && sum>0,'Use a non-silent reference.');
    levels.push(10*Math.log10(sum)-(owner==='listening'?trim/10:0));
    trims.push(trim);
  }
  const floor=Math.min(...levels);
  return trims.map((trim,i)=>{
    const n=trim+Math.floor(10*(levels[i]-floor)+1e-8);
    requireOK(n<=120,'Required attenuation exceeds 12 dB.');
    return n;
  });
}

// Both AutoEQ inputs must correct to the same reference. Their ratio
// models the raw target relative to the headphones being worn.
function headphoneTarget(source,target,fit=false) {
  const a=autoEQDraft(source), b=autoEQDraft(target);
  const combined=a.bands.filter(x=>x.db);
  for(const x of b.bands) {
    const index=combined.findIndex(y=>x.kind===y.kind && x.hz===y.hz && x.db===y.db && x.q===y.q);
    if(index>=0) combined.splice(index,1);
    else if(x.db) combined.push({...x,db:-x.db});
  }
  const required=combined.length;
  if(required>10 && !fit) throw Error(required+' bands needed. Allow a ten-band approximation to continue.');
  const frequencies=n=>Array.from({length:n+1},(_,i)=>20*1000**(i/n));
  const curves=(band,hz)=>{
    const magnitude=eqMagnitude([band],48000);
    return hz.map(f=>20*Math.log10(magnitude(f)));
  };
  const score=v=>v.reduce((s,x)=>s+x*x,0);
  let bands=combined;
  if(required>10) {
    const grid=frequencies(240).concat(combined.map(x=>x.hz));
    const active=combined.map(band=>({band,shape:curves(band,grid)}));
    let error=grid.map(()=>0);
    while(active.length>10) {
      let best=Infinity,winner,residual;
      active.forEach(({shape},i)=>{
        const trial=error.map((e,k)=>e-shape[k]), cost=score(trial);
        if(cost<best-1e-9) {best=cost; winner=i; residual=trial;}
      });
      active.splice(winner,1);
      error=residual;
    }
    for(const step of [400,200,100,50,25,10,5,2,1]) {
      active.forEach(({band,shape},i)=>{
        let best=score(error);
        const base=error.map((e,k)=>e-shape[k]);
        for(const sign of [-1,1]) {
          const gain=Math.round(100*band.db)+sign*step;
          if(Math.abs(gain)>1800) continue;
          const candidate={...band,db:gain/100}, response=curves(candidate,grid);
          const trial=base.map((e,k)=>e+response[k]), cost=score(trial);
          if(cost<best-1e-9) {
            active[i]={band:candidate,shape:response};
            best=cost;
            error=trial;
          }
        }
      });
    }
    bands=active.map(x=>x.band).filter(x=>x.db);
  }
  if(!bands.length) bands=[{kind:'PK',hz:1000,q:1,db:0}];
  const profile=parseAutoEQ(autoEQText({eq:true,preamp_db:a.preamp_db,bands}));
  const hz=frequencies(720).concat([...a.bands,...b.bands].map(x=>x.hz));
  const error=hz.map(()=>0);
  for(const [group,sign] of [[bands,1],[a.bands,-1],[b.bands,1]]) {
    for(const band of group) curves(band,hz).forEach((db,k)=>{error[k]+=sign*db;});
  }
  const peak=Math.max(...error.map(Math.abs));
  const ideal=required>10 ? {eq:true,bands:combined,preamp_db:profile.preamp_db} : null;
  return {profile,ideal,required,rms:Math.sqrt(score(error.slice(0,721))/721),
    peak,peakHz:hz[error.findIndex(x=>Math.abs(x)===peak)]};
}
