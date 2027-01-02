export const MIN_SHELL_API=1,UI_VERSION='1.1.0',WIN_ID='anker_a1761';
const SID='c1-pex-css',TMAX=86400,AL='ambient_light',ALB='Ambient Light',CW='ac_charge_power_w',AC='aria-checked',NE='data-nav-editing',D=()=>globalThis.document,CODES=/^A17(61|53|70|71)$/i,Q=(e,s)=>e?.querySelector?.(s);
const AC_OFF='Switch AC outlet OFF? Everything plugged into it loses power, including this gateway if powered by the C1000.';
const CHG_W=Array.from({length:25},(_,i)=>`${100+i*50}:${100+i*50} W`).join(',');
const sp=(s)=>s.split(',').map((p)=>p.split(':')),tgl=(e,c,v)=>e?.classList?.toggle?.(c,v);
const SW=sp('ac_output_enabled:AC Output,car_output_enabled:12v Output,screen_enabled:Display,ultra_fast_charging:Ultra-Fast Charging,car_power_saving:Car Power Saving,smart_ac_output:Smart AC Output,output_port_memory:Output Port Memory');
const AMB=['Off','Low','Mid','High','SOS'].map((label,value)=>value===4?{value,label,tone:'danger'}:{value,label});
const TMRS=[['ac_countdown_s','acTmr','AC Timer',SW[0][0]],['car_countdown_s','dcTmr','12v Timer',SW[1][0]]],ACF=TMRS[0][0],DCF=TMRS[1][0],STEPS=[[-900,'−15m'],[900,'+15m'],[3600,'+1h'],[0,'×']];
let nCss=0;

function addCss(){
 nCss++;const d=D();if(!d||d.getElementById(SID))return;
 const st=d.createElement('style'),F='& select,& input,& header button,.g button',C='.st,& section,& details';st.id=SID;
 st.textContent=`.c1{--b:1px solid var(--border);--g:#4fd07f;--r:#e06c75;height:100%;overflow:auto;font-size:12px;&,& *{box-sizing:border-box}&,& main,.p.on,& section,.st{display:flex;flex-flow:column}.hb,.hdr,.nt,& main{flex-shrink:0}.hb,.hdr,& section,& details{background:var(--bg2)}.hb,.r,.g,.sv,.pill{display:flex;align-items:center}.hb,.r,.g,.seg{flex-wrap:wrap}.hb,.r{gap:6px}.g,.sv,& nav{gap:4px}.hb,.hdr,.nt,& h4{border-bottom:var(--b)}.hb{padding:5px 8px}.r{justify-content:space-between;min-width:0;&>*{min-width:0;max-width:100%}&.off{opacity:.45}}& nav{padding-bottom:0;& button{padding:4px 10px;border:1px solid #0000;border-bottom:0;border-radius:4px 4px 0 0;color:var(--dim);&.on{border-color:var(--border)}}}& nav button,.sb{background:none}.tr{overflow:hidden}&,.st,& nav button.on,${F}{background:var(--bg);color:var(--fg)}& nav button.on,.sb[aria-checked=true]{font-weight:600}.pill,.seg,.sth,.sb{border-radius:16px}.pill,.sb{padding:2px 8px}.pill,.nt,& summary{font-size:11px}.pill,${C},.seg,${F}{border:var(--b)}.pill{gap:5px}.dot{width:7px;height:7px;border-radius:50%;background:var(--dim)}.pill.on .dot,.fl{background:var(--g)}.pill.warn .dot,.fl.mid{background:#e5c07b}.sp,.sb{flex:1}.dim,.sb,& summary,& td:first-child{color:var(--dim)}.dim{font-size:10.5px}.hdr{display:grid;grid-template-columns:repeat(auto-fit,minmax(min(112px,100%),1fr));gap:6px;padding:7px 8px}${C}{border-radius:6px;padding:6px 8px;min-width:0;max-width:100%}.st{gap:2px;&.is-charging{border-color:#4fd07f8c}}.v{font:600 15px monospace}.bolt{animation:c1p 2s infinite}.bolt,.nt.ok{color:var(--g)}.bolt[hidden],.nt:empty,.p{display:none}.tr{height:5px;border-radius:3px;background:#8884}.fl{height:100%;&.low{background:var(--r)}&.is-charging{box-shadow:0 0 5px var(--g)}}.nt{padding:4px 8px}.nt.err,.sb[data-seg-tone=danger][aria-checked=true]{color:var(--r)}& main,.p.on,& section{gap:7px}& main{padding:8px}& h4{margin:0;font-size:11.5px;padding-bottom:3px}& button,& summary{cursor:pointer}${F},.sb{font:inherit}${F}{border-radius:4px;padding:3px 6px;max-width:100%}& input{width:54px}.seg,.sb{position:relative}.seg{display:inline-flex;max-width:100%;padding:2px;background:#8882;&[data-tone=danger] .sth{background:#e06c7552}}.sth{position:absolute;inset:2px auto 2px 2px;background:#56b4e938;transition:.18s;pointer-events:none}.sb{z-index:1;border:0;&[aria-checked=true]{color:var(--fg)}}& table{width:100%;border-collapse:collapse;margin:4px 0 0;font:11px monospace}& td{padding:2px 4px;border-top:var(--b);word-break:break-all;&:first-child{width:44%}}[data-nav-editing]{outline:2px solid var(--accent,#56b4e9)!important;outline-offset:1px}}@keyframes c1p{50%{opacity:.45}}body[data-kbd] .c1 :focus-visible{outline:2px solid var(--green,#4fd07f);outline-offset:1px}`;
 d.head.appendChild(st);
}
const delCss=()=>{if((nCss=Math.max(0,nCss-1))===0)D()?.getElementById(SID)?.remove();};

const obj=(x)=>x&&typeof x==='object',pos=(v)=>Math.max(0,Math.round(+v||0)),cl=(v,m)=>Math.max(0,Math.min(m,v)),fn=(x)=>typeof x==='function',sa=(e,k,v)=>e.setAttribute?.(k,v),ed=(e)=>e?.hasAttribute?.(NE),now=()=>Date.now();
export const matchesProduct=(c)=>CODES.test(c||'');
export const batteryMode=(s)=>{if(!obj(s))return'idle';const t=+s.bms_state_major,i=+s.total_input_power_w||0,o=+s.total_output_power_w||0;return t===1||i>o?'charging':t===2||o>i?'discharging':'idle';};
export const isCharging=(s)=>batteryMode(s)==='charging';
export const formatTemp=(c,s)=>c==null||c===''?'—':isFinite(+c)?+s?.temp_unit===1?`${Math.round(+c*9/5+32)} °F`:`${+c} °C`:String(c);
export const formatTimer=(sec)=>{const s=pos(sec),p=(n)=>(n<10?'0':'')+n;return`${p(s/3600|0)}:${p(s%3600/60|0)}:${p(s%60)}`;};
export const mergeTelemetry=(p,ev)=>{if(!obj(ev))return{...p};const{delta,full,seq,hb,...f}=ev;return delta===true?hb===true?{...p}:{...p,...f}:f;};
export const sendSet=async(ws,device,field,value)=>{const r=await ws.call('anker.set',{device,field,value});if(r?.error)throw new Error(r.message||r.error);return r;};

const esc=(s)=>String(s??'').replace(/[&<>"]/g,(c)=>`&#${c.charCodeAt(0)};`),norm=(a)=>String(a||'').trim().toUpperCase(),put=(s,n)=>{s&&n&&(s.replaceChildren?s.replaceChildren(n):(s.innerHTML='',s.appendChild?.(n)));};
const step=(ls,t,c)=>{const i=ls.indexOf(t),d={ArrowRight:1,KeyL:1,ArrowLeft:-1,KeyH:-1}[c];return d?(i+d+ls.length)%ls.length:c==='Home'?0:c==='End'?ls.length-1:-1;};
const B=(a,t)=>`<button type=button ${a}>${t}</button>`,row=(l,c,a='')=>`<div class=r${a}><span>${l}</span>${c}</div>`,sec=(h,b)=>`<section><h4>${h}</h4>${b}</section>`,dm=(k,t='')=>`<span class=dim data-k=${k}>${t}</span>`,K=(k,t='')=>`<span data-k=${k}>${t}</span>`;
const sws=(a,b)=>SW.slice(a,b).map(([f,l])=>row(l,`<span data-sw="${f}">${B(`class=ctl-switch role="switch" ${AC}="false" aria-label="${l}" data-sw-fb="${f}"`,'Off')}</span>`)).join('');
const selBox=(f,s)=>`<select data-set="${f}">${sp(s).map(([v,t])=>`<option value="${esc(v)}">${esc(t)}</option>`).join('')}</select>`,sel=(f,l,s)=>row(l,selBox(f,s));
const ambSeg=()=>row(ALB,`<span data-seg="${AL}"><div class="seg" role="radiogroup" aria-label="${ALB}" data-seg-fb="${AL}"><span class="sth" data-k="at"></span>${AMB.map((o,i)=>B(`class="sb" role="radio" ${AC}="${!i}" tabindex="${i?-1:0}" data-seg-opt="${o.value}"${o.tone?` data-seg-tone="${o.tone}"`:''}`,o.label)).join('')}</div></span>`);
const card=(l,k,ex,lk)=>`<div class=st><span class=dim${lk?` data-k="${lk}"`:''}>${l}</span><span class=v data-k="${k}">—</span>${ex}</div>`;
const tmr=(f,l,kv,ki)=>row(l,`<span data-tmr="${f}"><span class=g><strong data-k=${kv}>00:00:00</strong>${STEPS.map(([d,lb])=>B(`data-tf="${f}" data-tstep="${d}"`,lb)).join('')}<input type=number min=1 max=1440 placeholder=min data-k=${ki}>${B(`data-ts="${f}" data-ti=${ki}`,'Set')}</span></span>`,` data-tr="${f}"`);
const tab=(id,on,t)=>B(`role="tab" tabindex="0" aria-selected="${on}" data-tab="${id}"`,t),pn=(id,b)=>`<div class=p role="tabpanel" data-pane="${id}">${b}</div>`;
const BOLT='<svg class=bolt data-k="chgBolt" viewBox="0 0 16 16" width=14 height=14 hidden><path fill=currentColor d="M9.5 1 3 9h4.5l-1 6L13 7H8.5z"/></svg>';

export class SolixC1000Window{
 constructor(el,app,sv=null){
  const M=()=>new Map();
  Object.assign(this,{el,app,ws:app.ws,_offs:[],_d:0,_tab:sv?.tab==='settings'?'settings':'power',_a:sv?.addr?norm(sv.addr):'',_m:M(),_k:'',_sample:{},_t:{},_r:0,_s:M(),_tm:M(),_p:M(),_g:null,_c:null});
  this._i=setInterval(()=>this._tick(),1e3);this._i.unref?.();
  this._render();this._mount();this._wire();this._go(this._tab);this._sn();
 }
 q(s){return Q(this.el,s);}qa(s){return this.el.querySelectorAll(s);}$(k){return this.q(`[data-k="${k}"]`);}t(k,v){const e=this.$(k);if(e)e.textContent=v;}
 _render(){
  const hdr=`<div class=st data-k=socCard><span class=dim>Battery</span><span class="v sv">${K('soc','—')}${BOLT}</span><div class=tr><div class=fl data-k=socBar style=width:0%></div></div></div>`+card('Remaining','rem',dm('temp','Temp —'),'remLbl')+card('Total Input','inW',dm('inSub','AC — · DC —'))+card('Total Output','outW',dm('outSub','AC —'));
  const p1=sec('Outputs & Display',sws(0,1)+tmr(ACF,'AC Timer','acTmr','acIn')+sws(1,2)+tmr(DCF,'12v Timer','dcTmr','dcIn')+sws(2,3)+ambSeg())+sec('AC Charging',row('AC Charge Limit',`<span data-step="${CW}">${selBox(CW,CHG_W)}</span>`)+sws(3,4));
  const p2=sec('Timeouts & Display',sel('device_timeout_min','Device Auto-Off','0:Never,30:30 min,60:1 h,120:2 h,240:4 h,360:6 h,720:12 h,1440:24 h')+sel('screen_timeout_s','Screen Auto-Off','20:20 s,30:30 s,60:1 min,300:5 min,1800:30 min')+sel('lcd_brightness','Screen Brightness','1:Low,2:Mid,3:High')+sel('temp_unit','Temp Unit','0:°C,1:°F'))+sec('Power Behavior',sws(4,7));
  this.el.innerHTML=`<div class=c1><header class=hb><span class=pill data-k=pl><span class=dot></span>${K('pt','Waiting…')}</span><select data-k=ds hidden></select>${dm('da')}<span class=sp></span>${B('data-act=snap','Refresh')}</header><div class=hdr>${hdr}</div><nav class=hb role="tablist">${tab('power',1,'Outputs &amp; Charging')}${tab('settings',0,'Settings')}</nav><div class=nt data-k=nt></div><main>${pn('power',p1)}${pn('settings',p2)}<details data-k=rb><summary>Raw Telemetry (${K('rc','0')})</summary><table><tbody data-k=ry></tbody></table></details></main></div>`;
 }
 _mount(){
  const w=this,u=w.app?.ui,use=(sel,c)=>{put(w.q(sel),c?.el);c?.destroy&&w._offs.push(()=>c.destroy());return c;};
  if(fn(u?.createSwitch))SW.forEach(([f,l],i)=>{const v=i<2?'inset':i===2?'pill':'track';w._s.set(f,use(`[data-sw="${f}"]`,u.createSwitch({variant:v,size:i<3?'md':'sm',showLabel:v==='pill',ariaLabel:l,onChange:(x)=>w._tog(f,x?1:0)})));});
  if(fn(u?.createSegmented))w._g=use(`[data-seg="${AL}"]`,u.createSegmented({style:'pill',ariaLabel:ALB,options:AMB,value:0,onChange:(v)=>w._w(AL,+v)}));else w._ambFb(0);
  if(fn(u?.createStepper))w._c=use(`[data-step="${CW}"]`,u.createStepper({min:100,max:1300,step:50,unit:'W',ariaLabel:'AC Charge Limit',onChange:(v)=>w._w(CW,+v)}));
  if(fn(u?.createTimer))for(const[f,,l]of TMRS)w._tm.set(f,use(`[data-tmr="${f}"]`,u.createTimer({max:TMAX,disabled:1,ariaLabel:l,onChange:(v)=>w._w(f,v),onInvalid:(r,y)=>w._n(y==='max'?'Max 24:00:00.':`Invalid "${r}".`,'err')})));
 }
 _ambFb(v){
  const w=this,i=Math.max(0,AMB.findIndex((o)=>o.value===+v)),o=AMB[i],g=w.q(`[data-seg-fb="${AL}"]`),th=w.$('at');
  if(g){o.tone?sa(g,'data-tone',o.tone):g.removeAttribute?.('data-tone');if(g.dataset)g.dataset.tone=o.tone||'';}
  if(th?.style){th.style.width=`calc((100% - 4px)/${AMB.length})`;th.style.transform=`translateX(${i*100}%)`;}
  w.qa('[data-seg-opt]').forEach((b)=>{const on=+b.dataset?.segOpt===o.value;sa(b,AC,''+on);sa(b,'tabindex',on?'0':'-1');});
 }
 _tog(f,v){
  const w=this;
  if(f===SW[0][0]&&v===0){
   const cf=w.app?.ui?.confirm,gc=globalThis.confirm;
   if(fn(cf))return void cf({title:'AC Output Off',message:AC_OFF,ok:'Turn Off',danger:1}).then((ok)=>ok?w._w(f,v):w._sy());
   if(fn(gc)&&!gc(AC_OFF))return w._sy();
  }
  w._w(f,v);
 }
 _wire(){
  const w=this,on=(e,f)=>w.el.addEventListener(e,f),setT=(f,r)=>!(+r>=1&&+r<=1440)?w._n('Enter 1–1440 min.','err'):w._w(f,Math.round(+r*60)),amb=(v)=>{w._ambFb(v);w._w(AL,v);};
  on('click',(e)=>{
   const t=e.target,d=t?.dataset,q=(s)=>t?.closest?.(s);
   if(d?.tab)return w._go(d.tab);if(d?.act==='snap')return w._sn();if(d?.ts)return setT(d.ts,w.$(d.ti)?.value);
   if(d?.tf&&d?.tstep!=null)return w._w(d.tf,+d.tstep?cl(w._lt(d.tf)+ +d.tstep,TMAX):0);
   const sb=q('[data-sw-fb]')||(d?.swFb&&t),ob=q('[data-seg-opt]')||(d?.segOpt!=null&&t);
   if(sb)return w._tog(sb.dataset.swFb,sb.getAttribute?.(AC)==='true'?0:1);
   if(ob)amb(+ob.dataset.segOpt);
  });
  on('keydown',(e)=>{
   if(e.altKey||e.ctrlKey||e.metaKey)return;
   const t=e.target,d=t?.dataset,c=e.code||e.key||'';
   if(d?.tab||d?.segOpt!=null){
    const tb=!!d.tab,ls=[...w.qa(tb?'[data-tab]':'[data-seg-opt]')],n=step(ls,t,c),hit=n>=0?ls[n]:(c==='Space'||c==='Enter'||e.key===' ')?t:null;
    if(!hit)return;e.preventDefault();e.stopPropagation();if(n>=0)hit.focus?.({preventScroll:true});
    tb?w._go(hit.dataset.tab):amb(+hit.dataset.segOpt);
   }else if(c==='Enter'&&(d?.k==='acIn'||d?.k==='dcIn')){e.preventDefault();setT(d.k==='acIn'?ACF:DCF,t.value);}
  });
  on('change',(e)=>{const t=e.target,d=t.dataset;if(d?.k==='ds'){w._a=norm(t.value);w._p.clear();return w._sy();}if(d?.set)w._w(d.set,+t.value);});
  const rb=w.$('rb');rb?.addEventListener('toggle',()=>{if(rb.open)w._raw();});
  const P='profile.anker.',sub=(t,f)=>{const o=w.ws?.on?.(t,f);if(fn(o))w._offs.push(o);};
  sub(P+'telemetry',(ev)=>w._onTel(ev));
  sub(P+'gone',(ev)=>{const a=norm(ev?.addr),r=a&&w._m.get(a);if(!w._d&&r){r.online=0;if(w._a===a)w._sy();}});
  sub('_open',()=>w._sn());
 }
 _sn(){if(!this._d)this.ws?.call?.('anker.snapshot')?.catch?.(()=>{});}
 _onTel(ev){
  const w=this;if(w._d||!obj(ev))return;
  const{addr,product_code:pc,delta}=ev,a=norm(addr);if(!a)return;
  const ds=w._m,p=ds.get(a),dl=delta===true;
  if(pc?!matchesProduct(pc):!p)return;
  const hf=!!p?.hasFull;ds.set(a,{sample:mergeTelemetry(p?.sample,ev),online:1,hasFull:dl?hf:1});
  if(dl&&!hf&&now()-w._r>2e3){w._r=now();w._sn();}
  if(!w._a||!ds.has(w._a))w._a=a;
  const se=w.$('ds'),as=[...ds.keys()],dk=as.join(',');se.hidden=as.length<=1;
  if(as.length>1){if(dk!==w._k){w._k=dk;se.innerHTML=as.map((x)=>`<option value="${esc(x)}">${esc(ds.get(x)?.sample?.product_code||'A1761')} · ${esc(x)}</option>`).join('');}D()?.activeElement!==se&&(se.value=w._a);}
  w._a===a&&w._sy();
 }
 _go(tab){
  const w=this;w._tab=tab==='settings'?'settings':'power';
  w.qa('[data-tab]').forEach((b)=>{const on=b.dataset.tab===w._tab;tgl(b,'on',on);sa(b,'aria-selected',''+on);});
  w.qa('[data-pane]').forEach((p)=>tgl(p,'on',p.dataset.pane===w._tab));
  if(w._tab==='power')w._g?.layout?.();w.app?.ui?.refreshHints?.();
 }
 _n(m,k=''){const e=this.$('nt');if(e){e.textContent=m||'';e.className='nt'+(k?` ${k}`:'');}}
 _lt(f){const r=this._t[f];return r?Math.max(0,r.left-((now()-r.at)/1e3|0)):pos(this._sample?.[f]);}
 _ct(f){return this._s.get(f)||this._tm.get(f)||(f===CW?this._c:f===AL?this._g:0);}
 _pd(f,s){
  const p=this._p.get(f),c=this._ct(f);
  if(!p){c?.setPending?.(0);return 0;}
  const tol=f===ACF||f===DCF?25:0;
  if((s[f]!==undefined&&Math.abs(+s[f]-p.v)<=tol)||now()>p.e){this._p.delete(f);c?.setPending?.(0);return 0;}
  c?.setPending?.(1);return 1;
 }
 _tick(){
  if(this._d)return;
  for(const[f,k]of TMRS){const tm=this._tm.get(f);if(tm)tm.tick?.();else if(this._t[f])this.t(k,formatTimer(this._lt(f)));}
  let ex=0;for(const[f,p]of this._p)if(now()>p.e){this._p.delete(f);ex=1;}
  if(ex)this._sy();
 }
 async _w(f,v){
  const w=this;if(!w._a)return w._n('No C1000 connected.','err');
  const nv=+v;w._p.set(f,{v:nv,e:now()+8e3});w._ct(f)?.setPending?.(1);w._n(`Sending ${f}…`);
  try{
   await sendSet(w.ws,w._a,f,v);
   if(w._p.get(f)?.v===nv)w._p.get(f).e=now()+8e3;
   if(f===ACF||f===DCF){const tv=cl(pos(v),TMAX);w._t[f]={left:tv,at:now()};w._tm.get(f)?.set?.(tv);w._tick();}
   w._n(`Sent ${f} = ${v}`,'ok');
  }catch(e){if(w._p.get(f)?.v===nv)w._p.delete(f);w._n(`${f}: ${e?.message||e}`,'err');w._sy();}
 }
 _sy(){
  const w=this,rec=w._m.get(w._a),s=rec?.sample||{},W=(v)=>v!=null?`${v} W`:'—',u=(v)=>v??'—',T=(k,v)=>w.t(k,v),soc=s.battery_pct,U=undefined;
  w._sample=s;w.$('pl').className=!rec?'pill':rec.online?'pill on':'pill warn';
  const pct=cl(+soc||0,100),bar=w.$('socBar'),mode=batteryMode(s),chg=mode==='charging',bolt=w.$('chgBolt');
  if(bolt)bolt.hidden=!chg;tgl(w.$('socCard'),'is-charging',chg);
  bar.style.width=`${pct}%`;bar.className='fl'+(pct<=15?' low':pct<=40?' mid':'')+(chg?' is-charging':'');
  T('pt',!rec?'Waiting…':rec.online?`${s.product_code||'C1000'} Live`:'Offline');T('da',w._a||'');
  T('soc',soc!=null?`${soc}%`:'—');T('remLbl','Remaining'+(chg?' · Charging':mode==='discharging'?' · Runtime':''));
  T('rem',s.remaining_time_h!=null?`${(+s.remaining_time_h).toFixed(1)} h`:'—');T('temp',`Temp ${formatTemp(s.bms_temp_major_c,s)}`);
  T('inW',W(s.total_input_power_w));T('inSub',`AC ${u(s.ac_input_power_w)} W · DC ${u(s.solar_input_power_w)} W`);T('outW',W(s.total_output_power_w));T('outSub',`AC ${u(s.ac_output_power_w)} W`);T('rc',''+Object.keys(s).length);
  for(const[f]of SW){if(w._pd(f,s)||s[f]===U)continue;const on=!!+s[f],c=w._s.get(f);if(c)c.set?.(on);else{const b=w.q(`[data-sw-fb="${f}"]`);if(b){sa(b,AC,''+on);b.textContent=on?'On':'Off';}}}
  if(!w._pd(AL,s)&&s[AL]!==U){const ar=w._g?.el||w.q(`[data-seg-fb="${AL}"]`);if(!w._g?.isEditing&&!ed(ar)&&!Q(ar,`[${NE}]`))w._g?w._g.set?.(+s[AL]):w._ambFb(+s[AL]);}
  if(!w._pd(CW,s)&&w._c&&s[CW]!==U&&!w._c.isEditing&&!ed(w._c.el))w._c.set?.(+s[CW]);
  const ae=D()?.activeElement;w.qa('[data-set]').forEach((c)=>{const f=c.dataset.set;if(!w._pd(f,s)&&s[f]!==U&&ae!==c&&!ed(c))c.value=''+s[f];});
  const ts=now();for(const[f,k,,of]of TMRS){const tm=w._tm.get(f),dis=s[of]===U?!rec:!+s[of];tm?.setDisabled?.(dis);tgl(w.q(`[data-tr="${f}"]`),'off',dis);if(w._pd(f,s))continue;if(s[f]!==U){const v=pos(s[f]);w._t[f]={left:v,at:ts};if(tm){if(!tm.isEditing&&!ed(tm.el))tm.set?.(v);}else T(k,formatTimer(v));}else{delete w._t[f];if(!tm)T(k,formatTimer(w._lt(f)));}}
  if(w.$('rb').open)w._raw();
 }
 _raw(){this.$('ry').innerHTML=Object.entries(this._sample).sort(([a],[b])=>a.localeCompare(b)).map(([k,v])=>`<tr><td>${esc(k)}</td><td>${esc(obj(v)?JSON.stringify(v):v)}</td></tr>`).join('');}
 saveState(){return{tab:this._tab,addr:this._a};}
 restoreState(st){if(!obj(st))return;if(st.tab)this._go(st.tab);if(st.addr){this._a=norm(st.addr);if(this._m.has(this._a))this._sy();}}
 dispose(){this._d=1;clearInterval(this._i);this._i=0;for(const o of this._offs.splice(0))try{o();}catch{}this._s.clear();this._tm.clear();this._p.clear();this._g=this._c=null;}
}

const inst=new WeakMap(),TTL='SOLIX C1000',B0=(a)=>inst.get(a);
export function register(app,saved){
 if(!app)throw new Error('app required');if(B0(app))unregister(app);addCss();
 const b={win:null,saved:saved??null};inst.set(app,b);
 app.addWindow?.(WIN_ID,{title:TTL,short:TTL,group:'Anker'},(el)=>{
  const w=new SolixC1000Window(el,app,b.saved);b.win=w;b.saved=null;
  const off=app.ui?.registerHints?.(WIN_ID,()=>sp(`H/J/K/L:controls,←/→:tabs,Space:${w._tab==='power'?'toggle/adjust':'toggle/open'},0-9:type,Alt+HJKL:window`).map(([keys,label])=>({keys,label})));
  if(off)w._offs.push(off);return w;
 });
 return b;
}
export const unregister=(a)=>{const b=B0(a);if(!b)return;inst.delete(a);try{b.win?.dispose?.();}finally{a?.removeWindow?.(WIN_ID);delCss();}};
export const saveState=(a)=>{const b=B0(a);return b&&(b.win?b.win.saveState():b.saved);};
export const restoreState=(a,st)=>{const b=B0(a);if(b){if(b.win)b.win.restoreState(st);else b.saved=st;}};
