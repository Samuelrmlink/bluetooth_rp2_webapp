// SOLIX C1000 (A1761/53/70/71) PEX Window — zero imports.
export const MIN_SHELL_API=1,UI_VERSION='1.1.0',WIN_ID='anker_a1761';
const SID='anker-a1761-pex-style',TMAX=86400,AL='ambient_light',CW='ac_charge_power_w',AC='aria-checked',NE='data-nav-editing',D=()=>globalThis.document,CODES=/^A17(61|53|70|71)$/i;
const AC_OFF='Switch AC outlet OFF? Everything plugged into it loses power, including this gateway if powered by the C1000.';
const CHG_W=Array.from({length:25},(_,i)=>`${100+i*50}:${100+i*50} W`).join(',');
const SW='ac_output_enabled:AC Output,car_output_enabled:Car Output,screen_enabled:Display,ultra_fast_charging:Ultra-Fast Charging,car_power_saving:Car Power Saving,smart_ac_output:Smart AC Output,output_port_memory:Output Port Memory'.split(',').map((p)=>p.split(':'));
const AMB=['Off','Low','Mid','High','SOS'].map((label,value)=>value===4?{value,label,tone:'danger'}:{value,label});
const TMRS=[['ac_countdown_s','acTmr'],['car_countdown_s','dcTmr']],ACF=TMRS[0][0],DCF=TMRS[1][0],STEPS=[[-900,'−15 m'],[900,'+15 m'],[3600,'+1 h'],[0,'Cancel']];
let nCss=0;

function addCss(){
 nCss++;const d=D();if(!d||d.getElementById(SID))return;
 const st=d.createElement('style');st.id=SID;
 st.textContent=`.c1{--b:1px solid var(--border);--g:#4fd07f;--r:#e06c75;height:100%;overflow:hidden;font-size:12px;background:var(--bg);color:var(--fg);&,& main,.p.on,& section,.st{display:flex;flex-flow:column}& header,& nav,.hdr,& section,& details{background:var(--bg2)}& header,& nav,.r,.g,.sv,.pill{display:flex;align-items:center}& header,& nav,.r,.g{flex-wrap:wrap}& header,& nav,.r{gap:6px}.g,.sv,& nav{gap:4px}& header,& nav,.hdr,.nt,& h4{border-bottom:var(--b)}& header,& nav{padding:5px 8px}.r{justify-content:space-between}& nav{padding-bottom:0;& button{padding:4px 10px;border:1px solid #0000;border-bottom:0;border-radius:4px 4px 0 0;background:none;color:var(--dim);&.on{background:var(--bg);color:var(--fg);border-color:var(--border);font-weight:600}}}.pill,.seg,.sth,.sb{border-radius:99px}.pill,.nt,& summary{font-size:11px}.pill,.st,& section,& details,.seg{border:var(--b)}.pill{gap:5px;padding:2px 8px}.dot{width:7px;height:7px;border-radius:50%;background:var(--dim)}.pill.on .dot,.fl{background:var(--g)}.pill.warn .dot,.fl.mid{background:#e5c07b}.sp,.sb{flex:1}.dim,.sb,& summary,& td:first-child{color:var(--dim)}.dim{font-size:10.5px}.hdr{display:grid;grid-template-columns:repeat(auto-fit,minmax(112px,1fr));gap:6px;padding:7px 8px}.st,& section,& details{border-radius:6px;padding:6px 8px}.st{background:var(--bg);gap:2px;&.is-charging{border-color:#4fd07f8c}}.v{font:600 15px monospace}.bolt{animation:c1p 2s infinite;color:var(--g)}.bolt[hidden],.nt:empty,.p{display:none}.tr{height:5px;border-radius:3px;background:#8884;overflow:hidden}.fl{height:100%;&.low{background:var(--r)}&.is-charging{box-shadow:0 0 5px var(--g)}}.nt{padding:4px 8px;&.ok{color:var(--g)}&.err{color:var(--r)}}.sb[data-seg-tone=danger][aria-checked=true]{color:var(--r)}& main,.p.on,& section{gap:7px}& main{flex:1;min-height:0;overflow:auto;padding:8px}& h4{margin:0;font-size:11.5px;padding-bottom:3px}& button,& summary{cursor:pointer}& select,& input,& header button,.g button{font:inherit;background:var(--bg);color:var(--fg);border:var(--b);border-radius:4px;padding:3px 6px}& input{width:54px}.seg{position:relative;display:inline-flex;padding:2px;background:#8882;&[data-tone=danger] .sth{background:#e06c7552}}.sth{position:absolute;inset:2px auto 2px 2px;background:#56b4e938;transition:.18s;pointer-events:none}.sb{position:relative;z-index:1;border:0;background:none;font:inherit;padding:2px 8px;&[aria-checked=true]{color:var(--fg);font-weight:600}}& table{width:100%;border-collapse:collapse;margin-top:4px;font:11px monospace}& td{padding:2px 4px;border-top:var(--b);word-break:break-all;&:first-child{width:44%}}[data-nav-editing]{outline:2px solid var(--accent,#56b4e9)!important;outline-offset:1px}}@keyframes c1p{50%{opacity:.45}}body[data-kbd] .c1 :focus-visible{outline:2px solid var(--green,#4fd07f);outline-offset:1px}`;
 d.head.appendChild(st);
}
const delCss=()=>{if((nCss=Math.max(0,nCss-1))===0)D()?.getElementById(SID)?.remove();};

const obj=(x)=>x&&typeof x==='object',pos=(v)=>Math.max(0,Math.round(+v||0)),cl=(v,m)=>Math.max(0,Math.min(m,v)),fn=(x)=>typeof x==='function',sa=(e,k,v)=>e.setAttribute?.(k,v),ed=(e)=>e?.hasAttribute?.(NE),now=()=>Date.now();
export const matchesProduct=(c)=>CODES.test(c||'');
export const batteryMode=(s)=>{if(!obj(s))return'idle';const t=+s.bms_state_major,i=+s.total_input_power_w||0,o=+s.total_output_power_w||0;return t===1||i>o?'charging':t===2||o>i?'discharging':'idle';};
export const isCharging=(s)=>batteryMode(s)==='charging';
export const formatTemp=(c,s)=>c==null||c===''?'—':Number.isFinite(+c)?+s?.temp_unit===1?`${Math.round(+c*9/5+32)} °F`:`${+c} °C`:String(c);
export const formatTimer=(sec)=>{const s=pos(sec),h=s/3600|0,m=s%3600/60|0,r=s%60,p=(n)=>(n<10?'0':'')+n;return!s?'Off':h?`${h}h ${p(m)}m`:m?`${m}m ${p(r)}s`:`${r}s`;};
export const mergeTelemetry=(p,ev)=>{if(!obj(ev))return p?{...p}:{};const{delta,full,seq,hb,...f}=ev;return delta===true?hb===true?p?{...p}:{}:{...p,...f}:f;};
export const sendSet=async(ws,device,field,value)=>{const r=await ws.call('anker.set',{device,field,value});if(r?.error)throw new Error(r.message||r.error);return r;};

const esc=(s)=>String(s??'').replace(/[&<>"]/g,(c)=>`&#${c.charCodeAt(0)};`),norm=(a)=>String(a||'').trim().toUpperCase();
const put=(s,n)=>{if(s&&n)s.replaceChildren?s.replaceChildren(n):(s.innerHTML='',s.appendChild?.(n));};
const step=(ls,t,c)=>{const i=ls.indexOf(t),d={ArrowRight:1,KeyL:1,ArrowLeft:-1,KeyH:-1}[c];return d?(i+d+ls.length)%ls.length:c==='Home'?0:c==='End'?ls.length-1:-1;};
const B=(a,t)=>`<button type="button" ${a}>${t}</button>`,row=(l,c)=>`<div class="r"><span>${l}</span>${c}</div>`,sec=(h,b)=>`<section><h4>${h}</h4>${b}</section>`,dm=(k,t='')=>`<span class="dim" data-k="${k}">${t}</span>`,K=(k,t='')=>`<span data-k="${k}">${t}</span>`;
const sws=(a,b)=>SW.slice(a,b).map(([f,l])=>row(l,`<span data-sw="${f}">${B(`class="ctl-switch" role="switch" ${AC}="false" aria-label="${l}" data-sw-fb="${f}"`,'Off')}</span>`)).join('');
const selBox=(f,s)=>`<select data-set="${f}">${s.split(',').map((p)=>{const[v,t]=p.split(':');return`<option value="${esc(v)}">${esc(t)}</option>`;}).join('')}</select>`,sel=(f,l,s)=>row(l,selBox(f,s));
const ambSeg=()=>row('Ambient Light',`<span data-seg="${AL}"><div class="seg" role="radiogroup" aria-label="Ambient Light" data-seg-fb="${AL}"><span class="sth" data-k="ambTh"></span>${AMB.map((o,i)=>B(`class="sb" role="radio" ${AC}="${!i}" tabindex="${i?-1:0}" data-seg-opt="${o.value}"${o.tone?` data-seg-tone="${o.tone}"`:''}`,o.label)).join('')}</div></span>`);
const card=(l,k,ex,lk)=>`<div class="st"><span class="dim"${lk?` data-k="${lk}"`:''}>${l}</span><span class="v" data-k="${k}">—</span>${ex}</div>`;
const tmr=(f,l,kv,ki)=>row(`${l} (<strong data-k="${kv}">Off</strong>)`,`<span class="g">${STEPS.map(([d,lb])=>B(`data-tf="${f}" data-tstep="${d}"`,lb)).join('')}<input type="number" min="1" max="1440" placeholder="min" data-k="${ki}">${B(`data-ts="${f}" data-ti="${ki}"`,'Set')}</span>`);
const tab=(id,on,t)=>B(`role="tab" tabindex="0" aria-selected="${on}" data-tab="${id}"`,t),pn=(id,b)=>`<div class="p" role="tabpanel" data-pane="${id}">${b}</div>`;
const BOLT='<svg class="bolt" data-k="chgBolt" viewBox="0 0 16 16" width="14" height="14" hidden><path fill="currentColor" d="M9.5 1 3 9h4.5l-1 6L13 7H8.5z"/></svg>';

export class SolixC1000Window{
 constructor(el,app,saved=null){
  Object.assign(this,{el,app,ws:app.ws,_offs:[],_d:false,_tab:saved?.tab==='settings'?'settings':'power',_a:saved?.addr?norm(saved.addr):'',_m:new Map(),_k:'',_sample:{},_t:{},_r:0,_s:new Map(),_g:null,_c:null});
  this._i=setInterval(()=>this._tick(),1000);this._i.unref?.();
  this._render();this._mount();this._wire();this._go(this._tab);this._sn();
 }
 q(s){return this.el.querySelector(s);}qa(s){return this.el.querySelectorAll(s);}$(k){return this.q(`[data-k="${k}"]`);}t(k,v){const e=this.$(k);if(e)e.textContent=v;}
 _render(){
  const hdr=`<div class="st" data-k="socCard"><span class="dim">Battery</span><span class="v sv">${K('soc','—')}${BOLT}</span><div class="tr"><div class="fl" data-k="socBar" style="width:0%"></div></div></div>`+card('Remaining','rem',dm('temp','Temp —'),'remLbl')+card('Total Input','inW',dm('inSub','AC — · DC —'))+card('Total Output','outW',dm('outSub','AC —'));
  const p1=sec('Outputs & Display',sws(0,3)+ambSeg())+sec('AC Charging',row('AC Charge Limit',`<span data-step="${CW}">${selBox(CW,CHG_W)}</span>`)+sws(3,4))+sec('Shutoff Timers',tmr(ACF,'AC Timer','acTmr','acIn')+tmr(DCF,'DC Timer','dcTmr','dcIn'));
  const p2=sec('Timeouts & Display',sel('device_timeout_min','Device Auto-Off','0:Never,30:30 min,60:1 h,120:2 h,240:4 h,360:6 h,720:12 h,1440:24 h')+sel('screen_timeout_s','Screen Auto-Off','20:20 s,30:30 s,60:1 min,300:5 min,1800:30 min')+sel('lcd_brightness','Screen Brightness','1:Low,2:Mid,3:High')+sel('temp_unit','Temp Unit','0:°C,1:°F'))+sec('Power Behavior',sws(4,7));
  this.el.innerHTML=`<div class="c1"><header><span class="pill" data-k="pill"><span class="dot"></span>${K('pillTxt','Waiting…')}</span><select data-k="devSel" hidden></select>${dm('devAddr')}<span class="sp"></span>${B('data-act="snap"','Refresh')}</header><div class="hdr">${hdr}</div><nav role="tablist">${tab('power',true,'Outputs &amp; Charging')}${tab('settings',false,'Settings')}</nav><div class="nt" data-k="note"></div><main>${pn('power',p1)}${pn('settings',p2)}<details data-k="rawBox"><summary>Raw Telemetry (${K('rawCnt','0')})</summary><table><tbody data-k="rawBody"></tbody></table></details></main></div>`;
 }
 _mount(){
  const w=this,ui=w.app?.ui,use=(sel,c)=>{put(w.q(sel),c?.el);if(c?.destroy)w._offs.push(()=>c.destroy());return c;};
  if(fn(ui?.createSwitch))for(const[f,l]of SW)w._s.set(f,use(`[data-sw="${f}"]`,ui.createSwitch({checked:false,variant:'pill',ariaLabel:l,onChange:(v)=>w._tog(f,v?1:0)})));
  if(fn(ui?.createSegmented))w._g=use(`[data-seg="${AL}"]`,ui.createSegmented({style:'pill',ariaLabel:'Ambient Light',options:AMB,value:0,onChange:(v)=>w._w(AL,+v)}));else w._ambFb(0);
  if(fn(ui?.createStepper))w._c=use(`[data-step="${CW}"]`,ui.createStepper({min:100,max:1300,step:50,unit:'W',variant:'compact',ariaLabel:'AC Charge Limit',onChange:(v)=>w._w(CW,+v)}));
 }
 _ambFb(v){
  const w=this,i=Math.max(0,AMB.findIndex((o)=>o.value===+v)),o=AMB[i],g=w.q(`[data-seg-fb="${AL}"]`),th=w.$('ambTh');
  if(g){o.tone?sa(g,'data-tone',o.tone):g.removeAttribute?.('data-tone');if(g.dataset)g.dataset.tone=o.tone||'';}
  if(th?.style){th.style.width=`calc((100% - 4px)/${AMB.length})`;th.style.transform=`translateX(${i*100}%)`;}
  w.qa('[data-seg-opt]').forEach((b)=>{const on=+b.dataset?.segOpt===o.value;sa(b,AC,''+on);sa(b,'tabindex',on?'0':'-1');});
 }
 _tog(f,v){
  const w=this;
  if(f==='ac_output_enabled'&&v===0){
   if(fn(w.app?.ui?.confirm))return void w.app.ui.confirm({title:'AC Output Off',message:AC_OFF,ok:'Turn Off',danger:true}).then((ok)=>ok?w._w(f,v):w._sy());
   if(fn(globalThis.confirm)&&!globalThis.confirm(AC_OFF))return w._sy();
  }
  w._w(f,v);
 }
 _wire(){
  const w=this,on=(e,f)=>w.el.addEventListener(e,f),setT=(f,r)=>!Number.isFinite(+r)||+r<1||+r>1440?w._n('Enter 1–1440 min.','err'):w._w(f,Math.round(+r*60));
  on('click',(e)=>{
   const t=e.target,d=t?.dataset;
   if(d?.tab)return w._go(d.tab);if(d?.act==='snap')return w._sn();if(d?.ts)return setT(d.ts,w.$(d.ti)?.value);
   if(d?.tf&&d?.tstep!=null)return w._w(d.tf,+d.tstep?cl(w._lt(d.tf)+ +d.tstep,TMAX):0);
   const sb=t?.closest?.('[data-sw-fb]')||(d?.swFb?t:null);
   if(sb)return w._tog(sb.dataset.swFb,sb.getAttribute?.(AC)==='true'?0:1);
   const ob=t?.closest?.('[data-seg-opt]')||(d?.segOpt!=null?t:null);
   if(ob){const v=+ob.dataset.segOpt;w._ambFb(v);return w._w(AL,v);}
  });
  on('keydown',(e)=>{
   if(e.altKey||e.ctrlKey||e.metaKey)return;
   const t=e.target,d=t?.dataset,c=e.code||e.key||'';
   if(d?.tab||d?.segOpt!=null){
    const tb=!!d.tab,ls=[...w.qa(tb?'[data-tab]':'[data-seg-opt]')],n=step(ls,t,c),hit=n>=0?ls[n]:(c==='Space'||c==='Enter'||e.key===' ')?t:null;
    if(!hit)return;e.preventDefault();e.stopPropagation();if(n>=0)hit.focus?.({preventScroll:true});
    if(tb)w._go(hit.dataset.tab);else{const v=+hit.dataset.segOpt;w._ambFb(v);w._w(AL,v);}
   }else if(c==='Enter'&&(d?.k==='acIn'||d?.k==='dcIn')){e.preventDefault();setT(d.k==='acIn'?ACF:DCF,t.value);}
  });
  on('change',(e)=>{const el=e.target,d=el.dataset;if(d?.k==='devSel'){w._a=norm(el.value);return w._sy();}if(d?.set)w._w(d.set,+el.value);});
  w.$('rawBox')?.addEventListener('toggle',()=>{if(w.$('rawBox').open)w._raw();});
  const sub=(t,f)=>{const o=w.ws?.on?.(t,f);if(fn(o))w._offs.push(o);};
  sub('profile.anker.telemetry',(ev)=>w._onTel(ev));
  sub('profile.anker.gone',(ev)=>{const a=norm(ev?.addr),r=a&&w._m.get(a);if(!w._d&&r){r.online=false;if(w._a===a)w._sy();}});
  sub('_open',()=>w._sn());
 }
 _sn(){if(!this._d)this.ws?.call?.('anker.snapshot')?.catch?.(()=>{});}
 _onTel(ev){
  const w=this;if(w._d||!obj(ev))return;
  const{addr,product_code:pc,delta}=ev,a=norm(addr);if(!a)return;
  const ds=w._m,p=ds.get(a),dl=delta===true;
  if((!p&&!matchesProduct(pc))||(pc&&!matchesProduct(pc)))return;
  const hf=!!p?.hasFull;ds.set(a,{sample:mergeTelemetry(p?.sample,ev),online:true,hasFull:dl?hf:true});
  if(dl&&!hf&&now()-w._r>2000){w._r=now();w._sn();}
  if(!w._a||!ds.has(w._a))w._a=a;
  const se=w.$('devSel'),as=[...ds.keys()],dk=as.join(',');se.hidden=as.length<=1;
  if(as.length>1){if(dk!==w._k){w._k=dk;se.innerHTML=as.map((x)=>`<option value="${esc(x)}">${esc(ds.get(x)?.sample?.product_code||'A1761')} · ${esc(x)}</option>`).join('');}if(D()?.activeElement!==se)se.value=w._a;}
  if(w._a===a)w._sy();
 }
 _go(tab){
  const w=this;w._tab=tab==='settings'?'settings':'power';
  w.qa('[data-tab]').forEach((b)=>{const on=b.dataset.tab===w._tab;b.classList.toggle('on',on);sa(b,'aria-selected',''+on);});
  w.qa('[data-pane]').forEach((p)=>p.classList.toggle('on',p.dataset.pane===w._tab));
  if(w._tab==='power')w._g?.layout?.();w.app?.ui?.refreshHints?.();
 }
 _n(m,k=''){const e=this.$('note');if(e){e.textContent=m||'';e.className='nt'+(k?` ${k}`:'');}}
 _lt(f){const r=this._t[f];return r?Math.max(0,r.left-Math.floor((now()-r.at)/1000)):pos(this._sample?.[f]);}
 _tick(){if(!this._d)for(const[f,k]of TMRS)if(this._t[f])this.t(k,formatTimer(this._lt(f)));}
 async _w(f,v){
  const w=this;if(!w._a)return w._n('No C1000 connected.','err');
  w._n(`Sending ${f}…`);
  try{await sendSet(w.ws,w._a,f,v);if(f===ACF||f===DCF){w._t[f]={left:cl(pos(v),TMAX),at:now()};w._tick();}w._n(`Sent ${f} = ${v}`,'ok');}
  catch(e){w._n(`${f}: ${e?.message||e}`,'err');w._sy();}
 }
 _sy(){
  const w=this,rec=w._m.get(w._a),s=rec?.sample||{},W=(v)=>v!=null?`${v} W`:'—',u=(v)=>v??'—',T=(k,v)=>w.t(k,v);
  const{battery_pct:soc,remaining_time_h:rh,bms_temp_major_c:tc,total_input_power_w:iw,total_output_power_w:ow,ac_input_power_w:ai,solar_input_power_w:si,ac_output_power_w:ao,ambient_light:al}=s;
  w._sample=s;w.$('pill').className=!rec?'pill':rec.online?'pill on':'pill warn';
  const pct=cl(+soc||0,100),bar=w.$('socBar'),mode=batteryMode(s),chg=mode==='charging',bolt=w.$('chgBolt');
  if(bolt)bolt.hidden=!chg;w.$('socCard')?.classList?.toggle?.('is-charging',chg);
  bar.style.width=`${pct}%`;bar.className='fl'+(pct<=15?' low':pct<=40?' mid':'')+(chg?' is-charging':'');
  T('pillTxt',!rec?'Waiting…':rec.online?`${s.product_code||'C1000'} Live`:'Offline');T('devAddr',w._a||'');
  T('soc',soc!=null?`${soc}%`:'—');T('remLbl','Remaining'+(chg?' · Charging':mode==='discharging'?' · Runtime':''));
  T('rem',rh!=null?`${(+rh).toFixed(1)} h`:'—');T('temp',`Temp ${formatTemp(tc,s)}`);
  T('inW',W(iw));T('inSub',`AC ${u(ai)} W · DC ${u(si)} W`);T('outW',W(ow));T('outSub',`AC ${u(ao)} W`);T('rawCnt',''+Object.keys(s).length);
  for(const[f]of SW){if(s[f]===undefined)continue;const on=!!+s[f],c=w._s.get(f);if(c)c.set?.(on);else{const b=w.q(`[data-sw-fb="${f}"]`);if(b){sa(b,AC,''+on);b.textContent=on?'On':'Off';}}}
  if(al!==undefined){const ar=w._g?.el||w.q(`[data-seg-fb="${AL}"]`);if(!w._g?.isEditing&&!ed(ar)&&!ar?.querySelector?.(`[${NE}]`))w._g?w._g.set?.(+al):w._ambFb(+al);}
  if(w._c&&s[CW]!==undefined&&!ed(w._c.el))w._c.set?.(+s[CW]);
  const ae=D()?.activeElement;w.qa('[data-set]').forEach((c)=>{const f=c.dataset.set;if(s[f]!==undefined&&ae!==c&&!ed(c))c.value=''+s[f];});
  const ts=now();for(const[f,k]of TMRS){if(s[f]!==undefined)w._t[f]={left:pos(s[f]),at:ts};else delete w._t[f];T(k,formatTimer(w._lt(f)));}
  if(w.$('rawBox').open)w._raw();
 }
 _raw(){this.$('rawBody').innerHTML=Object.entries(this._sample).sort(([a],[b])=>a.localeCompare(b)).map(([k,v])=>`<tr><td>${esc(k)}</td><td>${esc(obj(v)?JSON.stringify(v):v)}</td></tr>`).join('');}
 saveState(){return{tab:this._tab,addr:this._a};}
 restoreState(st){if(!obj(st))return;if(typeof st.tab==='string')this._go(st.tab);if(typeof st.addr==='string'&&st.addr){this._a=norm(st.addr);if(this._m.has(this._a))this._sy();}}
 dispose(){this._d=true;clearInterval(this._i);this._i=0;for(const o of this._offs.splice(0))try{o();}catch{}this._s.clear();this._g=this._c=null;}
}

const inst=new WeakMap(),TTL='SOLIX C1000';
export function register(app,saved){
 if(!app)throw new Error('app required');if(inst.has(app))unregister(app);addCss();
 const b={win:null,saved:saved??null};inst.set(app,b);
 app.addWindow?.(WIN_ID,{title:TTL,short:TTL,group:'Anker'},(el)=>{
  const w=new SolixC1000Window(el,app,b.saved);b.win=w;b.saved=null;
  const off=app.ui?.registerHints?.(WIN_ID,()=>[['H/J/K/L','controls'],['←/→','tabs'],['Space',w._tab==='power'?'toggle/open/adjust':'toggle/open'],['0-9','timer min'],['Alt+HJKL','window']].map(([keys,label])=>({keys,label})));
  if(off)w._offs.push(off);return w;
 });
 return b;
}
export const unregister=(a)=>{const b=inst.get(a);if(!b)return;inst.delete(a);try{b.win?.dispose?.();}finally{a?.removeWindow?.(WIN_ID);delCss();}};
export const saveState=(a)=>{const b=inst.get(a);return b&&(b.win?b.win.saveState():b.saved);};
export const restoreState=(a,st)=>{const b=inst.get(a);if(b){if(b.win)b.win.restoreState(st);else b.saved=st;}};
