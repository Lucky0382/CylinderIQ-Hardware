// Research Edition local, read-only commissioning dashboard.
#include "web_dashboard.h"
static const char s_dashboard_html[] = R"CIQHTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>CylinderIQ Research Edition</title>
<style>
*{box-sizing:border-box}body{margin:0;background:#101722;color:#e8eef5;font:15px system-ui,sans-serif}main{max-width:880px;margin:auto;padding:20px}h1{font-size:26px;margin:0}h2{font-size:18px}p{line-height:1.5;color:#b6c3d3}section{border:1px solid #344354;background:#192330;padding:16px;border-radius:12px;margin-top:16px}button{font:inherit;border:1px solid #4e7497;border-radius:8px;background:#223d58;color:white;padding:12px;cursor:pointer}button:disabled{opacity:.5}pre{white-space:pre-wrap;overflow-wrap:anywhere;font:13px monospace;line-height:1.6}article{border-top:1px solid #344354;padding:12px 0;overflow-wrap:anywhere}.muted{color:#b6c3d3}.bad{color:#ffb4a9}.good{color:#9fe6b0}a{color:#a9d6ff}
</style></head><body><main><h1>CylinderIQ</h1><p>RESEARCH EDITION · S3 commissioning · read-only</p>
<section><button id="refresh">Refresh health and sensors</button><p id="state" role="status">Page loaded. Checking local HTTP...</p><h2>S3 health</h2><pre id="health">Not yet checked.</pre></section>
<section><h2>OneWire sensor registry</h2><p id="registry">Not yet checked.</p><div id="sensors"></div><p>Newly discovered ROMs remain unassigned until explicitly commissioned. No temperature-based automatic mapping.</p></section>
<section><h2>Bench commissioning</h2><p>C6 connection is not required for local S3 sensing. BLE remains enabled for the PoE tablet. No switching, calibration writes, pairing, GPIO changes or automatic assignments are available on this page.</p><a href="/health">Plain HTTP health</a> · <a href="/api/v1/sensors">Registry JSON</a> · <a href="/api/v1/diagnostics/s3">Full S3 diagnostics</a></section>
<script>
"use strict";
const el=id=>document.getElementById(id);
async function request(path,json){
 const controller=new AbortController(), timer=setTimeout(()=>controller.abort(),8000);
 try{const r=await fetch(path,{cache:"no-store",signal:controller.signal});
 if(!r.ok)throw Error("HTTP "+r.status);
 return json?await r.json():await r.text();
 }finally{clearTimeout(timer);}
}
function addSensor(s){
 const a=document.createElement("article"), title=document.createElement("strong"), detail=document.createElement("p");
 title.textContent=s.rom+" · "+s.role;detail.textContent=(s.present?"Present":"Missing")+" | "+s.quality+" | "+(typeof s.temperature_c==="number"?s.temperature_c.toFixed(2)+" °C":"No valid temperature")+" | Errors: "+s.errors;
 if(s.name||s.location)detail.textContent+=" | "+[s.name,s.location].filter(Boolean).join(" / ");
 a.append(title,detail);el("sensors").append(a);
}
async function refresh(){
 el("refresh").disabled=true;el("state").className="muted";el("state").textContent="Reading local S3…";
 el("health").textContent="Checking…";el("registry").textContent="Checking…";el("sensors").replaceChildren();
 let ok=true;
 try{el("health").textContent=await request("/health",false);}catch(e){ok=false;el("health").textContent="Health failed: "+e.message;}
 try{
 let offset=0, revision=null, count=null, bus=null, storage=null, all=[];
 for(let p=0;p<4;p++){
 const r=await request("/api/v1/sensors?offset="+offset,true);
 if(r.v!==1||r.offset!==offset||!Array.isArray(r.sensors)||!Number.isInteger(r.count)||r.count<0||r.count>32)throw Error("Invalid registry response");
 if(p===0){revision=r.revision;count=r.count;bus=r.bus_ok;storage=r.storage_ok;}
 else if(r.revision!==revision||r.count!==count||r.bus_ok!==bus||r.storage_ok!==storage)throw Error("Registry changed during read; refresh");
 all.push(...r.sensors);
 if(r.next_offset===null)break;
 if(!Number.isInteger(r.next_offset)||r.next_offset<=offset||r.next_offset!==all.length||r.next_offset>=count)throw Error("Invalid pagination");
 offset=r.next_offset;
 }
 if(all.length!==count||new Set(all.map(s=>s.rom)).size!==count)throw Error("Incomplete registry");
 el("registry").textContent="Bus: "+(bus?"scan complete":"scan unavailable / incomplete")+" | Storage: "+(storage?"OK":"unavailable")+" | Revision: "+revision+" | "+count+" registered ROMs";
 el("registry").className=bus&&storage?"good":"bad";all.forEach(addSensor);
 if(!bus||!storage)ok=false;
 }catch(e){ok=false;el("registry").className="bad";el("registry").textContent="Registry failed: "+e.message;}
 el("state").className=ok?"good":"bad";el("state").textContent=ok?"Local HTTP and registry responded.":"Check the failed status below; no changes made.";el("refresh").disabled=false;
}
el("refresh").addEventListener("click",refresh);refresh();
</script></main></body></html>)CIQHTML";
const char *get_dashboard_html(void){return s_dashboard_html;}
