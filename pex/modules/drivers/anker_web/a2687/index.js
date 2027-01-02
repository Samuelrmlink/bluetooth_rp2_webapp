// Anker Prime 160W Charger (A2687) Lightweight PEX Window — zero external imports.
export const MIN_SHELL_API=1,UI_VERSION='1.1.0',WIN_ID='anker_a2687';
const SID='anker-a2687-pex-style',TMAX=86400,MODES=['AI Mode 2.0','Standard','Custom'],AC='aria-checked',NE='data-nav-editing';
const PSW=[1,2,3].map((n)=>[n,`c${n}_on`,`USB-C${n} Output`]),PTMR=[1,2,3].map((n)=>[n,`c${n}_timer_s`,`USB-C${n} Timer`]);
const SSW=[['gyroscope','Auto-Rotate'],['screensaver_enabled','Screensaver']];
let nCss=0;

function addCss(){
 nCss++;const d=globalThis.document;if(!d||d.getElementById(SID))return;
 const st=d.createElement('style');st.id=SID;
 st.textContent=`.p6{--b:1px solid var(--border);height:100%;overflow:auto;font-size:12px;background:var(--bg);color:var(--fg);&,& *{box-sizing:border-box}&,& main,.cd,& section{display:flex;flex-flow:column}& header,.nt,& main{flex-shrink:0}& header,.cd,& section,& details{background:var(--bg2,transparent)}& header{display:flex;flex-wrap:wrap;align-items:center;gap:6px;padding:5px 8px;border-bottom:var(--b)}& header button,& section button,.tmr-fb button{font:inherit;background:var(--bg);color:var(--fg);border:var(--b);border-radius:4px;padding:3px 6px;cursor:pointer}.tmr-fb button{padding:1px 5px;font-size:11px;min-width:22px}.pill{display:inline-flex;align-items:center;gap:5px;padding:2px 8px;border-radius:99px;border:var(--b);font-size:11px;max-width:100%}.dot{width:7px;height:7px;border-radius:50%;background:var(--dim);flex:0 0 auto}.pill.on .dot{background:#4fd07f}.pill.warn .dot{background:#e5c07b}.tot{font:600 12px monospace;padding:2px 7px;border-radius:4px;border:var(--b);background:var(--bg)}.sp{flex:1}.dim{font-size:10.5px;color:var(--dim)}.m{font-family:monospace}.nt{padding:4px 8px;font-size:11px;border-bottom:var(--b);&:empty{display:none}&.ok{color:#4fd07f}&.err{color:#e06c75}}.err{color:#e06c75}& main,.cd,& section{gap:6px}& main{padding:8px}.cds{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(195px,100%),1fr));gap:7px}.cd,& section,& details{border:var(--b);border-radius:6px;padding:6px 8px;min-width:0;max-width:100%}.cd[data-st="charging"]{border-color:#4fd07f8c}.cd[data-st="off"]{opacity:.75}.chd{display:flex;flex-wrap:wrap;align-items:center;gap:5px;min-width:0}.bd{font-size:10px;padding:1px 5px;border-radius:4px;border:var(--b);color:var(--dim);white-space:nowrap;&.chg{border-color:#4fd07f8c;color:#4fd07f}&.cbl{border-color:#61afef80;color:#7cc4fa}}.w{font:700 18px/1.1 monospace}& h4{margin:0;font-size:11.5px;border-bottom:var(--b);padding-bottom:3px}.r{display:flex;flex-wrap:wrap;align-items:center;justify-content:space-between;gap:5px;min-width:0;&>*{min-width:0;max-width:100%}&.off{opacity:.45}}.tmr-r{gap:4px 6px}.g{display:inline-flex;flex-wrap:wrap;align-items:center;gap:4px;max-width:100%}& input[type=range]{accent-color:#61afef;min-width:0;max-width:100%;flex:1 1 90px}& select,& input[type=number]{font:inherit;background:var(--bg);color:var(--fg);border:var(--b);border-radius:4px;padding:3px 6px;max-width:100%}& input[type=number]{width:54px}& summary{cursor:pointer;font-size:11px;color:var(--dim)}& table{width:100%;border-collapse:collapse;margin-top:4px;font:11px monospace}& td{padding:2px 4px;border-top:var(--b);word-break:break-all;&:first-child{color:var(--dim);width:44%}}[data-nav-editing]{outline:2px solid var(--accent,#56b4e9)!important;outline-offset:1px}}body[data-kbd] .p6 :focus-visible{outline:2px solid var(--green,#4fd07f);outline-offset:1px}`;
 d.head.appendChild(st);
}
const delCss=()=>{if((nCss=Math.max(0,nCss-1))===0)globalThis.document?.getElementById(SID)?.remove();};
const obj=(x)=>x&&typeof x==='object',esc=(s)=>String(s??'').replace(/[&<>"]/g,(c)=>`&#${c.charCodeAt(0)};`),norm=(a)=>String(a||'').trim().toUpperCase();
const pos=(v)=>Math.max(0,Math.round(+v||0)),cl=(v,m)=>Math.max(0,Math.min(m,v)),fn=(x)=>typeof x==='function',now=()=>Date.now();
const put=(s,n)=>s&&n&&(s.replaceChildren?s.replaceChildren(n):(s.innerHTML='',s.appendChild?.(n)));
const opts=(s)=>s.split(',').map((p)=>{const[v,t]=p.split(':');return`<option value="${esc(v)}">${esc(t)}</option>`;}).join('');
const swBtn=(f,l)=>`<span data-sw="${f}"><button type="button" class="ctl-switch" role="switch" ${AC}="false" aria-label="${esc(l)}" data-sw-fb="${f}">Off</button></span>`;
const swRow=(f,l)=>`<div class="r"><span>${l}</span>${swBtn(f,l)}</div>`,selRow=(f,l,s)=>`<div class="r"><span>${l}</span><select data-set="${f}">${opts(s)}</select></div>`;

export const matchesProduct=(c)=>String(c||'').toUpperCase()==='A2687';
export const mergeTelemetry=(p,ev)=>{if(!obj(ev))return p?{...p}:{};const{delta,full,seq,hb,...f}=ev;return delta===true?(hb===true?(p?{...p}:{}):{...(p||{}),...f}):{...f};};
export function customProblem({c1_w,c2_w,c3_w}){
 const ws=[c1_w,c2_w,c3_w].map(Number);
 for(const[i,w]of ws.entries())if(!Number.isInteger(w)||(w!==0&&(w<15||w>140)))return`C${i+1} must be 0 or 15–140 W`;
 const tot=ws.reduce((a,b)=>a+b,0);return tot>160?`${tot} W exceeds 160 W budget`:null;
}
export const totalOutputWatts=(s)=>!obj(s)?0:[1,2,3].reduce((a,n)=>{const v=Number(s[`c${n}_w`]??s[`c${n}_power`]?.watts??0);return Number.isFinite(v)?a+v:a;},0);
export const portState=(pwr,on)=>on===0||on===false?'off':!obj(pwr)?'idle':Number(pwr.watts)>0.05||Number(pwr.ma)>0?'charging':pwr.mv?'idle':'empty';
export const formatTimer=(sec)=>{const s=pos(sec),p=(n)=>(n<10?'0':'')+n;return`${p(s/3600|0)}:${p(s%3600/60|0)}:${p(s%60)}`;};
export async function sendSet(ws,device,field,value,sample=null){
 let f=field,v=value;
 if(f==='charging_protocol'&&+v===2){const cp=sample?.custom_power||{},m=+sample?.custom_mode_number;f='custom_mode';v={mode:m>=1&&m<=254?m:1,auto_exit:cp.auto_exit?1:0,c1_w:cp.c1_w??0,c2_w:cp.c2_w??0,c3_w:cp.c3_w??0};}
 const r=await ws.call('anker.set',{device,field:f,value:v});if(r?.error)throw new Error(r.message||r.error);return r;
}

export class Prime160Window{
 constructor(el,app,sv=null){
  const M=()=>new Map();
  Object.assign(this,{el,app,ws:app.ws,_offs:[],_disposed:false,_addr:sv?.addr?norm(sv.addr):'',_devices:M(),_devKey:'',_sample:{},_customDirty:false,_customAutoVal:false,_resyncAt:0,_s:M(),_tm:M(),_t:{},_p:M(),_autoSw:null});
  this._tickId=setInterval(()=>this._tick(),1e3);this._tickId.unref?.();
  this._render();this._mount();this._wire();this._snap();
 }
 $(k){return this.el.querySelector(`[data-k="${k}"]`);}q(s){return this.el.querySelector(s);}t(k,v){const e=this.$(k);if(e)e.textContent=v;}

 _render(){
  const cards=[1,2,3].map((n)=>
   `<div class="cd" tabindex="0" aria-label="USB-C${n}" data-k="cd${n}" data-st="idle">`+
   `<div class="chd"><strong>USB-C${n}</strong><span class="bd" data-k="st${n}">—</span><span class="sp"></span><span class="bd cbl" data-k="cbl${n}">—</span></div>`+
   `<div class="w" data-k="w${n}">— W</div><div class="dim m" data-k="va${n}">— V · — A</div>`+
   `<div class="r"><span>Output</span>${swBtn(`c${n}_on`,`USB-C${n} Output`)}</div>`+
   `<div class="r tmr-r off" data-tr="c${n}_timer_s"><span class="dim">Timer</span><span data-tmr="c${n}_timer_s"><span class="g tmr-fb">`+
   `<button type="button" data-tf="c${n}_timer_s" data-tstep="-900" aria-label="Decrease USB-C${n} Timer">−</button>`+
   `<strong class="m" data-k="tr${n}">00:00:00</strong>`+
   `<button type="button" data-tf="c${n}_timer_s" data-tstep="900" aria-label="Increase USB-C${n} Timer">+</button>`+
   `<button type="button" data-tf="c${n}_timer_s" data-tstep="0" aria-label="Clear USB-C${n} Timer">×</button></span></span></div></div>`
  ).join('');
  const cw=[1,2,3].map((n)=>`<div class="r"><span>C${n}</span><span class="g"><input type="range" min="0" max="140" step="5" data-cwr="${n}"><input type="number" min="0" max="140" data-cwn="${n}"><span class="dim">W</span></span></div>`).join('');
  this.el.innerHTML=
   `<div class="p6"><header><span class="pill" data-k="pill"><span class="dot"></span><span data-k="pillTxt">Waiting…</span></span>`+
   `<select data-k="devSel" hidden></select><span class="dim" data-k="devAddr"></span><span class="sp"></span>`+
   `<span class="tot" data-k="totW">0.0 W / 160 W</span><button type="button" data-act="snap">Refresh</button></header>`+
   `<div class="nt" data-k="note"></div><main><div class="cds">${cards}</div>`+
   `<section><h4>Display &amp; Settings</h4>`+
   `<div class="r"><span>Brightness (<strong data-k="blVal">—</strong>)</span><input type="range" min="25" max="100" step="5" data-k="blSlider"></div>`+
   `${selRow('screen_off','Screen Off','30s:30 s,1min:1 min,5min:5 min,30min:30 min,12h:12 h')}`+
   `${selRow('direction','Rotation','up:Up,left:Left,down:Down,right:Right')}${swRow('gyroscope','Auto-Rotate')}`+
   `${selRow('language','Language','en:English,zh:Chinese,ja:Japanese,de:German')}${swRow('screensaver_enabled','Screensaver')}`+
   `<div class="r"><span>Error Code</span><strong data-k="errCode">—</strong></div></section>`+
   `<section><h4>Power Mode &amp; Allocation</h4>`+
   `<div class="r"><span>Charging Mode</span><select data-k="modeSel">${opts('0:AI Mode 2.0,1:Standard,2:Custom')}</select></div>`+
   `<div class="r" data-k="fixedRow" hidden><span>Fixed Allocation</span><select data-set="fixed_allocation">${opts('c1_priority:C1 port priority,laptop_mode:Dual-laptop')}</select></div>`+
   `<div class="dim" data-k="modeNote"></div></section>`+
   `<section data-k="customBox" hidden><h4>Custom Allocation (0 or 15–140 W, max 160 W)</h4>${cw}`+
   `<div class="r"><span data-k="customTot">Total 0 W / 160 W</span><span class="g"><span>Auto-exit</span>${swBtn('custom_auto','Auto-exit')}</span></div>`+
   `<div class="r"><span class="dim">Active profile</span><button type="button" data-act="applyCustom">Apply</button></div></section>`+
   `<details data-k="rawBox"><summary>Raw Telemetry (<span data-k="rawCnt">0</span>)</summary><table><tbody data-k="rawBody"></tbody></table></details></main></div>`;
 }

 _mount(){
  const u=this.app?.ui,use=(sel,c)=>{put(this.q(sel),c?.el);fn(c?.destroy)&&this._offs.push(()=>c.destroy());return c;};
  if(fn(u?.createSwitch)){
   for(const[n,f,l]of PSW)this._s.set(f,use(`[data-sw="${f}"]`,u.createSwitch({variant:'inset',size:'sm',showLabel:false,ariaLabel:l,onChange:(x)=>this._togglePort(n,x?1:0)})));
   for(const[f,l]of SSW)this._s.set(f,use(`[data-sw="${f}"]`,u.createSwitch({variant:'track',size:'sm',showLabel:false,ariaLabel:l,onChange:(x)=>this._write(f,x?1:0)})));
   this._autoSw=use('[data-sw="custom_auto"]',u.createSwitch({variant:'track',size:'sm',showLabel:false,ariaLabel:'Auto-exit',onChange:(x)=>{this._customAutoVal=!!x;this._customDirty=true;}}));
  }
  if(fn(u?.createTimer))for(const[,f,l]of PTMR)this._tm.set(f,use(`[data-tmr="${f}"]`,u.createTimer({variant:'mini',min:0,max:TMAX,step:900,coarseStep:3600,disabled:true,ariaLabel:l,onChange:(v)=>this._write(f,v),onInvalid:(r,y)=>this._note(y==='max'?'Max 24:00:00.':`Invalid "${r}".`,'err')})));
 }

 _ask(o,ok){if(fn(this.app?.ui?.confirm))return void this.app.ui.confirm(o).then((r)=>r?ok():this._sync());if(fn(globalThis.confirm)&&!globalThis.confirm(o.message))return this._sync();ok();}
 _togglePort(n,v){return v===0?this._ask({title:`Turn Off USB-C${n}`,message:`Turn off USB-C${n}?`,ok:'Turn Off',danger:true},()=>this._write(`c${n}_on`,0)):this._write(`c${n}_on`,1);}

 _wire(){
  const on=(e,f)=>this.el.addEventListener(e,f);
  on('click',(e)=>{
   const t=e.target,d=t?.dataset;
   if(d?.act==='snap')return this._snap();
   if(d?.act==='applyCustom'){const v=this._readCustom();if(!customProblem(v)){this._customDirty=false;this._write('custom_mode',v);}return;}
   if(d?.tf&&d?.tstep!=null){const st=+d.tstep;return this._write(d.tf,st?cl(this._lt(d.tf)+st,TMAX):0);}
   const sb=t?.closest?.('[data-sw-fb]')||(d?.swFb&&t);
   if(sb){
    const f=sb.dataset.swFb,nx=sb.getAttribute?.(AC)==='true'?0:1;
    if(f==='custom_auto'){this._customAutoVal=!!nx;this._customDirty=true;sb.setAttribute?.(AC,''+!!nx);sb.textContent=nx?'On':'Off';return;}
    const pm=/^c([1-3])_on$/.exec(f);return pm?this._togglePort(+pm[1],nx):this._write(f,nx);
   }
  });
  on('input',(e)=>{
   const el=e.target,d=el.dataset;
   if(d?.k==='blSlider')return this.t('blVal',`${el.value}%`);
   if(d?.cwr||d?.cwn){this.q(d.cwr?`[data-cwn="${d.cwr}"]`:`[data-cwr="${d.cwn}"]`).value=el.value;this._customDirty=true;this._updateCustom();}
  });
  on('keydown',(e)=>{
   if(e.altKey||e.ctrlKey||e.metaKey)return;
   const t=e.target,c=e.code||e.key||'';
   if(t?.classList?.contains?.('cd')&&(c==='Space'||c==='Enter'||e.key===' ')){const sw=t.querySelector?.('[role="switch"]');if(sw){e.preventDefault();e.stopPropagation();sw.focus?.({preventScroll:true});}}
   else if(c==='Enter'&&t?.dataset?.cwn){const v=this._readCustom();if(!customProblem(v)){e.preventDefault();this._customDirty=false;this._write('custom_mode',v);}}
  });
  on('change',(e)=>{
   const el=e.target,d=el.dataset;
   if(d?.k==='devSel'){this._addr=norm(el.value);this._customDirty=false;this._p.clear();return this._sync();}
   if(d?.k==='blSlider')return this._write('backlight_pct',+el.value);
   if(d?.k==='modeSel'){const to=+el.value;if(this._sample.charging_protocol!=null&&+this._sample.charging_protocol===to)return;return this._ask({title:'Switch Charging Mode',message:`Switch mode to ${MODES[to]||to}?`,ok:'Switch'},()=>this._write('charging_protocol',to));}
   if(d?.set)return this._write(d.set,el.value);
  });
  this.$('rawBox')?.addEventListener('toggle',()=>{if(this.$('rawBox').open)this._renderRaw();});
  const sub=(t,f)=>{const o=this.ws?.on?.(t,f);if(fn(o))this._offs.push(o);};
  sub('profile.anker.telemetry',(ev)=>this._onTelemetry(ev));
  sub('profile.anker.gone',(ev)=>{const a=norm(ev?.addr),r=a&&this._devices.get(a);if(!this._disposed&&r){r.online=false;if(this._addr===a)this._sync();}});
  sub('_open',()=>this._snap());
 }

 _snap(){if(!this._disposed)this.ws?.call?.('anker.snapshot')?.catch?.(()=>{});}
 _onTelemetry(ev){
  if(this._disposed||!obj(ev))return;
  const addr=norm(ev.addr);if(!addr)return;
  const prev=this._devices.get(addr);
  if((!prev&&!matchesProduct(ev.product_code))||(ev.product_code&&!matchesProduct(ev.product_code)))return;
  const hf=!!prev?.hasFull;this._devices.set(addr,{sample:mergeTelemetry(prev?.sample,ev),online:true,hasFull:ev.delta===true?hf:true});
  if(ev.delta===true&&!hf&&now()-this._resyncAt>2e3){this._resyncAt=now();this._snap();}
  if(!this._addr||!this._devices.has(this._addr))this._addr=addr;
  const se=this.$('devSel'),as=[...this._devices.keys()],dk=as.join(',');se.hidden=as.length<=1;
  if(as.length>1){if(dk!==this._devKey){this._devKey=dk;se.innerHTML=as.map((a)=>`<option value="${esc(a)}">Prime 160W · ${esc(a)}</option>`).join('');}if(globalThis.document?.activeElement!==se)se.value=this._addr;}
  if(this._addr===addr)this._sync();
 }

 _note(m,k=''){const e=this.$('note');if(e){e.textContent=m||'';e.className='nt'+(k?` ${k}`:'');}}
 _portRem(s,n){const ctl=s?.[`c${n}_control`],r=s?.[`c${n}_timer_remain_s`];if(r!==undefined)return pos(r);if(obj(ctl))return ctl.countdown_active?pos(ctl.countdown_remain_s):0;const v=s?.[`c${n}_timer_s`];return v!==undefined?pos(v):undefined;}
 _lt(f){const r=this._t[f];if(r)return Math.max(0,r.left-((now()-r.at)/1e3|0));const n=/^c([1-3])_timer_s$/.exec(f)?.[1];return n?pos(this._portRem(this._sample,+n)):0;}
 _ct(f){return this._s.get(f)||this._tm.get(f)||null;}
 _pd(f,s){
  const p=this._p.get(f),c=this._ct(f);if(!p){c?.setPending?.(false);return false;}
  const tm=/^c([1-3])_timer_s$/.exec(f);
  const hit=tm?((s[f]!==undefined&&pos(s[f])===pos(p.v))||(()=>{const rem=this._portRem(s,+tm[1]);return rem!==undefined&&Math.abs(rem-pos(p.v))<=25;})()):(s[f]!==undefined&&String(s[f])===String(p.v));
  if(hit||now()>p.e){this._p.delete(f);c?.setPending?.(false);return false;}
  c?.setPending?.(true);return true;
 }
 _tick(){
  if(this._disposed)return;
  for(const[n,f]of PTMR){const tm=this._tm.get(f);if(tm)tm.tick?.();else if(this._t[f])this.t(`tr${n}`,formatTimer(this._lt(f)));}
  let ex=false;for(const[f,p]of this._p)if(now()>p.e){this._p.delete(f);ex=true;}if(ex)this._sync();
 }
 async _write(field,value){
  if(!this._addr)return this._note('No Prime 160W connected.','err');
  const isTmr=/^c[1-3]_timer_s$/.test(field);
  this._p.set(field,{v:value,e:now()+8e3});this._ct(field)?.setPending?.(true);this._note(`Sending ${field}…`);
  try{
   await sendSet(this.ws,this._addr,field,value,this._sample);
   if(this._p.get(field)?.v===value)this._p.get(field).e=now()+8e3;
   if(isTmr){const tv=cl(pos(value),TMAX);this._t[field]={left:tv,at:now()};this._tm.get(field)?.set?.(tv);this._tick();}
   this._note(`Sent ${field}`,'ok');
  }catch(e){if(this._p.get(field)?.v===value)this._p.delete(field);this._note(`${field}: ${e?.message||e}`,'err');this._sync();}
 }
 _readCustom(){const w=(n)=>+this.q(`[data-cwn="${n}"]`).value,m=+this._sample?.custom_mode_number;return{mode:m>=1&&m<=254?m:1,auto_exit:this._customAutoVal?1:0,c1_w:w(1),c2_w:w(2),c3_w:w(3)};}
 _updateCustom(){const v=this._readCustom(),tot=v.c1_w+v.c2_w+v.c3_w,prob=customProblem(v),el=this.$('customTot');el.textContent=`Total ${tot} W / 160 W${prob?` — ${prob}`:''}`;el.className=prob?'err':'';const btn=this.q('[data-act="applyCustom"]');if(btn)btn.disabled=!!prob;}
 _setSw(f,on){const c=this._s.get(f);if(c)c.set?.(on);else{const b=this.q(`[data-sw-fb="${f}"]`);if(b){b.setAttribute?.(AC,''+on);b.textContent=on?'On':'Off';}}}

 _sync(){
  const rec=this._devices.get(this._addr),s=rec?.sample||{},ae=globalThis.document?.activeElement,busy=(c)=>ae===c||c?.hasAttribute?.(NE),ts=now();
  this._sample=s;this.$('pill').className=!rec?'pill':rec.online?'pill on':'pill warn';
  this.t('pillTxt',!rec?'Waiting…':rec.online?'Prime 160W Live':'Offline');this.t('devAddr',this._addr||'');
  this.t('totW',`${totalOutputWatts(s).toFixed(1)} W / 160 W`);
  for(const n of[1,2,3]){
   const pwr=s[`c${n}_power`],ctl=s[`c${n}_control`],on=s[`c${n}_on`]??(ctl?(ctl.on?1:0):undefined),st=portState(pwr,on);
   this.$(`cd${n}`).dataset.st=st;const se=this.$(`st${n}`);se.textContent=st;se.className='bd'+(st==='charging'?' chg':'');
   this.t(`cbl${n}`,!ctl?.cable?'—':ctl.cable==='none'?'no cable':`${ctl.cable} cable`);
   const w=s[`c${n}_w`]??pwr?.watts;this.t(`w${n}`,w!=null?`${(+w).toFixed(1)} W`:'— W');
   this.t(`va${n}`,pwr&&(pwr.mv||pwr.ma)?`${(pwr.mv/1e3).toFixed(2)} V · ${(pwr.ma/1e3).toFixed(2)} A`:'0.00 V · 0.00 A');
   const swf=`c${n}_on`;if(!this._pd(swf,s)&&on!==undefined)this._setSw(swf,!!+on);
   const tf=`c${n}_timer_s`,tm=this._tm.get(tf),dis=on===undefined?!rec:!+on;
   tm?.setDisabled?.(dis);this.q(`[data-tr="${tf}"]`)?.classList?.toggle?.('off',dis);
   if(!this._pd(tf,s)){
    const rem=this._portRem(s,n);
    if(rem!==undefined){this._t[tf]={left:rem,at:ts};if(tm){if(!tm.isEditing&&!tm.el?.hasAttribute?.(NE))tm.set?.(rem);}else this.t(`tr${n}`,formatTimer(rem));}
    else{delete this._t[tf];if(!tm)this.t(`tr${n}`,formatTimer(this._lt(tf)));}
   }
  }
  const mode=s.charging_protocol,ms=this.$('modeSel');
  if(mode!=null&&!this._pd('charging_protocol',s)&&!busy(ms))ms.value=''+mode;
  this.$('fixedRow').hidden=+mode!==1;this.$('customBox').hidden=+mode!==2;
  this.t('modeNote',mode==null?'':+mode===0?'AI shares 160 W dynamically.':+mode===1?'Standard uses fixed allocation.':`Custom profile #${s.custom_mode_number??1}.`);
  if(obj(s.custom_power)&&!this._customDirty){
   for(const n of[1,2,3]){const w=s.custom_power[`c${n}_w`];if(w!=null){const r=this.q(`[data-cwr="${n}"]`),num=this.q(`[data-cwn="${n}"]`);if(!busy(r))r.value=''+w;if(!busy(num))num.value=''+w;}}
   this._customAutoVal=!!s.custom_power.auto_exit;
   if(this._autoSw)this._autoSw.set?.(this._customAutoVal);
   else{const b=this.q('[data-sw-fb="custom_auto"]');if(b){b.setAttribute?.(AC,''+this._customAutoVal);b.textContent=this._customAutoVal?'On':'Off';}}
   this._updateCustom();
  }
  if(s.backlight_pct!=null&&!this._pd('backlight_pct',s)){const bl=this.$('blSlider');if(!busy(bl))bl.value=''+s.backlight_pct;this.t('blVal',`${s.backlight_pct}%`);}
  for(const[f]of SSW)if(!this._pd(f,s)&&s[f]!==undefined)this._setSw(f,!!+s[f]);
  this.el.querySelectorAll('[data-set]').forEach((c)=>{const f=c.dataset.set;if(s[f]!==undefined&&!this._pd(f,s)&&!busy(c))c.value=''+s[f];});
  const err=s.error_code;this.t('errCode',err==null?'—':+err===0?'0 (OK)':`0x${(+err).toString(16)}`);
  this.t('rawCnt',''+Object.keys(s).length);if(this.$('rawBox').open)this._renderRaw();
 }
 _renderRaw(){this.$('rawBody').innerHTML=Object.entries(this._sample).sort(([a],[b])=>a.localeCompare(b)).map(([k,v])=>`<tr><td>${esc(k)}</td><td>${esc(obj(v)?JSON.stringify(v):v)}</td></tr>`).join('');}
 saveState(){return{addr:this._addr};}
 restoreState(st){if(obj(st)&&typeof st.addr==='string'&&st.addr){this._addr=norm(st.addr);this._customDirty=false;if(this._devices.has(this._addr))this._sync();}}
 dispose(){this._disposed=true;clearInterval(this._tickId);this._tickId=0;for(const o of this._offs.splice(0))try{o();}catch{}this._s.clear();this._tm.clear();this._p.clear();this._autoSw=null;}
}

const instances=new WeakMap();
export function register(app,savedState){
 if(!app)throw new Error('anker_a2687 register(app): app is required');
 if(instances.has(app))unregister(app);
 addCss();const box={win:null,saved:savedState??null};instances.set(app,box);
 app.addWindow?.(WIN_ID,{title:'Prime 160W',short:'Prime 160W',group:'Anker'},(el)=>{
  const win=new Prime160Window(el,app,box.saved);box.win=win;box.saved=null;
  const off=app.ui?.registerHints?.(WIN_ID,()=>[{keys:'H/J/K/L',label:'ports & controls'},{keys:'Space',label:'toggle/open/adjust'},{keys:'0-9',label:'timer/watts'},{keys:'Alt+HJKL',label:'window'}]);
  if(off)win._offs.push(off);return win;
 });
 return box;
}
export function unregister(app){const b=instances.get(app);if(!b)return;instances.delete(app);try{b.win?.dispose?.();}finally{app?.removeWindow?.(WIN_ID);delCss();}}
export const saveState=(app)=>{const b=instances.get(app);return b?(b.win?b.win.saveState():b.saved):undefined;};
export const restoreState=(app,st)=>{const b=instances.get(app);if(b){if(b.win)b.win.restoreState(st);else b.saved=st;}};
