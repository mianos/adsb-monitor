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
#ctlbtns{display:flex;flex-wrap:wrap;gap:.35rem}
#ctlbtns button{padding:.5rem 1rem;font-size:.95rem}
#status{margin-left:.8rem}
textarea{font:.8rem/1.4 ui-monospace,Menlo,monospace;min-height:12rem}
table{width:100%;border-collapse:collapse;font-size:.85rem;background:#fff}
td,th{text-align:left;padding:.25rem .4rem;border-bottom:1px solid #eee}
#lmap{display:block;width:100%;max-width:420px;margin:.6rem auto 0;border-radius:50%;background:#050d08;touch-action:none;cursor:crosshair}
#llist{list-style:none;margin:.5rem 0 0;padding:0}
#llist li{display:flex;gap:.45rem;align-items:center;padding:.35rem 0;border-bottom:1px solid #eee}
#llist canvas{width:36px;height:36px;flex:none;border-radius:4px;background:#0b1a10;cursor:pointer}
#llist li.sel canvas{outline:2px solid #2563eb;outline-offset:1px}
#llist .meta{display:flex;flex-wrap:wrap;gap:.3rem;align-items:center;flex:1}
#llist .meta input[type=text]{width:7.5rem;margin:0}
#llist .meta input.num{width:5.2rem;font-size:.8rem}
#llist .meta input[type=color]{width:2.1rem;height:2.1rem;padding:0;border:1px solid #ccc;border-radius:4px;background:none}
#llist .del{padding:.25rem .5rem;font-size:.9rem;background:#b91c1c;flex:none}
</style></head><body>
<h1>ADS-B monitor</h1>
<div id="info">&nbsp;</div>
<fieldset id="ctlbox"><legend>Blinds &amp; lights</legend>
<div id="ctlbtns">
<button type="button" data-cmd="light_on">Light on</button>
<button type="button" data-cmd="light_off">Light off</button>
<button type="button" data-cmd="desk_on">Desk on</button>
<button type="button" data-cmd="desk_off">Desk off</button>
<button type="button" data-cmd="blind_up">&#9650; Up</button>
<button type="button" data-cmd="blind_stop">&#9632; Stop</button>
<button type="button" data-cmd="blind_down">&#9660; Down</button>
</div>
<p><small id="ctlst">&nbsp;</small></p>
</fieldset>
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
<fieldset><legend>Landmarks</legend>
<canvas id="lmap" width="420" height="420"></canvas>
<p id="lmapnote" style="margin:.5rem 0 .2rem;font-size:.85rem;color:#666">Click the map to place the selected landmark; drag one to move it.</p>
<label>Colour for new landmarks <input id="lcolour" type="color" value="#f2b134" style="width:3rem;padding:0;height:2.1rem"></label>
<label>Size for new landmarks: <output id="lsizeo">24</output> px
<input id="lsize" type="range" min="12" max="48" step="2" value="24">
<small>Drawn at this size, untouched: 12 px is a speck at arm's length, 24 reads as a town, 48 covers a harbour. Bigger carries more detail and takes more of the 8 KB — sixteen fit at 32 px, seven at 48, and all twenty-four at 16. On the 4" panel they come out at about half.</small></label>
<label>Add from an SVG or PNG
<input id="lfile" type="file" accept=".svg,image/svg+xml,.png,image/png" multiple>
<small>One landmark per file. The ink is cropped and scaled; black on transparent works best, and so does a white glyph on a transparent background.</small></label>
<ul id="llist"></ul>
<p><button type="button" id="lsave">Save landmarks</button><span id="lst"></span></p>
<small>Stored on the monitor and drawn at every boot, before Wi-Fi is up. The set shares 8 KB of flash with nothing else, which is about a dozen glyphs at this size.</small>
<small>The four on this monitor: control tower, arch bridge, opera house and city, from <a href="https://game-icons.net" target="_blank" rel="noopener">game-icons.net</a> by Delapouite, CC BY 3.0.</small>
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
 options(c.provider);showB();lcfg(c);}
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
fetch('/healthz').then(r=>r.json()).then(h=>{hlt=h;if(h.glyph_px)L.kpx=h.glyph_px;info();drawMap();}).catch(()=>{});
function loadAircraft(){fetch('/aircraft').then(r=>r.json()).then(d=>{
 const tb=document.getElementById('ac');tb.replaceChildren();
 for(const a of d.aircraft){const tr=document.createElement('tr');
  // The feed carries the distance as a float and the row printed
  // 2.0999999046325684: one decimal for the distance, whole numbers for the
  // rest. A non-number ("ground") is passed through as it came.
  const f1=v=>Number.isFinite(v)?v.toFixed(1):(v??'');
  const r0=v=>Number.isFinite(v)?String(Math.round(v)):(v??'');
  for(const v of[a.flight||a.hex,a.type,r0(a.alt_ft),f1(a.dist_nm),r0(a.bearing)]){const td=document.createElement('td');td.textContent=v;tr.appendChild(td);}
  tb.appendChild(tr);}}).catch(()=>{});}
loadAircraft();setInterval(loadAircraft,10000);

/* ---------- landmarks ---------- */
const lmap=document.getElementById('lmap'),lctx=lmap.getContext('2d');
const llist=document.getElementById('llist'),lstEl=document.getElementById('lst');
const LW=lmap.width,LH=lmap.height,LCX=LW/2,LCY=LH/2,LR=Math.round(LW/2-14);
const L={glyphs:[],sel:-1,home:null,range:25,coast:null,kpx:32};
const lsize=document.getElementById('lsize'),lsizeo=document.getElementById('lsizeo');
lsize.oninput=()=>{lsizeo.textContent=lsize.value;};
const NM_PER_DEG_LAT=60;

const LCRC=(()=>{const t=new Uint32Array(256);for(let n=0;n<256;n++){let c=n;for(let k=0;k<8;k++)c=(c&1)?(0xEDB88320^(c>>>1)):(c>>>1);t[n]=c>>>0;}return t;})();
function lcrc32(b){let c=0xFFFFFFFF;for(let i=0;i<b.length;i++)c=LCRC[(c^b[i])&255]^(c>>>8);return (c^0xFFFFFFFF)>>>0;}

function hex565(h){const n=parseInt(h.slice(1),16);return (((n>>16)&255)>>3)<<11|(((n>>8)&255)>>2)<<5|((n&255)>>3);}
function rgb565(n){return [Math.round(((n>>11)&31)*255/31),Math.round(((n>>5)&63)*255/63),Math.round((n&31)*255/31)];}
function hex565s(n){const c=rgb565(n);return '#'+c.map(v=>v.toString(16).padStart(2,'0')).join('');}

function lpack(){
  const n=L.glyphs.length,rec=32,hdr=24;
  let total=hdr+n*rec;
  for(const g of L.glyphs)total+=Math.ceil(g.w/2)*g.h;
  const b=new Uint8Array(total),dv=new DataView(b.buffer);
  dv.setUint32(0,0x31594C47,true);dv.setUint16(4,1,true);dv.setUint16(6,24,true);
  dv.setUint16(16,n,true);
  let p=hdr+n*rec;
  L.glyphs.forEach((g,i)=>{
    const r=hdr+i*rec;
    dv.setInt32(r,Math.round(g.lat*1e7),true);
    dv.setInt32(r+4,Math.round(g.lon*1e7),true);
    dv.setUint16(r+8,g.rgb565,true);
    b[r+10]=g.w;b[r+11]=g.h;
    dv.setUint32(r+12,p-hdr,true);
    const nm=new TextEncoder().encode(g.name.slice(0,16));
    b.set(nm,r+16);
    const stride=Math.ceil(g.w/2);
    for(let y=0;y<g.h;y++)for(let x=0;x<g.w;x+=2){
      const hi=g.mask[y*g.w+x]||0,lo=(x+1<g.w?(g.mask[y*g.w+x+1]||0):0);
      b[p+y*stride+(x>>1)]=(hi<<4)|lo;
    }
    p+=stride*g.h;
  });
  dv.setUint32(8,total-hdr,true);
  dv.setUint32(12,lcrc32(b.subarray(hdr)),true);
  return b;
}

function lunpack(b){
  const dv=new DataView(b.buffer,b.byteOffset,b.byteLength);
  if(b.length<24||dv.getUint32(0,true)!==0x31594C47||dv.getUint16(4,true)!==1||dv.getUint16(6,true)!==24)
    throw new Error('not a landmark set');
  if(dv.getUint32(8,true)+24!==b.length)throw new Error('length mismatch');
  const n=dv.getUint16(16,true);
  if(n>24||24+n*32>b.length)throw new Error('record table overruns the blob');
  const out=[];
  for(let i=0;i<n;i++){
    const r=24+i*32,w=b[r+10],h=b[r+11],off=dv.getUint32(r+12,true);
    const stride=Math.ceil(w/2);
    if(w<1||w>64||h<1||h>64||24+off+stride*h>b.length)throw new Error('mask overruns the blob');
    const mask=new Uint8Array(w*h);
    for(let y=0;y<h;y++)for(let x=0;x<w;x++){
      const byte=b[24+off+y*stride+(x>>1)];
      mask[y*w+x]=(x&1)?(byte&15):(byte>>4);
    }
    let name='';for(let c=0;c<16;c++){const ch=b[r+16+c];if(!ch)break;name+=String.fromCharCode(ch);}
    out.push({lat:dv.getInt32(r,true)/1e7,lon:dv.getInt32(r+4,true)/1e7,
              rgb565:dv.getUint16(r+8,true),w:w,h:h,mask:mask,name:name});
  }
  return out;
}

/* Great-circle range and bearing, the same numbers the scope projects. */
function lrange(lat1,lon1,lat2,lon2){
  const R=3440.065,d=Math.PI/180;
  const p1=lat1*d,p2=lat2*d,dp=p2-p1,dl=(lon2-lon1)*d;
  const a=Math.sin(dp/2)**2+Math.cos(p1)*Math.cos(p2)*Math.sin(dl/2)**2;
  const dist=2*R*Math.atan2(Math.sqrt(a),Math.sqrt(1-a));
  const br=Math.atan2(Math.sin(dl)*Math.cos(p2),Math.cos(p1)*Math.sin(p2)-Math.sin(p1)*Math.cos(p2)*Math.cos(dl));
  return {d:dist,b:(br/d+360)%360};
}
function lproj(lat,lon){
  const rb=lrange(L.home.lat,L.home.lon,lat,lon);
  const e=rb.d*Math.sin(rb.b*Math.PI/180),n=rb.d*Math.cos(rb.b*Math.PI/180);
  return {x:LCX+e/L.range*LR,y:LCY-n/L.range*LR,d:rb.d};
}
function lunproj(x,y){
  const e=(x-LCX)*L.range/LR,n=-(y-LCY)*L.range/LR;
  const d=Math.hypot(e,n),br=Math.atan2(e,n),D=d/3440.065;
  const f1=L.home.lat*Math.PI/180,l1=L.home.lon*Math.PI/180;
  const f2=Math.asin(Math.sin(f1)*Math.cos(D)+Math.cos(f1)*Math.sin(D)*Math.cos(br));
  const l2=l1+Math.atan2(Math.sin(br)*Math.sin(D)*Math.cos(f1),Math.cos(D)-Math.sin(f1)*Math.sin(f2));
  const lon=((l2*180/Math.PI+540)%360)-180;
  return {lat:f2*180/Math.PI,lon:lon};
}

/* The mask at the size the panel draws it, in this glyph's colour. */
function glyphCanvas(g,px){
  const c=document.createElement('canvas');c.width=g.w;c.height=g.h;
  const x=c.getContext('2d'),img=x.createImageData(g.w,g.h),rgb=rgb565(g.rgb565);
  for(let i=0;i<g.w*g.h;i++){
    img.data[4*i]=rgb[0];img.data[4*i+1]=rgb[1];img.data[4*i+2]=rgb[2];
    img.data[4*i+3]=g.mask[i]*17;
  }
  x.putImageData(img,0,0);
  if(Math.abs(px-g.w)<=1&&Math.abs(px-g.h)<=1)return c;
  const s=document.createElement('canvas');s.width=px;s.height=px;
  const sx=s.getContext('2d');sx.imageSmoothingEnabled=true;
  const k=Math.min(px/g.w,px/g.h);
  sx.drawImage(c,(px-g.w*k)/2,(px-g.h*k)/2,g.w*k,g.h*k);
  return s;
}

/* Ink from an uploaded image: alpha when the file is transparent, otherwise
   darkness, so a black glyph on white and a white glyph on transparent both
   come out as a mask. */
function maskFromImage(img,target){
  const S=96,c=document.createElement('canvas');c.width=S;c.height=S;
  const x=c.getContext('2d');
  const iw=img.naturalWidth||img.width||S,ih=img.naturalHeight||img.height||S;
  const k=Math.min(S/iw,S/ih),dw=Math.max(1,Math.round(iw*k)),dh=Math.max(1,Math.round(ih*k));
  x.drawImage(img,Math.round((S-dw)/2),Math.round((S-dh)/2),dw,dh);
  const d=x.getImageData(0,0,S,S).data;
  let transparent=false;
  for(let i=3;i<d.length;i+=4)if(d[i]<250){transparent=true;break;}
  // Opaque artwork is either ink on white or a white glyph on black. The four
  // corners say which: a black frame means the bright pixels are the glyph, as
  // on every game-icons.net file.
  let darkFrame=0;
  for(const i of [0,S-1,S*(S-1),S*S-1]){
    const a=d[4*i+3]/255;
    const l=(0.2126*d[4*i]+0.7152*d[4*i+1]+0.0722*d[4*i+2])/255;
    if(a>0.9&&l<0.2)darkFrame++;
  }
  const lightInk=!transparent&&darkFrame>=3;
  const ink=new Float32Array(S*S);
  let bx0=S,bx1=-1,by0=S,by1=-1;
  for(let y=0;y<S;y++)for(let xx=0;xx<S;xx++){
    const i=y*S+xx,a=d[4*i+3]/255;
    const lum=(0.2126*d[4*i]+0.7152*d[4*i+1]+0.0722*d[4*i+2])/255;
    const v=transparent?a:(lightInk?lum*a:a*(1-lum));
    ink[i]=v;
    if(v>0.04){if(xx<bx0)bx0=xx;if(xx>bx1)bx1=xx;if(y<by0)by0=y;if(y>by1)by1=y;}
  }
  if(bx1<bx0||by1<by0)return null;
  const bw=bx1-bx0+1,bh=by1-by0+1;
  const scale=Math.min(target,96)/Math.max(bw,bh);
  const w=Math.max(1,Math.round(bw*scale)),h=Math.max(1,Math.round(bh*scale));
  const mask=new Uint8Array(w*h);
  for(let y=0;y<h;y++){
    const sy0=by0+Math.floor(y*bh/h),sy1=by0+Math.max(1,Math.floor((y+1)*bh/h));
    for(let xx=0;xx<w;xx++){
      const sx0=bx0+Math.floor(xx*bw/w),sx1=bx0+Math.max(1,Math.floor((xx+1)*bw/w));
      let sum=0,n=0,peak=0;
      for(let sy=sy0;sy<sy1;sy++)for(let sx=sx0;sx<sx1;sx++){const v=ink[sy*S+sx];sum+=v;n++;if(v>peak)peak=v;}
      // A one-pixel stroke in a four-pixel cell averages to a quarter, so a small
      // glyph came out as a faint smudge. Weighting the cell's peak keeps the
      // stroke: filled areas are unchanged, thin ones survive the shrink.
      const mean=n?sum/n:0;
      mask[y*w+xx]=Math.max(0,Math.min(15,Math.round(Math.max(mean,0.85*peak)*15)));
    }
  }
  return {w:w,h:h,mask:mask};
}

// The mask is authored in 600-scope pixels; the panel draws kpx/32 of that, and
// the preview maps the panel's radius onto LR. So this is the same footprint the
// scope shows, not the size of the file.
function drawnPx(g){
  const blobR=L.coast?L.coast.radius:290;
  return Math.max(6,Math.round(g.w*L.kpx/32*LR/blobR));
}

function drawMap(){
  lctx.clearRect(0,0,LW,LH);
  lctx.fillStyle='#050d08';
  lctx.beginPath();lctx.arc(LCX,LCY,LR,0,Math.PI*2);lctx.fill();
  if(!L.home)return;
  lctx.strokeStyle='#1f4d2b';lctx.lineWidth=1;
  for(let i=1;i<=3;i++){lctx.beginPath();lctx.arc(LCX,LCY,LR*i/3,0,Math.PI*2);lctx.stroke();}
  lctx.beginPath();lctx.moveTo(LCX-LR,LCY);lctx.lineTo(LCX+LR,LCY);
  lctx.moveTo(LCX,LCY-LR);lctx.lineTo(LCX,LCY+LR);lctx.stroke();
  lctx.fillStyle='#7fa8c7';lctx.font='12px system-ui';lctx.textAlign='left';
  lctx.fillText('N',LCX+4,LCY-LR+12);
  if(L.coast)drawCoast();
  lctx.fillStyle='#dfe9e3';lctx.beginPath();lctx.arc(LCX,LCY,3,0,Math.PI*2);lctx.fill();
  L.glyphs.forEach((g,i)=>{
    const p=lproj(g.lat,g.lon);
    if(p.d>L.range*1.1)return;
    const px=drawnPx(g);
    const c=glyphCanvas(g,px);
    lctx.globalAlpha=0.95;
    lctx.drawImage(c,Math.round(p.x-px/2),Math.round(p.y-px/2));
    lctx.globalAlpha=1;
    if(i===L.sel){
      lctx.strokeStyle='#2563eb';lctx.lineWidth=1.5;
      lctx.beginPath();lctx.arc(p.x,p.y,px/2+3,0,Math.PI*2);lctx.stroke();
    }
  });
}

function parseCoast(b){
  const dv=new DataView(b.buffer,b.byteOffset,b.byteLength);
  if(b.length<40||dv.getUint32(0,true)!==0x54534341||dv.getUint16(4,true)!==1||dv.getUint16(6,true)!==40)
    return null;
  const payload=dv.getUint32(8,true);
  if(payload+40>b.length)return null;
  const scope=dv.getUint16(24,true),radius=dv.getUint16(26,true);
  const scales=b[28],nLines=dv.getUint16(32,true),nDelta=dv.getUint16(34,true);
  if(scales<1||scales>8||nLines>20000)return null;
  const need=4*scales+2*(scales+1)+2*nLines+2*nLines+nLines+(nLines&1)+2*(nLines+1)+nDelta;
  if(40+need>b.length)return null;
  let p=40;
  const ranges=[];
  for(let i=0;i<scales;i++){ranges.push(dv.getFloat32(p,true));p+=4;}
  const start=[];for(let i=0;i<=scales;i++){start.push(dv.getUint16(p,true));p+=2;}
  const lx=new Int16Array(nLines),ly=new Int16Array(nLines);
  for(let i=0;i<nLines;i++){lx[i]=dv.getInt16(p,true);p+=2;}
  for(let i=0;i<nLines;i++){ly[i]=dv.getInt16(p,true);p+=2;}
  const land=new Int8Array(nLines);
  for(let i=0;i<nLines;i++){land[i]=dv.getInt8(p);p+=1;}
  if(nLines&1)p+=1;
  const ld=new Uint16Array(nLines+1);
  for(let i=0;i<=nLines;i++){ld[i]=dv.getUint16(p,true);p+=2;}
  const dl=new Int8Array(b.buffer,b.byteOffset+p,Math.min(nDelta,b.length-p));
  return {scope:scope,radius:radius,lat:dv.getInt32(16,true)/1e7,lon:dv.getInt32(20,true)/1e7,
          ranges:ranges,start:start,lx:lx,ly:ly,land:land,ld:ld,dl:dl};
}

function drawCoast(){
  const c=L.coast;
  if(Math.abs(c.lat-L.home.lat)>0.001||Math.abs(c.lon-L.home.lon)>0.001)return;
  let best=0;
  for(let i=1;i<c.ranges.length;i++)if(Math.abs(c.ranges[i]-L.range)<Math.abs(c.ranges[best]-L.range))best=i;
  const k=LR/c.radius;
  lctx.strokeStyle='rgba(60,120,86,0.85)';lctx.lineWidth=1;
  lctx.beginPath();
  for(let i=c.start[best];i<c.start[best+1]&&i<c.lx.length;i++){
    let x=c.lx[i],y=c.ly[i];
    lctx.moveTo(LCX+x*k,LCY+y*k);
    let guard=0;
    for(let d=c.ld[i];d<c.ld[i+1]&&d+1<c.dl.length&&guard<4096;d+=2,guard++){
      x+=c.dl[d];y+=c.dl[d+1];
      lctx.lineTo(LCX+x*k,LCY+y*k);
    }
  }
  lctx.stroke();
}

function renderList(){
  llist.replaceChildren();
  L.glyphs.forEach((g,i)=>{
    const li=document.createElement('li');
    const th=glyphCanvas(g,36);th.title='Select';
    th.addEventListener('click',()=>{L.sel=i;renderList();drawMap();});
    const meta=document.createElement('div');meta.className='meta';
    const name=document.createElement('input');name.type='text';name.maxLength=16;name.value=g.name;name.title='Name';
    name.addEventListener('input',()=>{g.name=name.value.slice(0,16);});
    const col=document.createElement('input');col.type='color';col.value=hex565s(g.rgb565);col.title='Colour';
    col.addEventListener('input',()=>{g.rgb565=hex565(col.value);drawMap();});
    const lat=document.createElement('input');lat.type='text';lat.className='num';lat.value=g.lat.toFixed(5);lat.title='Latitude';
    lat.addEventListener('change',()=>{const v=Number(lat.value);if(Number.isFinite(v)&&Math.abs(v)<=90){g.lat=v;drawMap();}else lat.value=g.lat.toFixed(5);});
    const lon=document.createElement('input');lon.type='text';lon.className='num';lon.value=g.lon.toFixed(5);lon.title='Longitude';
    lon.addEventListener('change',()=>{const v=Number(lon.value);if(Number.isFinite(v)&&Math.abs(v)<=180){g.lon=v;drawMap();}else lon.value=g.lon.toFixed(5);});
    const del=document.createElement('button');del.type='button';del.className='del';del.textContent='Remove';
    del.addEventListener('click',()=>{L.glyphs.splice(i,1);if(L.sel>=L.glyphs.length)L.sel=L.glyphs.length-1;renderList();drawMap();});
    meta.append(name,col,lat,lon);
    li.append(th,meta,del);
    if(i===L.sel)li.classList.add('sel');
    llist.appendChild(li);
  });
}

let lDrag=-1;
function lPoint(e){
  const r=lmap.getBoundingClientRect();
  return {x:(e.clientX-r.left)*LW/r.width,y:(e.clientY-r.top)*LH/r.height};
}
lmap.addEventListener('pointerdown',e=>{
  if(!L.home)return;
  const p=lPoint(e);
  let best=-1,bd=15*15;
  L.glyphs.forEach((g,i)=>{const q=lproj(g.lat,g.lon);const d=(q.x-p.x)**2+(q.y-p.y)**2;if(d<bd){bd=d;best=i;}});
  if(best<0){
    if(L.sel<0){lstEl.textContent='Add a landmark first.';return;}
    best=L.sel;
    const ll=lunproj(p.x,p.y);
    L.glyphs[best].lat=ll.lat;L.glyphs[best].lon=ll.lon;
  }
  L.sel=best;lDrag=best;lmap.setPointerCapture(e.pointerId);
  renderList();drawMap();
});
lmap.addEventListener('pointermove',e=>{
  if(lDrag<0)return;
  const p=lPoint(e),ll=lunproj(p.x,p.y);
  L.glyphs[lDrag].lat=ll.lat;L.glyphs[lDrag].lon=ll.lon;
  drawMap();
});
lmap.addEventListener('pointerup',()=>{if(lDrag>=0){lDrag=-1;renderList();}});
lmap.addEventListener('pointercancel',()=>{lDrag=-1;});

/* An SVG without width and height gets a 300x150 box from the browser and the
   glyph comes out squashed. Give it the viewBox's own numbers first. */
async function loadGlyphFile(file){
  if(!(file.type==='image/svg+xml'||/\.svg$/i.test(file.name)))return file;
  let txt=await file.text();
  if(!/\bwidth\s*=/.test(txt)||!/\bheight\s*=/.test(txt)){
    const m=txt.match(/viewBox\s*=\s*["']([^"']+)["']/);
    if(m){
      const p=m[1].trim().split(/[\s,]+/).map(Number);
      if(p.length===4&&p[2]>0&&p[3]>0){
        txt=txt.replace(/<svg\b/i,'<svg width="'+p[2]+'" height="'+p[3]+'"');
      }
    }
  }
  return new File([txt],file.name,{type:'image/svg+xml'});
}

document.getElementById('lfile').addEventListener('change',async e=>{
  const files=[...e.target.files];
  if(!files.length)return;
  lstEl.textContent='';
  for(const original of files){
    const file=await loadGlyphFile(original);
    const img=new Image();
    img.onload=()=>{
      const m=maskFromImage(img,Number(document.getElementById('lsize').value)||32);
      URL.revokeObjectURL(img.src);
      if(!m){lstEl.textContent='No ink found in '+file.name;return;}
      if(L.glyphs.length>=24){lstEl.textContent='At most 24 landmarks.';return;}
      const base=file.name.replace(/\.[^.]+$/,'').slice(0,16)||'landmark';
      L.glyphs.push({name:base,lat:L.home.lat,lon:L.home.lon,
                     rgb565:hex565(document.getElementById('lcolour').value),w:m.w,h:m.h,mask:m.mask});
      L.sel=L.glyphs.length-1;
      renderList();drawMap();
    };
    img.onerror=()=>{lstEl.textContent='Could not read '+file.name;};
    img.src=URL.createObjectURL(file);
  }
  e.target.value='';
});

document.getElementById('lsave').addEventListener('click',async()=>{
  if(!L.home){lstEl.textContent='The settings have not loaded yet.';return;}
  try{
    if(L.glyphs.length>24)throw new Error('at most 24 landmarks');
    const b=lpack();
    if(b.length>8180)throw new Error('the set is '+b.length+' bytes; the monitor holds 8180');
    lstEl.textContent='Saving '+b.length+' bytes...';
    const r=await fetch('/glyphs.bin',{method:'POST',headers:{'Content-Type':'application/octet-stream'},body:b});
    const j=await r.json().catch(()=>({}));
    if(!r.ok)throw new Error(j.error||('HTTP '+r.status));
    lstEl.textContent='Saved '+j.count+' landmark'+(j.count===1?'':'s')+', '+j.bytes+' bytes'+
      (j.stored?'':' (RAM only: too big for the flash slot)');
  }catch(err){lstEl.textContent='Failed: '+err.message;}
});

function lcfg(c){
  const lat=Number(c.latitude),lon=Number(c.longitude),nm=Number(c.radius_nm);
  if(Number.isFinite(lat)&&Number.isFinite(lon)){
    L.home={lat:lat,lon:lon};
    if(Number.isFinite(nm)&&nm>0)L.range=nm;
  }
  const note=document.getElementById('lmapnote');
  if(note)note.textContent='Click the map to place the selected landmark; drag one to move it. The rings are '+
    [1,2,3].map(i=>(L.range*i/3).toFixed(L.range<10?1:0)).join(', ')+' nm.';
  drawMap();
}

fetch('/glyphs.bin',{cache:'no-store'}).then(r=>r.ok?r.arrayBuffer():null).then(b=>{
  if(b){try{L.glyphs=lunpack(new Uint8Array(b));}catch(err){lstEl.textContent='Stored set unreadable: '+err.message;}}
  L.sel=L.glyphs.length?0:-1;
  renderList();drawMap();
}).catch(()=>{});

fetch('/coast.bin',{cache:'no-store'}).then(r=>r.ok?r.arrayBuffer():null).then(b=>{
  L.coast=b?parseCoast(new Uint8Array(b)):null;
  drawMap();
}).catch(()=>{L.coast=null;});

// The landmark rows live inside this form; Enter in one of them should not save
// the settings.
f.addEventListener('keydown',e=>{if(e.key==='Enter'&&e.target&&e.target.closest&&e.target.closest('#llist'))e.preventDefault();});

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
// Interim blinds/lights control menu: POST /ctl?cmd=... publishes over MQTT.
(function(){
  const box=document.getElementById('ctlbox'); if(!box)return;
  const cs=document.getElementById('ctlst');
  box.querySelectorAll('button[data-cmd]').forEach(b=>b.addEventListener('click',async()=>{
    cs.textContent='sending...';
    try{
      const r=await fetch('/ctl?cmd='+encodeURIComponent(b.dataset.cmd),{method:'POST'});
      const j=await r.json();
      cs.textContent=j.ok?('sent: '+b.textContent.trim()):('failed: '+(j.error||('HTTP '+r.status)));
    }catch(e){cs.textContent='failed: '+e;}
    setTimeout(()=>{cs.textContent='';},5000);
  }));
})();
</script></body></html>)HTML";
