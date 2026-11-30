"""The map service: a coordinate pair in, a coastline blob out.

The generator is `coastgen.py` — the same tool that bakes `Coastline600.h` into the
firmware — run as a subprocess with `--format bin`. Nothing here re-implements the
geometry, so a blob served from this box and a header compiled into a board cannot
disagree about where the coast is.

First request for a coordinate pair fetches 6.4 MB from Overpass and takes 10-60 s.
Every request after that is a file read. The cache key includes the generator's own
hash, so editing `coastgen.py` invalidates everything it produced rather than mixing
maps from two geometries.
"""

import hashlib
import math
import os
import re
import shutil
import subprocess
import threading
import time
from pathlib import Path

from fastapi import FastAPI, HTTPException, Query, Response
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import FileResponse, HTMLResponse

SERVICE_VERSION = "1.0"

ROOT = Path(os.environ.get("COAST_ROOT", "/srv/coast"))
DATA = Path(os.environ.get("COAST_DATA", str(ROOT / "var")))
MAPS = DATA / "maps"
OVERPASS = DATA / "overpass"
GENERATOR = Path(os.environ.get("COAST_GENERATOR", str(ROOT / "coastgen.py")))
PYTHON = os.environ.get("COAST_PYTHON", "/usr/bin/python3")
TIMEOUT = int(os.environ.get("COAST_TIMEOUT", "180"))

MAPS.mkdir(parents=True, exist_ok=True)
OVERPASS.mkdir(parents=True, exist_ok=True)

# A restart mid-generation leaves a half-built directory behind; nothing under a
# real key is ever partial, so these are safe to drop.
for _stale in MAPS.glob(".*.tmp"):
    shutil.rmtree(_stale, ignore_errors=True)

app = FastAPI(title="coast", version=SERVICE_VERSION)
app.add_middleware(CORSMiddleware, allow_origins=["*"], allow_methods=["GET"])

# Two Overpass fetches at a time, globally: the mirrors are the bottleneck and they
# are somebody else's servers.
_slots = threading.Semaphore(2)
_locks: dict[str, threading.Lock] = {}
_locks_guard = threading.Lock()


def _lock(key: str) -> threading.Lock:
    with _locks_guard:
        return _locks.setdefault(key, threading.Lock())


def _generator_hash() -> str:
    try:
        return hashlib.sha256(GENERATOR.read_bytes()).hexdigest()[:8]
    except OSError:
        return "missing"


def _key(lat: float, lon: float, scope: int, radius: int, ranges: str,
         spacing: int, bands: int, shade: str) -> str:
    raw = (f"{lat:.5f}|{lon:.5f}|{scope}|{radius}|{ranges}|{spacing}|{bands}|{shade}"
           f"|{_generator_hash()}")
    return hashlib.sha256(raw.encode()).hexdigest()[:16]


def _parse_ranges(text: str) -> list[float]:
    try:
        values = [float(v) for v in text.split(",") if v.strip()]
    except ValueError:
        raise HTTPException(422, "ranges: comma-separated numbers in nm")
    if not 1 <= len(values) <= 4:
        raise HTTPException(422, "ranges: one to four values")
    if any(v <= 0 or v > 400 for v in values):
        raise HTTPException(422, "ranges: each between 0 and 400 nm")
    if values != sorted(values):
        raise HTTPException(422, "ranges: smallest first")
    return values


def _generate(key: str, lat: float, lon: float, scope: int, radius: int,
              ranges: list[float], spacing: int, bands: int, shade: str) -> Path:
    """Run the generator into a temporary directory, then move it into place.

    A half-written map never appears under a real key: the rename is the commit.
    """
    final = MAPS / key
    if (final / "coast.bin").exists():
        return final

    tmp = MAPS / f".{key}.{os.getpid()}.tmp"
    if tmp.exists():
        shutil.rmtree(tmp)
    tmp.mkdir(parents=True)
    cmd = [PYTHON, str(GENERATOR),
           "--lat", f"{lat:.7f}", "--lon", f"{lon:.7f}",
           "--ranges", ",".join(f"{r:g}" for r in ranges),
           "--scope", str(scope), "--radius-px", str(radius),
           "--line-spacing", str(spacing), "--shade-ranges", shade,
           *(["--line-count", str(bands)] if bands else []),
           "--format", "bin", "--out", str(tmp / "coast.bin"),
           "--preview-dir", str(tmp), "--cache", str(OVERPASS)]
    started = time.time()
    try:
        with _slots:
            done = subprocess.run(cmd, capture_output=True, text=True, timeout=TIMEOUT)
    except subprocess.TimeoutExpired:
        shutil.rmtree(tmp, ignore_errors=True)
        raise HTTPException(504, f"the map data did not arrive within {TIMEOUT} s; try again")
    if done.returncode != 0:
        shutil.rmtree(tmp, ignore_errors=True)
        tail = (done.stderr or done.stdout or "").strip().splitlines()[-3:]
        raise HTTPException(502, "generator failed: " + " / ".join(tail))
    if not (tmp / "coast.bin").exists():
        shutil.rmtree(tmp, ignore_errors=True)
        raise HTTPException(502, "generator produced no blob")
    (tmp / "meta.txt").write_text(f"{time.time():.0f}\n{time.time() - started:.1f}\n")
    os.replace(tmp, final)
    return final


def _build(lat, lon, scope, radius, ranges, spacing, bands, shade):
    key = _key(lat, lon, scope, radius, ranges, spacing, bands, shade)
    final = MAPS / key
    blob = final / "coast.bin"
    if blob.exists():
        return key, blob, False
    with _lock(key):
        if not blob.exists():
            _generate(key, lat, lon, scope, radius,
                      [float(r) for r in ranges.split(",")], spacing, bands, shade)
        return key, final / "coast.bin", True


@app.get("/healthz")
def healthz():
    maps = len([p for p in MAPS.iterdir() if p.is_dir() and not p.name.startswith(".")])
    return {"ok": True, "service": "coast", "version": SERVICE_VERSION,
            "generator": _generator_hash(), "maps": maps}


@app.get("/v1/coast")
def coast(lat: float = Query(..., ge=-90, le=90),
          lon: float = Query(..., ge=-180, le=180),
          scope: int = Query(600, ge=100, le=1200),
          radius: int = Query(290, ge=50, le=600),
          ranges: str = Query("5,10,25,50"),
          spacing: int = Query(4, ge=1, le=10),
          bands: int = Query(0, ge=0, le=3,
                             description="parallels inland; 0 lets the generator decide "
                                         "from how much coastline there is"),
          shade: str = Query("5,10,25"),
          v: int = Query(1, ge=1, le=1)):
    """The blob the panel writes to flash. 7 KB, little-endian, CRC32 checked."""
    _parse_ranges(ranges)
    key, path, built = _build(lat, lon, scope, radius, ranges, spacing, bands, shade)
    data = path.read_bytes()
    lines = int.from_bytes(data[32:34], "little")
    return Response(data, media_type="application/octet-stream", headers={
        "ETag": f'"{key}"',
        "Cache-Control": "public, max-age=31536000, immutable",
        "X-Coast-Key": key,
        "X-Coast-Lines": str(lines),
        "X-Coast-Bytes": str(len(data)),
        "X-Coast-Generated": "1" if built else "0",
        "Content-Disposition": f'attachment; filename="coast-{key}.bin"',
    })


@app.get("/console/generate")
def console_generate(lat: float = Query(..., ge=-90, le=90),
                     lon: float = Query(..., ge=-180, le=180),
                     scope: int = Query(600, ge=100, le=1200),
                     radius: int = Query(290, ge=50, le=600),
                     ranges: str = Query("5,10,25,50"),
                     spacing: int = Query(4, ge=1, le=10),
                     bands: int = Query(0, ge=0, le=3),
                     shade: str = Query("5,10,25")):
    wanted = _parse_ranges(ranges)
    started = time.time()
    key, path, built = _build(lat, lon, scope, radius, ranges, spacing, bands, shade)
    data = path.read_bytes()
    lines = int.from_bytes(data[32:34], "little")
    previews = []
    for r in wanted:
        png = MAPS / key / f"coastline-{r:g}nm.png"
        if png.exists():
            previews.append({"range": r, "url": f"/previews/{key}/coastline-{r:g}nm.png"})
    return {"key": key, "bytes": len(data), "lines": lines, "bands": data[30],
            "cached": not built, "elapsed_s": round(time.time() - started, 1),
            "blob_url": f"/blobs/{key}.bin", "previews": previews,
            "lat": lat, "lon": lon, "scope": scope, "ranges": wanted}


@app.get("/blobs/{name}")
def blob(name: str):
    if not re.fullmatch(r"[0-9a-f]{16}\.bin", name):
        raise HTTPException(404, "no such blob")
    path = MAPS / name.removesuffix(".bin") / "coast.bin"
    if not path.exists():
        raise HTTPException(404, "no such blob")
    return FileResponse(path, media_type="application/octet-stream", filename=name)


@app.get("/previews/{key}/{name}")
def preview(key: str, name: str):
    if not re.fullmatch(r"[0-9a-f]{16}", key) or not re.fullmatch(r"coastline-\d+(\.\d+)?nm\.png", name):
        raise HTTPException(404, "no such preview")
    path = MAPS / key / name
    if not path.exists():
        raise HTTPException(404, "no such preview")
    return FileResponse(path, media_type="image/png")


@app.get("/", response_class=HTMLResponse)
def console():
    return HTML


HTML = """<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>coast — map console</title>
<style>
  :root { --bg:#0d1117; --panel:#161b22; --line:#232c38; --ink:#c9d1d9;
          --dim:#7d8590; --accent:#3fb950; --warn:#d29922; --bad:#f85149; }
  * { box-sizing:border-box; }
  body { margin:0; padding:2rem 1.25rem 4rem; background:var(--bg); color:var(--ink);
         font:14px/1.55 ui-monospace,SFMono-Regular,Menlo,monospace; }
  main { max-width:58rem; margin:0 auto; }
  h1 { font-size:1.15rem; margin:0 0 .25rem; letter-spacing:.02em; }
  h1 span { color:var(--accent); }
  .sub { color:var(--dim); margin:0 0 2rem; }
  fieldset { border:1px solid var(--line); background:var(--panel); border-radius:6px;
             padding:1rem 1.1rem 1.2rem; margin:0 0 1.25rem; }
  legend { padding:0 .4rem; color:var(--dim); font-size:.8rem; text-transform:uppercase;
           letter-spacing:.08em; }
  .row { display:grid; grid-template-columns:repeat(auto-fit,minmax(9rem,1fr)); gap:.9rem; }
  label { display:block; font-size:.75rem; color:var(--dim); margin-bottom:.3rem;
          text-transform:uppercase; letter-spacing:.06em; }
  input, select { width:100%; padding:.5rem .6rem; background:#0b0f14; color:var(--ink);
                  border:1px solid var(--line); border-radius:4px; font:inherit; }
  input:focus, select:focus { outline:1px solid var(--accent); border-color:var(--accent); }
  .actions { display:flex; gap:.6rem; align-items:center; margin-top:1.1rem; flex-wrap:wrap; }
  button { font:inherit; padding:.55rem 1.1rem; border-radius:4px; cursor:pointer;
           border:1px solid var(--accent); background:#1b2a20; color:var(--accent); }
  button.ghost { border-color:var(--line); background:transparent; color:var(--dim); }
  button:disabled { opacity:.5; cursor:progress; }
  #status { color:var(--dim); font-size:.85rem; }
  #status.busy { color:var(--warn); }
  #status.bad { color:var(--bad); }
  #result { display:none; }
  #result.on { display:block; }
  table { border-collapse:collapse; width:100%; margin-bottom:1rem; }
  td { padding:.35rem .6rem .35rem 0; border-bottom:1px solid var(--line); vertical-align:top; }
  td:first-child { color:var(--dim); width:11rem; }
  a { color:var(--accent); }
  code { background:#0b0f14; border:1px solid var(--line); border-radius:3px;
         padding:.15rem .35rem; }
  .url { display:block; padding:.7rem .8rem; margin-bottom:1.1rem; overflow-x:auto;
         white-space:nowrap; }
  .shots { display:grid; grid-template-columns:repeat(auto-fit,minmax(15rem,1fr)); gap:1rem; }
  figure { margin:0; border:1px solid var(--line); border-radius:6px; overflow:hidden;
           background:#05070a; }
  figure img { display:block; width:100%; height:auto; }
  figcaption { padding:.45rem .7rem; color:var(--dim); font-size:.75rem;
               border-top:1px solid var(--line); }
</style></head>
<body><main>
  <h1>coast <span>·</span> map console</h1>
  <p class="sub">A coordinate pair in, a 7 KB coastline blob out. Same generator that bakes the firmware header.</p>

  <fieldset>
    <legend>location</legend>
    <div class="row">
      <div><label for="lat">latitude</label><input id="lat" value="-33.9200"></div>
      <div><label for="lon">longitude</label><input id="lon" value="151.2000"></div>
      <div><label for="scope">scope px</label><input id="scope" value="600"></div>
      <div><label for="ranges">ranges nm</label><input id="ranges" value="5,10,25,50"></div>
      <div><label for="spacing">line spacing</label><input id="spacing" value="4"></div>
      <div><label for="bands">bands (0 auto)</label><input id="bands" value="0"></div>
      <div><label for="shade">shade ranges</label><input id="shade" value="5,10,25"></div>
    </div>
    <div class="actions">
      <button id="go">Generate</button>
      <button class="ghost" id="here">Use my location</button>
      <span id="status"></span>
    </div>
  </fieldset>

  <div id="result">
    <table>
      <tr><td>blob</td><td id="r-size"></td></tr>
      <tr><td>lines</td><td id="r-lines"></td></tr>
      <tr><td>key</td><td><code id="r-key"></code></td></tr>
      <tr><td>took</td><td id="r-time"></td></tr>
      <tr><td>panel calls</td><td><code class="url" id="r-url"></code></td></tr>
      <tr><td>download</td><td><a id="r-download" href="#">coast.bin</a></td></tr>
    </table>
    <div class="shots" id="r-shots"></div>
  </div>
</main>
<script>
const $ = (id) => document.getElementById(id);
const params = () => new URLSearchParams({
  lat: $('lat').value.trim(), lon: $('lon').value.trim(),
  scope: $('scope').value.trim(), ranges: $('ranges').value.trim(),
  spacing: $('spacing').value.trim(), bands: $('bands').value.trim(),
  shade: $('shade').value.trim(),
});

async function generate() {
  const q = params();
  const body = JSON.stringify(Object.fromEntries(q));
  $('go').disabled = true;
  $('result').classList.remove('on');
  $('status').className = 'busy';
  $('status').textContent = 'generating — a new spot pulls about 6 MB from Overpass and can take a minute';
  const started = performance.now();
  try {
    const r = await fetch('/console/generate?' + q);
    const d = await r.json();
    if (!r.ok) throw new Error(d.detail || r.statusText);
    $('r-size').textContent = d.bytes.toLocaleString() + ' bytes';
    $('r-lines').textContent = d.lines + ' lines across ' + d.ranges.join(', ') + ' nm, '
      + d.bands + ' band' + (d.bands === 1 ? '' : 's');
    $('r-key').textContent = d.key;
    $('r-time').textContent = ((performance.now() - started) / 1000).toFixed(1) + ' s'
      + (d.cached ? ' (cached)' : ' (generated)');
    $('r-url').textContent = '/v1/coast?' + q;
    $('r-download').href = d.blob_url;
    $('r-download').textContent = 'coast-' + d.key + '.bin';
    $('r-shots').innerHTML = d.previews.map(p =>
      '<figure><img src="' + p.url + '" alt="' + p.range + ' nm"><figcaption>' +
      p.range + ' nm</figcaption></figure>').join('');
    $('result').classList.add('on');
    $('status').className = '';
    $('status').textContent = d.cached ? 'served from cache' : 'generated';
  } catch (e) {
    $('status').className = 'bad';
    $('status').textContent = 'failed: ' + e.message;
  } finally {
    $('go').disabled = false;
  }
}

$('go').addEventListener('click', generate);
$('here').addEventListener('click', () => {
  if (!navigator.geolocation) return;
  $('status').className = '';
  $('status').textContent = 'asking the browser for a location…';
  navigator.geolocation.getCurrentPosition(
    (p) => {
      $('lat').value = p.coords.latitude.toFixed(5);
      $('lon').value = p.coords.longitude.toFixed(5);
      $('status').textContent = '';
      generate();
    },
    (e) => { $('status').className = 'bad'; $('status').textContent = e.message; });
});
</script>
</body></html>
"""
