// KM001 Lite PEX Window
export const MIN_SHELL_API=1,UI_VERSION='1.0.0',WIN_ID='usb_meter_km001';
const G=globalThis,SID='um-km001-st',SP=['Low','Medium','High','Extreme'],W=[10,30,60,120,300],CK=['v','i','p'],mx=Math.max,mn=Math.min,rd=Math.round,isA=Array.isArray,S=String,U='usb_meter.',isO=v=>!!v&&typeof v==='object',lc=s=>S(s??'').toLowerCase();
const DC=[{id:'vbus',scale:1e-6},{id:'ibus',scale:1e-6},{id:'dp',scale:1e-3},{id:'dm',scale:1e-3},{id:'temp',scale:1e-1}];
let su=0;
const acq=()=>{if(++su>1)return;const d=G.document;if(!d||d.getElementById(SID))return;const s=d.createElement('style');s.id=SID;s.textContent='.k1{display:flex;flex-direction:column;height:100%;font-size:12px;background:var(--bg);color:var(--fg)}.k1 header,.k1 .r{display:flex;flex-wrap:wrap;align-items:center;gap:5px}.k1 header,.k1 .nt,.k1 th,.k1 td{border-bottom:1px solid var(--border)}.k1 header,.k1 .cd,.k1 section,.k1 .bd{background:var(--bg2);padding:4px 6px}.k1 main{flex:1;overflow:auto;padding:6px;display:grid;gap:6px;align-content:start}.k1 .cds{display:grid;grid-template-columns:repeat(auto-fit,minmax(82px,1fr));gap:5px}.k1 .cd,.k1 section,.k1 .bd,.k1 .cw,.k1 button,.k1 select,.k1 input{border:1px solid var(--border);border-radius:4px}.k1 .cd,.k1 section{display:grid;gap:4px}.k1 .v{font:700 15px monospace}.k1 .sp{flex:1}.k1 .dm{font-size:10.5px;color:var(--dim)}.k1 .m,.k1 .bd,.k1 table{font-family:monospace}.k1 .nt{padding:3px 6px;font-size:11px}.k1 .nt:empty{display:none}.k1 .ok,.k1 .pri{color:#4fd07f}.k1 .er,.k1 .dn{color:#e06c75}.k1 .wn{color:#e5c07b}.k1 .cw{height:140px}.k1 .cw:focus-visible,.k1 .cw[data-graph-active],.k1 tr[data-grp]:focus-visible,.k1 .yp{outline:2px solid #4fd07f;outline-offset:-2px}.k1 canvas{width:100%;height:100%;display:block}.k1 button,.k1 select,.k1 input{font:inherit;background:var(--bg);color:var(--fg);padding:2px 6px;cursor:pointer}.k1 .pri{border-color:#4fd07f}.k1 .dn{border-color:#e06c75}.k1 input[type=number]{width:46px}.k1 table{width:100%;border-collapse:collapse;font-size:11px}.k1 th,.k1 td{padding:2px 4px;text-align:left}.k1 tr.sel{background:rgba(79,208,127,.14)}';d.head.appendChild(s);};
const rel=()=>{if(--su<=0){su=0;G.document?.getElementById(SID)?.remove();}},esc=s=>S(s??'').replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c])),nCh=r=>r?.length?r.map((c,i)=>({id:S(c.id||`ch${i}`),scale:(+c.scale_num||1)/(+c.scale_den||1e6)})):DC;
export function isKm001Meter(m){if(!isO(m))return !1;const d=lc(m.driver??m.driver_name);return d?d==='km001':(/km001/i.test(S(m.model||''))||((+m.vid===0x0483||+m.vid===0x0416)&&(+m.pid===0x5750||+m.pid===0x5f50)));}
export function detectTransport(a){const r=lc(a?.ws?.transport);return (r==='ble'||r==='serial')?r:(a?.peerName||a?.ws?._node||r==='peer_fwd'||r==='peer')?'peer_fwd':'ws';}
export function formatEngineering(v,u='',d=3){const n=+v,a=Math.abs(n);if(v==null||v===''||!isFinite(n))return '—';if(u==='A'&&a>0&&a<1)return `${(n*1e3).toFixed(mx(1,d-2))} mA`;if(u==='W'&&a>0&&a<1)return `${(n*1e3).toFixed(1)} mW`;if(u==='Wh'&&a<1)return `${(n*1e3).toFixed(2)} mWh`;if(u==='mAh'&&a>=1e3)return `${(n/1e3).toFixed(3)} Ah`;if(u==='B')return a>=1048576?`${(n/1048576).toFixed(2)} MB`:a>=1024?`${(n/1024).toFixed(1)} KB`:`${rd(n)} B`;return u?`${n.toFixed(u==='mAh'?1:d)} ${u}`:n.toFixed(d);}
export function decodeSampleBatch(msg,chs){
if(!isO(msg))return [];
const nc=mx(1,+(msg.n_ch??chs?.length??5)),out=[],eN=+msg.energy_nwh||0,cN=+msg.charge_nah||0,b64=S(msg.b64??msg.data_b64??'').replace(/\s+/g,'');
if(b64){
const b=Uint8Array.from(atob(b64),c=>c.charCodeAt(0)),dv=new DataView(b.buffer,b.byteOffset,b.byteLength),v2=+msg.fmt===2,h=v2?2:12,st=mx(h+nc*4,+msg.stride||0),s0=(+msg.seq0||0)>>>0,u32=x=>dv.getUint32(x,1);
for(let i=0,t=+msg.t0_us||0,n=(b.length/st)|0;i<n;i++){const o=i*st,values=new Int32Array(nc),tUs=v2?(t+=dv.getUint16(o,1)):(u32(o)+u32(o+4)*4294967296);for(let c=0;c<nc;c++)values[c]=dv.getInt32(o+h+c*4,1);out.push({tUs,seq:v2?((s0+i)>>>0):u32(o+8),values,energyNwh:eN,chargeNah:cN});}
return out;
}
for(const [i,r] of (msg.samples??msg.rows??[]).entries()){const values=new Int32Array(nc),a=isA(r)?r.slice(1):r?.values;if(isA(a))for(let c=0;c<nc;c++)values[c]=a[c]|0;out.push({tUs:+(isA(r)?r[0]:(r?.ts_us??r?.t_us??r?.tUs))||0,seq:+(r?.seq??i)>>>0,values,energyNwh:+(r?.energy_nwh??eN)||0,chargeNah:+(r?.charge_nah??cN)||0});}
return out;
}
const fe=formatEngineering,bt=(a,t,c='',k='')=>`<button data-act=${a}${c?` class=${c}`:''}${k?` data-k=${k}`:''}>${t}</button>`,ni=(l,k,v,a,b,st=1)=>`<label>${l}<input type=number data-k=${k} value=${v} min=${a} max=${b} step=${st}></label>`;
function createWindow(el,app,sv){
const ws=app.ws,bus=app.bus,offs=[],host={vbus_ctrl:!1,vbus_on:!1},sd={state:'none'},ch={v:1,i:1,p:1};
let ms=new Map(),rec=null,dead=0,vis=0,sub=0,tmr=null,raf=0,eN=0,cN=0,pOff=0,gA=0,yO=0,kR=null;
let sn=sv?.serial?S(sv.serial):'',ps=!!sv?.paused,ws0=W.includes(+sv?.winSec)?+sv.winSec:60,grp=mx(0,mn(4,+sv?.recGroup||0));
let smp=isA(sv?.samples)?sv.samples.slice(-240):[],pt=smp.at(-1)||null;
const $=k=>el.querySelector(`[data-k="${k}"]`),qa=s=>[...(el.querySelectorAll?.(s)||[])],tx=(k,v)=>{const e=$(k);if(e)e.textContent=v;};
const nt=(m,k='')=>{const e=$('nt');if(e){e.textContent=m||'';e.className=k?`nt ${k}`:'nt';}};
const act=()=>{const m=(sn&&ms.get(sn))||ms.values().next().value||null;if(m)sn=m.serial;return m;},M=()=>act()||(nt('No KM001','er'),null);
const hit=e=>{const m=act();return !!(m&&e&&((e.serial&&S(e.serial)===m.serial)||(e.dev_id!=null&&+e.dev_id===+m.dev_id)));};
const call=async(op,p,ok='')=>{try{const r=await ws.call(U+op,p);if(r?.error)throw new Error(r.message||r.error);if(ok)nt(ok,'ok');return r;}catch(e){nt(`${op}: ${e?.message||e}`,'er');return null;}};
const ctrl=(cmd,ex={},ok='')=>{const m=M();return m?call('control',{serial:m.serial,dev_id:m.dev_id,cmd,...ex},ok):null;};
const uE=e=>{if(e.energy_nwh!=null)eN=+e.energy_nwh||0;if(e.charge_nah!=null)cN=+e.charge_nah||0;};
el.innerHTML=`<div class=k1><header><b data-k=pt>Waiting…</b><select data-k=ms hidden></select><span class="dm m" data-k=sn></span><span class=sp></span>${bt('ref','Refresh')}${bt('adv','Advanced ↗','pri')}</header><div class=nt data-k=nt></div><main><div class=cds>${[['VBUS','vbus','#f59e0b'],['IBUS','ibus','#38bdf8'],['Power','power','#4fd07f'],['Energy','energy',''],['Charge','charge','']].map(([l,k,c])=>`<div class=cd><span class=dm>${l}</span><span class=v${c?` style=color:${c}`:''} data-k=${k}>—</span></div>`).join('')}</div><div class=r>${[['D+','dp'],['D-','dm'],['Temp','temp']].map(([l,k])=>`<span class=bd>${l} <b data-k=${k}>—</b></span>`).join('')}<span class=sp></span><span class="dm m" data-k=ri></span></div><section><div class=r>${bt('st','Stop','','sb')}${bt('rw','Reset Wh')}${bt('ur','USB Reset')}<span class=sp></span><button data-act=vb data-k=vb hidden>VBUS</button>${bt('sd','● SD Log','','sd')}</div><div class="dm m" data-k=ss>SD: idle</div></section><section><div class=r><span class="r dm" data-k=yp>${[['v','VBUS','#f59e0b'],['i','IBUS','#38bdf8'],['p','W','#4fd07f']].map(([k,l,c])=>`<label style=color:${c}><input type=checkbox data-ch=${k} checked>${l}</label>`).join('')}</span><span class=sp></span><select data-k=ws>${W.map(w=>`<option value=${w}>${w<60?`${w}s`:`${w/60}m`}</option>`).join('')}</select>${bt('ps','Pause','','pb')}${bt('cc','Clear')}</div><div class=cw data-k=cw tabindex=0 role=application><canvas data-k=cv></canvas></div></section><section><div class=r><b>5-Ch Recorder</b><span class=sp></span>${bt('rp','Read')}${bt('rf','Refresh')}</div><div class="dm m" data-k=rm></div><table><thead><tr><th>Ch</th><th>Pts</th><th>mAh</th><th>mWh</th><th>State</th></tr></thead><tbody data-k=rb></tbody></table><div class=r>${bt('r1','Start','pri')}${bt('r0','Stop')}${bt('rc','Erase…','wn')}${bt('ra','Erase All…','dn')}</div><div class=r><select data-k=sp>${SP.map((s,i)=>`<option value=${i}>${s}</option>`).join('')}</select>${ni('Int','ri2',3.6,.5,72,.5)}${ni('On','ro',0,0,5e3,10)}${ni('Off','rx',0,0,5e3,10)}${ni('Min','rm2',0,0,600,10)}${bt('rg','Apply')}</div></section></main></div>`;
const sRd=()=>{for(const [k,v] of [['vbus',pt?fe(pt.v,'V',4):'—'],['ibus',pt?fe(pt.i,'A',4):'—'],['power',pt?fe(pt.p,'W',3):'—'],['energy',fe(eN/1e9,'Wh',3)],['charge',fe(cN/1e6,'mAh',1)],['dp',pt?.dp!=null?`${pt.dp.toFixed(3)}V`:'—'],['dm',pt?.dm!=null?`${pt.dm.toFixed(3)}V`:'—'],['temp',pt?.temp!=null?`${pt.temp.toFixed(1)} °C`:'—']])tx(k,v);};
const rRec=()=>{const a=rec?.active_group??grp,b=$('rb');if(rec){tx('rm',`Ch ${a+1} · ${rec.recording?'REC':'idle'} · ${SP[+rec.speed]||rec.speed||'?'} · ${rec.points??0} pts`);if($('sp')&&isFinite(+rec.speed))$('sp').value=S(+rec.speed);}const gs=rec?.groups?.length?rec.groups:[0,1,2,3,4].map(i=>({group:i,points:i===a?(rec?.points??0):0,mah:i===a&&rec?.charge_uah!=null?rec.charge_uah/1e3:0,mwh:i===a&&rec?.energy_uwh!=null?rec.energy_uwh/1e3:0,active:!!(rec?.recording&&i===a)}));if(b)b.innerHTML=gs.map((g,i)=>{const gr=g.group??i;return `<tr tabindex=0 data-grp=${gr}${gr===grp?' class=sel':''}><td>Ch ${gr+1}</td><td>${g.points??0}</td><td>${(+g.mah||0).toFixed(1)}</td><td>${(+g.mwh||0).toFixed(1)}</td><td>${g.active?'REC':gr===grp?'sel':'idle'}</td></tr>`;}).join('');};
const draw=()=>{
const cv=$('cv'),c=cv?.getContext?.('2d');if(!c)return;
const dpr=mx(1,+G.devicePixelRatio||1),w=mx(200,cv.clientWidth|0||360),h=mx(100,cv.clientHeight|0||140),L=34,R=34,T=10,B=15,pw=w-L-R,ph=h-T-B,ft=(s,x,y)=>c.fillText(s,x,y);
if(cv.width!==w*dpr||cv.height!==h*dpr){cv.width=w*dpr;cv.height=h*dpr;}
c.setTransform(dpr,0,0,dpr,0,0);c.clearRect(0,0,w,h);c.strokeStyle='rgba(148,163,184,.18)';c.lineWidth=1;
for(let g=0;g<=4;g++){const y=T+ph*g/4;c.beginPath();c.moveTo(L,y);c.lineTo(w-R,y);c.stroke();}
if(smp.length<2)return;
const lt=smp.at(-1).t;pOff=mx(0,mn(pOff,mx(0,lt-smp[0].t)));
const t1=lt-pOff,t0=t1-ws0,vp=smp.filter(p=>p.t>=t0&&p.t<=t1);if(vp.length<2)return;
const sp=(k,fl)=>{let lo=1e9,hi=-1e9;for(const p of vp){if(p[k]<lo)lo=p[k];if(p[k]>hi)hi=p[k];}const d=mx(fl,(hi-lo)*.15);return[mx(0,lo-d),hi+d];};
const [v0,v1]=sp('v',.5),[i0,i1]=sp('i',.1),[w0,w1]=sp('p',.5);
for(const [k,lo,hi,col] of [['p',w0,w1,'#4fd07f'],['i',i0,i1,'#38bdf8'],['v',v0,v1,'#f59e0b']])if(ch[k]){c.strokeStyle=col;c.lineWidth=1.5;c.beginPath();vp.forEach((p,i)=>{const x=L+(p.t-t0)/ws0*pw,y=T+ph-(p[k]-lo)/mx(1e-6,hi-lo)*ph;i?c.lineTo(x,y):c.moveTo(x,y);});c.stroke();}
c.font='10px monospace';
if(ch.v){c.fillStyle='#f59e0b';ft(`${v1.toFixed(1)}V`,2,T+9);ft(`${v0.toFixed(1)}V`,2,T+ph);}
if(ch.i){c.fillStyle='#38bdf8';ft(`${i1.toFixed(2)}A`,w-R+2,T+9);ft(`${i0.toFixed(2)}A`,w-R+2,T+ph);}
c.fillStyle='#94a3b8';ft(`-${rd(pOff+ws0)}s`,L,h-3);ft(pOff?`-${rd(pOff)}s`:'now',w-R-20,h-3);
};
const sch=()=>{if(!raf&&!dead)G.requestAnimationFrame?raf=G.requestAnimationFrame(()=>{raf=0;draw();}):draw();};
const ing=(tUs,vals,chs,push=1)=>{const g=(id,idx)=>{const i=chs.findIndex(c=>c.id===id),ci=i>=0?i:idx;return ci>=0&&ci<vals.length?vals[ci]*(chs[ci]?.scale??1e-6):null;},v=g('vbus',0)??0,i=g('ibus',1)??0;pt={t:tUs/1e6,v,i,p:v*i,dp:g('dp',2),dm:g('dm',3),temp:g('temp',4)};if(push&&!ps){smp.push(pt);if(smp.length>3600)smp.splice(0,smp.length-3600);}};
const sync=()=>{
const m=act(),sel=$('ms'),ks=[...ms.keys()],vb=$('vb'),sb=$('sd'),isR=m?.rec_state==='recording';
if(sel){sel.hidden=ks.length<=1;if(ks.length>1&&G.document?.activeElement!==sel){const key=ks.map(k=>`${k}\0${ms.get(k).model||'KM001'}`).join('\n');if(sel._sk!==key){sel._sk=key;sel.innerHTML=ks.map(k=>`<option value="${esc(k)}">${esc(ms.get(k).model||'KM001')} · ${esc(k)}</option>`).join('');}if(sel.value!==sn)sel.value=sn;}}
tx('pt',!m?'Waiting…':m.is_bootloader?'Bootloader':`${m.model||'KM001'} ${m.streaming?'● Live':'○ Idle'}`);tx('sn',m?m.serial:'');tx('sb',m?.streaming?'Stop':'Start');
if(vb){vb.hidden=!host.vbus_ctrl;vb.textContent=`VBUS: ${host.vbus_on?'ON':'OFF'}`;vb.className=host.vbus_on?'pri':'wn';}
if(sb){sb.textContent=isR?'■ Stop SD':'● SD Log';sb.className=isR?'dn':'';}
tx('ss',m?.log_session_id?`SD (${sd.state||'ok'}): ${m.rec_state} · ${m.log_session_id} · ${m.log_samples||0} pts · ${fe(m.log_bytes||0,'B')}`:`SD (${sd.state||'none'}): ${m?.rec_state||'idle'}`);
tx('ri',m?`${m.sps||10} SPS · ${detectTransport(app)}`:'');sRd();rRec();sch();
};
const ref=async()=>{if(dead||!ws?.call)return;try{const st=await ws.call(U+'status',{});if(dead||!isO(st))return;Object.assign(host,st.host);Object.assign(sd,st.sd);ms=new Map((st.meters||[]).filter(isKm001Meter).map(r=>{const s=S(r.serial||`km001_${r.dev_id??0}`);return[s,{...r,serial:s,_ch:nCh(r.channels)}];}));const m=act();if(m){uE(m);if(isA(m.latest?.values))ing(+m.latest.ts_us||Date.now()*1e3,m.latest.values,m._ch,0);}sync();}catch(e){if(!dead)nt(`Status: ${e?.message||e}`,'er');}};
const tok={},cid=`k1_${Date.now().toString(36)}`;
const rn=()=>{if(!dead&&ws?.call){sub=1;(ws.__umSubs||=new Set()).add(tok);const tr=detectTransport(app),m=act();ws.call(U+'subscribe',{client_id:cid,serial:m?.serial||'*',max_sps:tr==='ble'?5:10,batch_hz:tr==='ble'?2:10,pd:!1,ttl_ms:30000})?.catch?.(()=>{});}};
const rls=()=>{if(tmr){clearInterval(tmr);tmr=null;}if(sub){sub=0;ws?.__umSubs?.delete(tok);if(!ws?.__umSubs?.size)ws?.call?.(U+'subscribe',{client_id:cid,ttl_ms:0})?.catch?.(()=>{});}};
const cRec=a=>(!G.confirm||G.confirm(a?'Erase all?':`Erase Ch ${grp+1}?`))&&ctrl('record_clear',a?{all:!0}:{group:grp},'OK');
const sG=o=>{gA=o?1:0;$('cw')?.[gA?'setAttribute':'removeAttribute']?.('data-graph-active','');app?.ui?.refreshHints?.();};
const sY=o=>{yO=o?1:0;$('yp')?.classList?.toggle?.('yp',!!yO);(yO?qa('[data-ch]')[0]:$('cw'))?.focus?.();};
const sW=d=>{ws0=W[mx(0,mn(4,W.indexOf(ws0)+d))];if($('ws'))$('ws').value=S(ws0);draw();};
const pan=f=>{const n=pOff-f*ws0;pOff=n>0?n:0;ps=n>0;tx('pb',ps?'Resume':'Pause');draw();};
const tog=k=>{ch[k]^=1;qa('[data-ch]').forEach(b=>{b.checked=!!ch[b.dataset.ch];});draw();};
const onK=(e,fl)=>{
if(!e||e.defaultPrevented||e.altKey||e.ctrlKey||e.metaKey)return 0;
const ae=G.document?.activeElement,r=e.key||e.code||'',k=r[0]==='A'?r.slice(5):r,sh=!!e.shiftKey;
if(ae?.tagName==='INPUT'&&ae.type!=='checkbox')return 0;
const d={Up:-1,k:-1,Down:1,j:1,Left:-2,h:-2,Right:2,l:2}[k.length===1?lc(k):k]||0;
if(yO){const cs=qa('[data-ch]'),i=cs.indexOf(ae);if(k==='Escape'||k==='y')return sY(0),1;if(d===-1||d===1)return cs[(i+d+cs.length)%cs.length]?.focus?.(),1;if(k===' '||k==='Enter')return ae?.dataset?.ch&&tog(ae.dataset.ch),1;}
if((fl||ae===$('cw')||e.target===$('cw'))&&!sh&&(k===' '||k==='Enter'))return sG(!gA),1;
if(gA){if(k==='Escape')return sG(0),1;if(d===-2||d===2)return pan((d>0?1:-1)*(sh?.5:.2)),1;if(d)return sW(d),1;}
if(k==='+'||k==='='||k==='-')return sW(k==='-'?1:-1),1;
if(k==='['||k===']')return pan((k==='['?-1:1)*(sh?.5:.2)),1;
if(!sh&&(k==='f'||k==='End'))return pan(1e9),1;
if(!sh&&(k==='0'||k==='r'))return draw(),1;
if(!sh&&k==='y')return sY(!yO),1;
if(!sh&&k>='1'&&k<='3')return tog(CK[+k-1]),1;
return 0;
};
const acts={
adv:()=>app?.show?.('usb_meter_adv'),ref,ps:()=>{ps=!ps;if(!ps)pOff=0;tx('pb',ps?'Resume':'Pause');draw();},cc:()=>{smp=[];pOff=0;draw();},
st:async()=>{const m=M();if(!m)return;const cmd=m.streaming?'stop':'start';if(await ctrl(cmd,cmd==='start'?{sps:m.sps||10}:{},cmd)){m.streaming=cmd==='start';sync();}},
rw:()=>ctrl('energy_reset',{},'OK'),ur:()=>{const m=act();if(m)call('reset',{serial:m.serial,handle:m.usb_handle||0},'OK');},
vb:async()=>{const n=!host.vbus_on,r=await call('vbus',{on:n});if(r){host.vbus_on=r.vbus_on!=null?!!r.vbus_on:n;nt(`VBUS ${host.vbus_on?'ON':'OFF'}`,'ok');sync();}},
sd:async()=>{const m=M();if(!m)return;const a=m.rec_state==='recording'?'stop':'start',r=await call('log_control',{serial:m.serial,dev_id:m.dev_id,action:a});if(r){m.rec_state=r.rec_state||(a==='start'?'recording':'stopped');m.log_session_id=r.session_id||m.log_session_id;if(r.samples!=null)m.log_samples=r.samples;if(r.bytes_written!=null)m.log_bytes=r.bytes_written;nt(`SD ${m.rec_state}`,'ok');sync();}},
rp:async()=>{const r=await ctrl('counters');if(r){rec=r;rRec();nt('OK','ok');}},rf:()=>ctrl('counters_refresh',{},'OK'),
r1:()=>ctrl('record_start',{group:grp},'OK'),r0:()=>ctrl('record_stop',{},'OK'),rc:()=>cRec(0),ra:()=>cRec(1),
rg:()=>ctrl('record_config',{interval_ms:mx(100,rd((+$('ri2')?.value||3.6)*1e3)),autorun_ma:mx(0,rd(+$('ro')?.value||0)),autostop_ma:mx(0,rd(+$('rx')?.value||0)),stoptime_min:mx(0,rd(+$('rm2')?.value||0)),speed:+$('sp')?.value||0},'OK'),
};
const on=(t,f)=>el.addEventListener(t,f);
on('click',e=>{const tr=e.target?.closest?.('tr[data-grp]');if(tr){grp=+tr.dataset.grp||0;return rRec();}acts[(e.target?.closest?.('button')||e.target)?.dataset?.act]?.();});
on('keydown',e=>{const tr=e.target?.closest?.('tr[data-grp]');if(tr&&(e.key===' '||e.key==='Enter')){e.preventDefault?.();grp=+tr.dataset.grp||0;return rRec();}if(onK(e)){e.preventDefault?.();e.stopPropagation?.();}});
on('change',e=>{const t=e.target,k=t?.dataset?.k;if(t?.dataset?.ch){ch[t.dataset.ch]=t.checked?1:0;draw();}else if(k==='ms'){sn=t.value;smp=[];rec=null;sync();if(vis)rn();}else if(k==='ws'){ws0=+t.value||60;draw();}else if(k==='sp')ctrl('speed',{speed:+t.value||0},'OK');});
const onS=ev=>{if(dead||!hit(ev))return;const m=act(),rows=decodeSampleBatch(ev,m._ch);if(!rows.length)return;uE(ev);for(const r of rows)ing(r.tUs,r.values,m._ch,1);sRd();sch();};
for(const [ev,fn] of [['adc',onS],['samples',onS],['roster',ref],['attached',ref],['detached',ref],['readout',ev=>{if(dead||!hit(ev))return;const m=act();if(ev.streaming!=null)m.streaming=!!ev.streaming;if(ev.sps!=null)m.sps=+ev.sps||m.sps;uE(ev);if(isA(ev.values))ing(+ev.ts_us||Date.now()*1e3,ev.values,m._ch,!sub);sRd();}],['warn',e=>e?.message&&nt(e.message,'er')],['ctrl_result',e=>e?.message&&nt(e.message,e.ok===!1?'er':'ok')],['_open',()=>{ref();if(vis)rn();}]]){const t=ev[0]==='_'?ev:U+ev,off=ws?.on?.(t,fn)||bus?.on?.(t,fn);off&&offs.push(off);}
const offH=app?.ui?.registerHints?.(WIN_ID,()=>(gA?[['H/L','pan'],['J/K','zoom'],['Esc','exit']]:[['HJKL','nav'],['+/- []','zoom/pan'],['f 0','live/Y'],['y 1-3','Y']]).map(([keys,label])=>({keys,label})))||null;
if($('ws'))$('ws').value=S(ws0);tx('pb',ps?'Resume':'Pause');rRec();ref();
return{
attachKeys(k){kR=k;k?.nav?.registerList?.($('cw'),{enter(){sG(1);},move(d){sW(d>0?1:-1);},first(){},last(){pan(1e9);},count(){return 1;},activate(){sG(0);},key(e){return !!onK(e,1);}});},
onShow(){if(dead)return;vis=1;ref();rn();if(!tmr)tmr=setInterval(()=>{if(!dead&&vis)rn();},15000);sch();},
onHide(){vis=0;sG(0);sY(0);rls();},onResize:sch,
saveState:()=>({serial:sn,paused:ps,winSec:ws0,recGroup:grp,samples:smp.slice(-240)}),
restoreState(st){if(!isO(st))return;if(st.serial!=null)sn=S(st.serial);if(st.paused!=null){ps=!!st.paused;tx('pb',ps?'Resume':'Pause');}if(W.includes(+st.winSec)){ws0=+st.winSec;if($('ws'))$('ws').value=S(ws0);}if(isFinite(+st.recGroup))grp=mx(0,mn(4,+st.recGroup));if(isA(st.samples)){smp=st.samples.slice(-240);pt=smp.at(-1)||pt;}sync();},
dispose(){dead=1;vis=0;sG(0);kR?.nav?.unregisterList?.($('cw'));kR=null;offH?.();if(raf)G.cancelAnimationFrame?.(raf);raf=0;rls();offs.splice(0).forEach(f=>{try{f();}catch{}});},
};
}
const ins=new WeakMap();
export function register(app,sv){if(!app)throw new Error(WIN_ID);if(ins.has(app))unregister(app);acq();const b={win:null,saved:sv??null};ins.set(app,b);app.addWindow?.(WIN_ID,{title:'KM001',short:'KM001',group:'USB Meters'},el=>{const w=createWindow(el,app,b.saved);b.win=w;b.saved=null;return w;});return b;}
export function unregister(app){const b=ins.get(app);if(!b)return;ins.delete(app);try{b.win?.dispose?.();}finally{app?.removeWindow?.(WIN_ID);rel();}}
export function saveState(app){const b=ins.get(app);return b?(b.win?b.win.saveState():b.saved):undefined;}
export function restoreState(app,st){const b=ins.get(app);if(b){if(b.win)b.win.restoreState(st);else b.saved=st;}}
