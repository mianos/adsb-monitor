#pragma once

// Settings page served at GET /. Reads and writes /config; values are set via
// input.value or textContent, never innerHTML, so stored strings and API data
// can't inject markup.
inline constexpr char kSettingsPage[] = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>ADS-B monitor</title>
<style>
body{font-family:system-ui,sans-serif;max-width:32rem;margin:1.5rem auto;padding:0 1rem;color:#222;background:#fafafa}
h1{font-size:1.3rem;margin-bottom:.2rem}
#info{color:#777;font-size:.85rem;margin-bottom:1.2rem}
fieldset{border:1px solid #ddd;border-radius:6px;margin:0 0 1rem;padding:.6rem 1rem 1rem;background:#fff}
legend{font-weight:600;padding:0 .3rem}
label{display:block;margin-top:.7rem;font-size:.9rem}
input,select,textarea{width:100%;box-sizing:border-box;padding:.45rem;margin-top:.2rem;font-size:1rem;border:1px solid #ccc;border-radius:4px}
input[type=range]{padding:0;border:0;background:#d6dde3 none;border-radius:.3rem;-webkit-appearance:none;appearance:none;height:.5rem;margin:.9rem 0 .4rem}
input[type=range]::-webkit-slider-thumb{-webkit-appearance:none;appearance:none;width:1.5rem;height:1.5rem;border-radius:50%;background:#2563eb;border:2px solid #fff;box-shadow:0 1px 3px rgba(0,0,0,.35)}
input[type=range]::-moz-range-track{height:.5rem;background:#d6dde3;border-radius:.3rem}
input[type=range]::-moz-range-thumb{width:1.3rem;height:1.3rem;border-radius:50%;background:#2563eb;border:2px solid #fff}
#bl{font-weight:600;color:#2563eb}
small{color:#777}
button{padding:.6rem 1.4rem;font-size:1rem;border:0;border-radius:4px;background:#2563eb;color:#fff;cursor:pointer}
#status{margin-left:.8rem}
textarea{font:.8rem/1.4 ui-monospace,Menlo,monospace;min-height:12rem}
table{width:100%;border-collapse:collapse;font-size:.85rem;background:#fff}
td,th{text-align:left;padding:.25rem .4rem;border-bottom:1px solid #eee}
</style></head><body>
<h1>ADS-B monitor</h1>
<div id="info">&nbsp;</div>
<form id="f">
<fieldset><legend>Device</legend>
<label>Hostname<input name="hostname" required pattern="[A-Za-z0-9]([A-Za-z0-9-]{0,30}[A-Za-z0-9])?">
<small>Changing it restarts the monitor; it then answers as &lt;name&gt;.mianos.com</small></label>
<label>Brightness <output id="bl">80</output>%<input name="brightness" type="range" min="1" max="100" step="1" required></label>
<label>Timezone (POSIX TZ)<input name="tz" required>
<small>Sydney: AEST-10AEDT,M10.1.0,M4.1.0/3</small></label>
</fieldset>
<fieldset><legend>Location (centre of the radar)</legend>
<label>Latitude<input name="latitude" inputmode="decimal" required><small>South is negative</small></label>
<label>Longitude<input name="longitude" inputmode="decimal" required><small>East is positive</small></label>
<label>Range<select name="radius_nm"><option value="5">5 nm</option><option value="10">10 nm</option><option value="25">25 nm</option><option value="50">50 nm</option></select>
<small>Aircraft within this distance are fetched; it is also the radar's outer ring. These are the ranges the coastline was generated for &mdash; change them in tools/coastgen.py and regenerate.</small></label>
<label>On the ground<select name="ground"><option value="1">Group into count badges</option><option value="2">Show each one</option><option value="0">Hide</option></select>
<small>Parked aircraft crowd airports. Grouped badges split apart as you zoom in.</small></label>
<label>Units<select name="units"><option value="0">Aviation (ft, nm, kt)</option><option value="1">Metric (m, km, km/h)</option></select></label>
<label>Radar sweep<select name="sweep"><option value="1">On</option><option value="0">Off</option></select>
<small>With the sweep on, each aircraft moves when the beam passes it.</small></label>
<label>Coastline<select name="coast"><option value="1">On</option><option value="0">Off</option></select>
<small>Drawn from data cut for the location and range above. Moving either needs <code>tools/coastgen.py</code> and a rebuild.</small></label>
</fieldset>
<fieldset><legend>Data source</legend>
<label>Provider<select name="provider"></select></label>
<label>Providers (JSON)<textarea name="providers" spellcheck="false"></textarea>
<small>Each entry: "url" with {lat} {lon} {nm} filled in, "poll_s" seconds between requests (default 5),
optional "headers" such as {"api-auth":"key"}. For a local receiver use http://&lt;host&gt;/data/aircraft.json.
adsb.lol allows 500 requests a day without a key. Headers are visible to anyone who can open this page.</small></label>
</fieldset>
<button>Save</button><span id="status"></span>
</form>
<fieldset><legend>Wi-Fi</legend>
<p id="wnet" style="margin:.1rem 0 .6rem;font-size:.9rem"></p>
<button type="button" id="wf" style="background:#b91c1c">Forget Wi-Fi and restart</button>
<small style="display:block;margin-top:.5rem">Clears the stored network. The monitor comes back as the <b>adsb-setup</b> access point: join it from a phone or laptop and the setup page opens by itself.</small>
</fieldset>
<fieldset><legend>Firmware</legend>
<input id="fwf" type="file" accept=".bin,application/octet-stream">
<button type="button" id="up" style="margin-top:.6rem">Upload and restart</button><span id="upst"></span>
<small style="display:block;margin-top:.5rem">The <code>adsb-monitor.bin</code> from a build. It is written to the other OTA slot and the monitor restarts into it; if it never reaches the network it rolls back to this one.</small>
</fieldset>
<p><button type="button" id="rb" style="background:#6b7280">Restart</button></p>
<h2 style="font-size:1.1rem">Aircraft now</h2>
<table><thead><tr><th>Flight</th><th>Type</th><th>Alt ft</th><th>nm</th><th>Brg</th></tr></thead><tbody id="ac"></tbody></table>
<script>
const f=document.getElementById('f'),st=document.getElementById('status');
const ints=['radius_nm','brightness','ground','units','sweep','coast'];
const pv=f.elements.provider,pt=f.elements.providers;
function table(){try{const t=JSON.parse(pt.value);return t&&typeof t==='object'&&!Array.isArray(t)?t:null;}catch(e){return null;}}
function options(want){const t=table();if(!t)return;const keep=want??pv.value;pv.replaceChildren();
 for(const k of Object.keys(t)){const o=document.createElement('option');o.value=o.textContent=k;pv.appendChild(o);}
 if(Object.keys(t).includes(keep))pv.value=keep;}
pt.addEventListener('input',()=>options());
function fill(c){for(const[k,v]of Object.entries(c)){if(k==='provider'||!f.elements[k])continue;
 if(k==='providers'){let t=v;try{t=JSON.stringify(JSON.parse(v),null,1);}catch(e){}pt.value=t;}else f.elements[k].value=v;}
 options(c.provider);showB();}
const bs=f.elements.brightness,bl=document.getElementById('bl');
let bt=0;
function showB(){bl.textContent=bs.value;}
bs.addEventListener('input',()=>{showB();clearTimeout(bt);
 bt=setTimeout(()=>{fetch('/brightness',{method:'POST',headers:{'Content-Type':'application/json'},
  body:JSON.stringify({brightness:Number(bs.value)})}).catch(()=>{});},250);});
let cfg={},hlt={};
function info(){const h=hlt,c=cfg;
 let s='Firmware '+h.version+' on '+h.partition+', up '+Math.round(h.uptime_s/60)+' min, data from '+h.provider+(h.feed_error?' ('+h.feed_error+')':'');
 const name=c.hostname||'',ip=h.ip||'';
 const where=(name?'http://'+name+'.local':'')+(name&&ip?' / ':'')+ip;
 document.getElementById('info').textContent=where?s+' — '+where:s;
 document.getElementById('wnet').textContent=ip?('On the network at '+ip+(name?' ('+name+'.local)':'')):'Not on a network yet.';}
fetch('/config').then(r=>r.json()).then(c=>{cfg=c;fill(c);info();}).catch(()=>st.textContent='Could not load settings');
fetch('/healthz').then(r=>r.json()).then(h=>{hlt=h;info();}).catch(()=>{});
function loadAircraft(){fetch('/aircraft').then(r=>r.json()).then(d=>{
 const tb=document.getElementById('ac');tb.replaceChildren();
 for(const a of d.aircraft){const tr=document.createElement('tr');
  for(const v of[a.flight||a.hex,a.type,a.alt_ft??'',a.dist_nm,a.bearing]){const td=document.createElement('td');td.textContent=v;tr.appendChild(td);}
  tb.appendChild(tr);}}).catch(()=>{});}
loadAircraft();setInterval(loadAircraft,10000);
f.addEventListener('submit',async e=>{
 e.preventDefault();
 let t;try{t=JSON.parse(pt.value);}catch(err){st.textContent='Providers JSON: '+err.message;return;}
 st.textContent='Saving...';
 const body={};for(const el of f.elements){if(!el.name)continue;body[el.name]=ints.includes(el.name)?Number(el.value):el.value.trim();}
 body.providers=JSON.stringify(t);
 try{const r=await fetch('/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
  const j=await r.json();if(!r.ok)throw new Error(j.error||r.status);
  fill(j);st.textContent=j.rebooting?'Saved, restarting...':'Saved';
 }catch(err){st.textContent='Failed: '+err.message;}
});
document.getElementById('rb').addEventListener('click',async()=>{
 if(!confirm('Restart the monitor?'))return;
 st.textContent='Restarting...';
 try{await fetch('/reboot',{method:'POST'});}catch(e){}
 setTimeout(()=>location.reload(),8000);
});
document.getElementById('wf').addEventListener('click',async()=>{
 if(!confirm('Forget the stored Wi-Fi network and restart?'))return;
 st.textContent='Clearing Wi-Fi...';
 try{await fetch('/reset',{method:'POST'});}catch(e){}
 document.getElementById('wnet').textContent='Wi-Fi cleared. Join the "adsb-setup" network; the setup page opens by itself.';
 document.getElementById('wf').disabled=true;
});
document.getElementById('up').addEventListener('click',()=>{
 const file=document.getElementById('fwf').files[0],out=document.getElementById('upst');
 if(!file){out.textContent='Choose the .bin first.';return;}
 if(!confirm('Upload '+file.name+' ('+Math.round(file.size/1024)+' KB) and restart?'))return;
 const x=new XMLHttpRequest();
 x.open('POST','/firmware');
 x.setRequestHeader('Content-Type','application/octet-stream');
 x.upload.onprogress=e=>{if(e.lengthComputable)out.textContent='Uploading '+Math.round(100*e.loaded/e.total)+'%';};
 x.onload=()=>{let t=x.responseText;try{t=JSON.parse(t).status||t;}catch(e){}
  out.textContent=(x.status===200?'Uploaded, restarting into the new image...':'Failed: ')+t;
  if(x.status===200)setTimeout(()=>location.reload(),20000);};
 x.onerror=()=>{out.textContent='Upload failed: connection lost (the old image is still running).';};
 out.textContent='Uploading...';
 x.send(file);
});
</script></body></html>)HTML";
