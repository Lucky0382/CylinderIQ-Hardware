// Research Edition local commissioning dashboard.
#include "web_dashboard.h"
static const char s_dashboard_html[] = R"CIQHTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>CylinderIQ Research Edition</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#101722;color:#e8eef5;font:15px system-ui,sans-serif}main{max-width:880px;margin:auto;padding:20px}h1{font-size:26px;margin:0}h2{font-size:18px}p{line-height:1.5;color:#b6c3d3}section{border:1px solid #344354;background:#192330;padding:16px;border-radius:12px;margin-top:16px}button,input,select{font:inherit;border:1px solid #4e7497;border-radius:8px;background:#223d58;color:white;padding:10px}button{cursor:pointer}button:disabled{opacity:.5}pre{white-space:pre-wrap;overflow-wrap:anywhere;font:13px monospace;line-height:1.6}article{border-top:1px solid #344354;padding:12px 0;overflow-wrap:anywhere}.muted{color:#b6c3d3}.bad{color:#ffb4a9}.good{color:#9fe6b0}a{color:#a9d6ff}label{display:flex;flex-direction:column;gap:4px;margin:6px 0}input,select{max-width:100%;width:100%}input[type=checkbox]{width:auto}fieldset{border:0;padding:0;margin:8px 0}fieldset:disabled{opacity:.65}.fields{display:grid;grid-template-columns:repeat(auto-fit,minmax(150px,1fr));gap:8px}.checks{display:flex;gap:15px}.checks label{display:block}button{margin:4px 4px 4px 0}
.livegrid{display:grid;grid-template-columns:repeat(auto-fit,minmax(130px,1fr));gap:10px}.tile{border:1px solid #344354;border-radius:10px;padding:12px;background:#101722}.tile strong{display:block;font-size:22px;margin-top:6px}.tile small{color:#b6c3d3}.alarm{border:2px solid #ef7474;background:#431f25;padding:12px;border-radius:8px;color:#ffd5d0;font-weight:bold}.alarm[hidden]{display:none}.tile.active{border-color:#55b9f3}.tile.wet{border-color:#ef7474;background:#431f25}
</style></head><body><main><h1>CylinderIQ</h1><p>RESEARCH EDITION · Local commissioning</p>
<section id="live-panel"><h2>Live cylinder monitoring</h2><p id="live-status" role="status">Connecting…</p><div id="leak-banner" class="alarm" role="alert" hidden></div><div class="livegrid">
<div class="tile" id="flow-tile"><small>Mains flow · GPIO13</small><strong id="live-flow">Unknown</strong><p id="flow-detail">No sample</p><pre id="flow-hardware">No hardware readback</pre></div>
<div class="tile" id="leak-tile"><small>Leak rope · GPIO6</small><strong id="live-leak">Unknown</strong><p id="leak-detail">No sample</p><pre id="leak-hardware">No hardware readback</pre></div>
<div class="tile"><small>Usable hot water · estimate</small><strong id="live-volume">—</strong><p id="volume-detail">No valid estimate</p></div>
<div class="tile"><small>Calculation phase</small><strong id="live-phase">Unknown</strong><p id="phase-detail"></p></div>
</div><h2>Live temperatures</h2><div class="livegrid"><div class="tile"><small>Hot outlet</small><strong id="live-hot">—</strong></div><div class="tile"><small>Cylinder inlet</small><strong id="live-inlet">—</strong></div><div class="tile"><small>Mains supply</small><strong id="live-mains">—</strong></div><div class="tile"><small>Tundish</small><strong id="live-tundish">—</strong></div></div><p>Live input updates approximately every second. Flow indicates mains movement, not necessarily a hot draw. A dry leak input cannot distinguish a disconnected rope. Alerts are local to this open page; no remote push or automatic valve action.</p></section>
<section><button id="unlock">Unlock sensor commissioning</button><button id="close" disabled>Lock configuration</button><p id="auth" role="status">Read-only until physically authorised.</p><p>Use the external commissioning button, not reset or boot. Hold for 3 seconds after requesting access. Access expires after 5 minutes. Use only on a trusted local network.</p></section>
<section><h2>OneWire sensor registry</h2><button id="refresh">Refresh health and sensors</button><p id="state" role="status">Checking local HTTP...</p><p id="registry">Not yet checked.</p><div id="sensors"></div><p>Identify sensors physically before assigning roles. Required temperature channels use a 1-second interval. Save each sensor individually; no automatic mapping.</p></section>
<section><h2>Home network</h2><p id="lan-status" role="status">Reading station status…</p><pre id="lan-detail"></pre><a id="lan-link" hidden>Open CIQ on home network</a><p>The CIQ access point remains available. Configure only on your trusted local network. Password is visible for verification and is not included in status.</p><fieldset id="lan-fields" disabled><label>Home Wi-Fi SSID<input id="lan-ssid" maxlength="31" autocomplete="off"></label><label>Wi-Fi password (case sensitive)<input id="lan-pass" type="text" maxlength="63" autocomplete="off"></label><button id="lan-save">Connect to home Wi-Fi</button></fieldset><p id="lan-result" role="status">Unlock commissioning to change Wi-Fi settings.</p></section>
<section><h2>S3 health</h2><pre id="health">Not yet checked.</pre><a href="/api/v1/diagnostics/s3">S3 diagnostics</a> · <a href="/api/v1/diagnostics/c6">C6 diagnostics</a> · <a href="/api/v1/ota/status">OTA status</a> · <a href="/api/v1/sensors">Registry JSON</a></section>
<script>
"use strict";
const el=id=>document.getElementById(id);
const roles=["unassigned","hot_outlet","cylinder_inlet","mains_supply","tundish","cylinder_upper","cylinder_middle","cylinder_lower","pre_nrv","post_nrv","ambient","tap_hot","tap_cold","waste_trap","custom"];
let token="",authorized=false,waitingUntil=0,busy=false,revision=null,healthy=false,rows=new Map();
async function request(path,options={},json=true){
 const controller=new AbortController(), timer=setTimeout(()=>controller.abort(),8000);
 try{const r=await fetch(path,{...options,cache:"no-store",signal:controller.signal});
 const result=json?await r.json():await r.text();
 if(!r.ok)throw Error((result&&result.error)||("HTTP "+r.status));
 return result;
 }finally{clearTimeout(timer);}
}
let liveLast=0,liveBusy=false,priorWet=false;
function showValue(id,v,suffix){el(id).textContent=typeof v==="number"&&Number.isFinite(v)?v.toFixed(1)+suffix:"—";}
function liveUnavailable(reason){
 el("live-status").textContent=reason;el("live-status").className="bad";
 el("live-flow").textContent="Unknown";el("live-leak").textContent="Unknown";
 el("live-phase").textContent="Unknown";el("live-volume").textContent="—";
 el("flow-detail").textContent="No fresh input";el("leak-detail").textContent="No fresh input";
 el("flow-hardware").textContent=el("leak-hardware").textContent="No fresh hardware readback";
 el("volume-detail").textContent="No fresh estimate";el("phase-detail").textContent="";
 for(const id of ["live-hot","live-inlet","live-mains","live-tundish"])el(id).textContent="—";
 el("flow-tile").className="tile";el("leak-tile").className="tile";
 if(priorWet){el("leak-banner").hidden=false;el("leak-banner").textContent="LEAK LAST DETECTED — connection or input lost. Check installation.";}
 else{el("leak-banner").hidden=true;}
}
async function liveTick(){
 if(!liveBusy){
 liveBusy=true;
 try{
 const s=await request("/sensors");
 if(typeof s.flow_known!=="boolean"||typeof s.leak_known!=="boolean")throw Error("Live input schema unavailable");
 liveLast=Date.now();
 const flow=s.flow_known&&typeof s.flow_active==="boolean",wet=s.leak_known&&typeof s.leak_wet==="boolean";
 el("live-status").textContent="Connected · updated "+new Date().toLocaleTimeString();el("live-status").className="good";
 el("live-flow").textContent=flow?(s.flow_active?"FLOWING":"NO FLOW"):"Unknown";
 el("flow-tile").className="tile"+(flow&&s.flow_active?" active":"");
 const hw=s.input_hardware;
 if(hw){
   el("flow-hardware").textContent="Register: "+hw.flow_register_level+" | Direct: "+hw.flow_direct_level+"\nInput: "+(hw.flow_input_enabled?"enabled":"DISABLED")+" | Output: "+(hw.flow_output_enabled?"ENABLED":"off")+"\nMux: "+(hw.flow_rtc_selected?"RTC":hw.flow_gpio_function?"GPIO":"other")+"\nIO MUX: 0x"+hw.gpio13_mux_reg.toString(16)+" | RTC: 0x"+hw.gpio13_rtc_reg.toString(16);
   el("flow-hardware").className=hw.flow_config_ok?"muted":"bad";
   if(!hw.flow_config_ok)el("live-flow").textContent="INPUT CONFIG ERROR";
   el("leak-hardware").textContent="RTC mux: "+(hw.leak_rtc_selected?"selected":"NOT SELECTED")+" | Pull-up: "+(hw.leak_pullup_enabled?"enabled":"DISABLED")+"\nRTC: 0x"+hw.gpio6_rtc_reg.toString(16);
   el("leak-hardware").className=hw.leak_rtc_selected&&hw.leak_pullup_enabled?"muted":"bad";
 }else{el("flow-hardware").textContent=el("leak-hardware").textContent="Hardware readback unavailable";}
 el("flow-detail").textContent=(s.flow_raw_level===1?"GPIO HIGH":s.flow_raw_level===0?"GPIO LOW":"GPIO unavailable")+" · Raw edges: "+(s.flow_raw_edges??"—")+" · Debounced: "+(s.flow_sequence??"—")+" · Samples: "+(s.flow_raw_samples??"—");
 if(wet)priorWet=s.leak_wet;else if(s.leak_last_detected_wet===true)priorWet=true;
 el("live-leak").textContent=wet?(s.leak_wet?"WET":"DRY INPUT"):"Unknown";
 el("leak-tile").className="tile"+(priorWet?" wet":"");
 el("leak-detail").textContent=(typeof s.leak_adc==="number"?"ADC "+s.leak_adc+" / 4095":"ADC unavailable")+" · detections this boot: "+s.leak_count;
 const banner=el("leak-banner");banner.hidden=!priorWet;
 if(priorWet)banner.textContent=wet?"LEAK DETECTED — inspect the rope and plumbing.":"LEAK LAST DETECTED — input unavailable. Check installation.";
 showValue("live-volume",s.valid===true?s.usable_hot_litres:null," L");
 el("volume-detail").textContent="Target "+s.desired_temp+" °C · "+(s.held?"held estimate":s.valid?"live estimate":"not valid");
 el("live-phase").textContent=["Idle","Flowing","Settling","Unknown"][s.phase]||"Unknown";
 el("phase-detail").textContent=s.settling_timeout?"Settling timed out":s.held?"Display held":"";
 showValue("live-hot",s.hot_outlet," °C");showValue("live-inlet",s.cylinder_inlet," °C");
 showValue("live-mains",s.mains_supply," °C");showValue("live-tundish",s.tundish," °C");
 }catch(e){liveUnavailable("Live connection lost: "+e.message);}
 finally{liveBusy=false;}
 }
 setTimeout(liveTick,1000);
}
setInterval(()=>{if(liveLast&&Date.now()-liveLast>3500)liveUnavailable("Live data stale — reconnecting");},1000);
function authHeaders(){return {"Authorization":"Bearer "+token};}
function controls(){
 el("unlock").disabled=busy||authorized||waitingUntil>Date.now();
 el("close").disabled=busy||!authorized;
 el("refresh").disabled=busy;
 el("lan-fields").disabled=busy||!authorized;
 for(const v of rows.values())v.fields.disabled=busy||!authorized||!healthy;
}
let lanBusy=false, lanPrefilled=false;
async function lanRefresh(){
 if(lanBusy)return;
 lanBusy=true;
 try{
 const s=await request("/wifi/status");
 const connected=s.associated===true&&s.has_ip===true&&typeof s.ip==="string"&&/^\d{1,3}(\.\d{1,3}){3}$/.test(s.ip);
 el("lan-status").textContent=connected?"LAN connected — "+s.ip:s.associated?"Associated — waiting for DHCP":s.configured?"Not associated — see reason below":"Station not configured or driver setup failed";
 el("lan-status").className=connected?"good":"bad";
 const reasons={2:"authentication expired",15:"four-way handshake timeout",200:"beacon timeout",201:"network not found",202:"authentication failed",203:"association failed",204:"handshake timeout",205:"connection failed"};
 el("lan-detail").textContent="SSID: "+(s.ssid||"—")+"\nStation MAC: "+s.mac+"\nLast driver result: "+s.last_connect_error+"\nLast disconnect: "+s.disconnect_reason+" ("+(reasons[s.disconnect_reason]||"see ESP-IDF reason code")+")\nDisconnects: "+s.disconnect_count+"\nRSSI: "+(s.rssi??"—")+" dBm · Channel: "+(s.channel??"—");
 if(!lanPrefilled){el("lan-ssid").value=s.ssid||"";lanPrefilled=true;}
 el("lan-link").hidden=!connected;
 if(connected){el("lan-link").href="http://"+s.ip+"/";el("lan-link").textContent="Open http://"+s.ip+"/";}
 }catch(e){el("lan-status").textContent="Station status unavailable: "+e.message;el("lan-status").className="bad";el("lan-link").hidden=true;el("lan-detail").textContent="";}
 finally{lanBusy=false;}
}
el("lan-save").onclick=async()=>{
 if(!authorized||busy)return;
 const ssid=el("lan-ssid").value,password=el("lan-pass").value;
 const bytes=x=>new TextEncoder().encode(x).length;
 if(bytes(ssid)<1||bytes(ssid)>31||bytes(password)<8||bytes(password)>63){el("lan-result").textContent="SSID 1–31 bytes; WPA2 password 8–63 bytes.";return;}
 busy=true;controls();
 try{
 await request("/wifi/connect",{method:"POST",headers:{...authHeaders(),"Content-Type":"application/json"},body:JSON.stringify({ssid,password})});
 el("lan-result").textContent="Connection requested. Check actual status above.";
 }catch(e){el("lan-result").textContent="Request not confirmed: "+e.message+". Check station status before retrying.";}
 finally{el("lan-pass").value="";busy=false;controls();await lanRefresh();}
};
function authText(t,bad=false){el("auth").textContent=t;el("auth").className=bad?"bad":"muted";}
async function checkAuth(){
 if(!token||busy)return;
 try{
 const s=await request("/api/v1/commissioning/status",{headers:authHeaders()});
 const was=authorized;authorized=s.authorized===true;
 if(authorized){waitingUntil=0;authText("Configuration unlocked. Save each sensor, then lock.");}
 else if(was||Date.now()>=waitingUntil){token="";waitingUntil=0;authText("Access expired or not granted. Request again.",true);}
 }catch(e){authorized=false;authText("Unable to verify access: "+e.message,true);}
 controls();
}
el("unlock").onclick=async()=>{
 busy=true;controls();
 try{
 const r=await request("/api/v1/commissioning/request",{method:"POST",headers:{"X-CIQ-Intent":"commission"}});
 if(typeof r.token!=="string"||!/^[0-9a-f]{32}$/.test(r.token))throw Error("Invalid response");
 token=r.token;authorized=false;waitingUntil=Date.now()+60000;
 authText("Now hold the external commissioning button for 3 seconds within 60 seconds.");
 }catch(e){authText(e.message,true);}
 finally{busy=false;controls();}
};
el("close").onclick=async()=>{
 busy=true;controls();
 try{await request("/api/v1/commissioning/close",{method:"POST",headers:authHeaders()});token="";authorized=false;waitingUntil=0;authText("Configuration locked.");}
 catch(e){authText("Lock not confirmed: "+e.message,true);}
 finally{busy=false;controls();}
};
function label(parent,text,child){const l=document.createElement("label");l.textContent=text;l.append(child);parent.append(l);return child;}
function input(type,value){const x=document.createElement("input");x.type=type;x.value=value;return x;}
function reading(s){return (s.present?"Present":"Missing")+" | "+s.quality+" | "+(typeof s.temperature_c==="number"?s.temperature_c.toFixed(2)+" °C":"No valid temperature")+" | Errors: "+s.errors;}
function addSensor(s){
 const a=document.createElement("article"),title=document.createElement("strong"),detail=document.createElement("p"),fields=document.createElement("fieldset"),grid=document.createElement("div"),checks=document.createElement("div");
 title.textContent=s.rom+" · "+s.role;detail.textContent=reading(s);grid.className="fields";checks.className="checks";
 const role=document.createElement("select");
 for(const r of roles){const o=document.createElement("option");o.value=r;o.textContent=r.replace(/_/g," ");role.append(o);}role.value=s.role;
 label(grid,"Sensor role",role);
 const name=label(grid,"Name",input("text",s.name||""));name.maxLength=31;
 const location=label(grid,"Location",input("text",s.location||""));location.maxLength=31;
 const offset=label(grid,"Offset °C",input("number",s.offset_c));offset.min=-10;offset.max=10;offset.step=.001;
 const interval=label(grid,"Interval ms",input("number",s.interval_ms));interval.min=1000;interval.max=3600000;interval.step=1;
 const enabled=input("checkbox","");enabled.checked=s.enabled;label(checks,"Enabled",enabled);
 const logging=input("checkbox","");logging.checked=s.logging;label(checks,"Logging",logging);
 role.onchange=()=>{if(["hot_outlet","cylinder_inlet","mains_supply"].includes(role.value))interval.value=1000;};
 const save=document.createElement("button");save.textContent="Save sensor";
 save.onclick=async()=>{
 if(!authorized||busy||!healthy)return;
 if(!offset.checkValidity()||!interval.checkValidity()||offset.value===""||interval.value===""){authText("Invalid offset or interval.",true);return;}
 busy=true;controls();
 try{
 const body={rom:s.rom,role:role.value,expected_revision:revision,name:name.value,location:location.value,enabled:enabled.checked,logging:logging.checked,offset_c:Number(offset.value),interval_ms:Number(interval.value)};
 const r=await request("/api/v1/sensors/assign",{method:"POST",headers:{...authHeaders(),"Content-Type":"application/json"},body:JSON.stringify(body)});
 if(!r.ok||r.revision!==revision+1)throw Error("Unexpected save response");
 revision=r.revision;
 title.textContent=s.rom+" · "+role.value;
 authText("Saved "+s.rom+" — revision "+revision+".");
 }catch(e){healthy=false;authText("Save not confirmed: "+e.message+". Refresh before retry.",true);}
 finally{busy=false;controls();}
 };
 fields.append(grid,checks,save);a.append(title,detail,fields);el("sensors").append(a);rows.set(s.rom,{detail,fields});
}
async function registry(){
 let offset=0, rev=null,count=null,bus=null,storage=null,all=[];
 for(let p=0;p<4;p++){
 const r=await request("/api/v1/sensors?offset="+offset);
 if(r.v!==1||r.offset!==offset||!Array.isArray(r.sensors)||!Number.isInteger(r.count)||r.count<0||r.count>32||!Number.isInteger(r.revision))throw Error("Invalid registry response");
 if(p===0){rev=r.revision;count=r.count;bus=r.bus_ok;storage=r.storage_ok;}
 else if(r.revision!==rev||r.count!==count||r.bus_ok!==bus||r.storage_ok!==storage)throw Error("Registry changed during read");
 all.push(...r.sensors);
 if(r.next_offset===null)break;
 if(!Number.isInteger(r.next_offset)||r.next_offset<=offset||r.next_offset!==all.length||r.next_offset>=count)throw Error("Invalid pagination");
 offset=r.next_offset;
 }
 if(all.length!==count||new Set(all.map(s=>s.rom)).size!==count)throw Error("Incomplete registry");
 return {rev,count,bus,storage,all};
}
async function refresh(rebuild=true){
 if(busy)return;
 busy=true;controls();
 try{
 const r=await registry();
 healthy=r.bus&&r.storage;
 el("registry").textContent="Bus: "+(r.bus?"scan complete":"unavailable")+" | Storage: "+(r.storage?"OK":"unavailable")+" | Revision: "+r.rev+" | "+r.count+" ROMs";
 el("registry").className=healthy?"good":"bad";
 if(rebuild){revision=r.rev;rows.clear();el("sensors").replaceChildren();r.all.forEach(addSensor);}
 else if(r.rev!==revision||r.count!==rows.size||r.all.some(s=>!rows.has(s.rom))){healthy=false;el("state").textContent="Registry changed. Refresh to reload configuration.";return;}
 else r.all.forEach(s=>rows.get(s.rom).detail.textContent=reading(s));
 if(rebuild)el("health").textContent=await request("/health",{},false);
 el("state").textContent=healthy?"Registry responding.":"Registry not ready.";
 }catch(e){healthy=false;el("state").textContent="Read failed: "+e.message;}
 finally{busy=false;controls();}
}
el("refresh").onclick=()=>refresh();
async function tick(){await checkAuth();await refresh(false);setTimeout(tick,5000);}
refresh().then(()=>setTimeout(tick,5000));liveTick();lanRefresh();setInterval(lanRefresh,5000);
</script></main></body></html>)CIQHTML";
const char *get_dashboard_html(void){return s_dashboard_html;}
