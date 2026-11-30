# Coastline as a service

**Status, 30 Nov: all of it is running.** `coastgen.py --format bin` emits the blob,
`/v1/coast` serves it from the `coast` container behind `https://adsb.mianos.com`
with a console page at `/`, and the panel keeps a fetched map in the `assets`
partition. Nobody presses Generate: saving a latitude and longitude is the whole
interaction, and the panel asks for the matching coastline by itself.

Verified on the 7B: a location change produced a fetch, an install and a redraw in
96 s; the same map came back from flash 470 ms after a reboot, before Wi-Fi was up.

**The shape.** The panel already stores the customer's latitude and longitude: the
config page has had those two fields all along, because the feed URL is
`…/lat/{lat}/lon/{lon}/…`. So the map needs no checkout flow, no code to type and no
file to download. Add one row under those fields — *Generate* — and the panel asks a
small Python service for the coast around that point, gets about 7 KB back, writes it
to flash and reboots. The service is a stateless function: lat/lon in, blob out.

Python cannot run on the panel, so yes: this is a REST service on a host, the same
box that runs the ntpclock app. It is also the whole of v1 — no website, no accounts.

---

## 1. What a map is

The Sydney bake at the shipping resolution (`--scope 600 --radius-px 290
--line-spacing 4 --shade-ranges 5,10,25`):

| | |
|---|---|
| payload | **7,028 bytes** |
| points | 5,042 across 76 lines and 4 ranges |
| input | 5.1 MB of coastline JSON + 1.3 MB of harbour JSON, 74,614 points, 1,272 ways |
| ratio | ~900:1, and it is the *input* that costs, not the output |
| hachures | derived at draw time from `kLineSpacing` / `kLineCount` — 2 bytes |
| worst realistic case | Norwegian fjords / Aegean, ~40–80 KB before spacing is relaxed |
| disc | 290 px radius = 50 nm = 185 km across |

The payload is exactly the seven arrays already in `Coastline600.h`, little-endian,
back to back. **The rasteriser does not change** — that is the constraint that keeps
this cheap.

## 2. The service

One endpoint. No database of customers, no job queue, no accounts — the response is a
pure function of the query.

```
GET /v1/coast?lat=-33.9200&lon=151.1998&scope=600&ranges=5,10,25,50&v=1
    → 200  application/octet-stream, 7 KB
           ETag: "3f9a…"     Cache-Control: public, max-age=31536000, immutable
```

| case | response |
|---|---|
| cached | 200 in ~30 ms |
| first time for that point | 200 in 10–40 s |
| mirror silent past the cap | 503 + `Retry-After: 20`, fetch continues in the background |
| no coastline in range | 200, a valid all-water map, `X-Coast-Lines: 0` |
| Overpass down on every mirror | 503 + `Retry-After: 60` |
| too many requests | 429 + `Retry-After` |
| bad numbers | 422 |

Always returning a blob matters: an all-water map is a legitimate map (rings and
nothing else), so the panel has one code path and one failure mode, and the "no coast
near you" case is a flag in the blob rather than an error.

`v=1` is the blob format the firmware understands. It has to be in the request,
because a unit sold today cannot be reflashed to learn a new format. Serve v1 forever.

Synchronous, not a job queue. The panel holds one socket for 20 s and the blob is
7 KB; a 202-and-poll dance would cost more firmware than it saves.

But sync only works if the mirror answers, and today it did not: measured on the
host, `overpass-api.de` completed the TCP connect and the TLS handshake in 0.3 s and
then sent **nothing** for 12 s — it was serving "all query workers are busy" at the
time. So the 60 s cap does not return an error, it returns `503 Retry-After: 20`
while the fetch keeps running in a task; the panel retries twice at 20 s and lands on
a warm cache. Same endpoint, no job ids, and the slow path costs one `retry` in the
firmware instead of a state machine.

## 3. Caching and abuse

Cache key: `sha256(lat5, lon5, scope, ranges, spacing, generator version)`. Exact
coordinates, not a snapped grid — snapping 0.01° moves the centre 550 m, which at
5 nm is 17 px of visible shift, and the preview would disagree with the panel.
Repeats are instant; a new address costs one Overpass call.

Keep the raw Overpass JSON per key, gzipped. It is 6.4 MB raw for Sydney at 50 nm and
about 1 MB gzipped, so keep the 7 KB blobs forever and the raw files on an LRU of a
few hundred. That is both the cache and the archive: any map can be rebuilt
byte-for-byte without the network, which is what you want when a customer says "my
harbour is missing".

Two Overpass requests in flight globally, mirrors tried twice, 2 s apart. Add a third
mirror — `overpass.private.coffee` answered while the other two were saturating — and
treat 502/504 as "next mirror now", not "sleep two seconds first".

Per-IP: one request per 5 s, 100 a day. Global budget alarm at 5,000 calls a day. An
open endpoint will be crawled eventually; the ETag and the 5 dp key make a crawl
cheap, but the cap is what stops it being expensive.

## 4. The panel

The config page already has:

```
Latitude  [ -33.9200 ]   (South is negative)
Longitude [ 151.1998 ]
```

Under them, one row:

```
Coastline   [ Generate ]    Map: Sydney · 4 ranges · 30 Nov
                            (no map for this location)
```

Saving the location is the trigger — there is no button. The panel builds the URL from
the settings it has just saved, fetches in a background task, verifies the CRC, writes
the spare slot and repaints, with no reboot. The page polls a
status endpoint and shows *Fetching map…* then *Restarting*. About 20 s, once.

TLS needs no new machinery: `main/Feed.cpp` already fetches the aircraft feed over
HTTPS with `esp_crt_bundle_attach`, so the bundle, the clock and the certificate path
are proven on this device. If the map fetch fails on TLS, the feed is failing too.

Worth adding, because the customer will not think of it: when the location is saved
and no map matches it, offer the generate step rather than leaving a map of Sydney
under a radar in Perth. And keep the compiled-in map as the fallback so a
factory-fresh board draws something before anyone touches it.

The file-upload path (`POST /map` multipart, ~60 KB cap) is not needed for v1. It is
the support escape hatch for a customer with no internet, and worth having eventually
— the firmware upload on that page already proves the handler pattern.

## 5. The blob

40-byte header, then the tables:

| field | why |
|---|---|
| magic `ACST` | reject anything that is not a map |
| format `u16` | refuses a format it does not parse, keeps the old map |
| header bytes, payload bytes, CRC32 | validate before writing, not after |
| lat, lon as `i32` × 1e7 | the panel can say which map it is holding |
| scope, radius_px | refuses a map cut for another panel |
| scales, spacing, line count, flags | draw-time parameters; `flags` carries `inland` |
| n_lines, n_delta, generator version | parse without guessing |

Then `kRangeNm`, `kScaleStart`, `kLineX`, `kLineY`, `kLineLand`, `kLineDelta`,
`kDelta` — same order and types as the header.

Payload cap **60 KB**. The generator bisects line spacing 3→8 px until it fits,
records what it used, and the panel says so in one line: *"Detailed coast — shading
set to 6 px."* A job should never fail for being too pretty.

## 6. Flash layout

Today, 16 MB:

```
0x9000   nvs       24 KB
0xf000   otadata    8 KB
0x11000  phy_init   4 KB
0x20000  ota_0      6 MB
0x620000 ota_1      6 MB     ends 0xC20000
0xC20000 .........  3.8 MB unallocated
```

Append one partition — nothing moves, nothing is renumbered:

```
0xC20000 assets   128 KB   two 64 KB slots
```

Because it is append-only, the field change is `write_flash 0x8000 partition-table.bin`
— 3 KB — not a full reflash. NVS, `otadata` and both OTA slots are untouched, so
Wi-Fi credentials survive. **Do it before the first unit ships**; after that it is a
USB visit per customer.

Write the spare slot, read it back, verify, bump the sequence, reboot. Boot picks the
highest valid sequence. A truncated upload means the old map keeps drawing and the
panel still boots; there is no state where a bad map bricks a unit.

## 7. The preview, when you want it

The endpoint alone is enough to sell. A preview site is optional polish, and it is
worth doing properly or not at all, because an approximate preview is worse than
none: the customer installs it and then finds out.

So it must be the same rasteriser. Port the disc and hachure drawing (~90 lines) to
Python, feed it the exact blob being served, composite at 1:1 over a 1024×600 chrome
image captured once from the panel. And it is testable, because the panel already
exposes `GET /screenshot`: a golden test renders Sydney server-side, fetches the
device's own screenshot, masks the aircraft boxes, and diffs. WYSIWYG becomes a gate
instead of a promise.

The picker needs one thing the customer does not have: a sense of scale. Draw the
50 nm circle — 185 km across — or they will wonder why their suburb sits at the edge.
A "use my location" button is a *convenience* over the lat/lon fields, not a
replacement: the panel stores what they typed, and the site should accept the same.

If it later wants to be retail-slick, a six-character code printed on the card, with
the map pre-generated from the shipping address, removes even the typing. That layers
on top of this endpoint and changes nothing below it.

## 8. Why not a per-customer firmware

The map is `constexpr` in a header today, so it is welded to the image. The tempting
shortcut is for the service to link the header into a prebuilt template and hand back
a 1.5 MB `app.bin` that the existing `/firmware` page already accepts. It needs zero
firmware work and ships this week — but every customer's firmware then diverges, and
one OTA track becomes N. The blob path costs one partition change now and keeps a
single firmware line forever.

## 9. Data and licensing

OpenStreetMap, ODbL. Two different obligations, and the distinction matters:

- the **rendered panel image** is a Produced Work — attribution only;
- the **`.bin` blob** is a derivative database — it must be offered under ODbL.

So: `© OpenStreetMap contributors` on the device and on the site, a licence page, and
the blobs downloadable. Cheap, and much cheaper before the cards are printed.

Natural Earth is public domain and already supported (`--source ne`), but 1:10m
coastline is too coarse at 5 nm — Sydney Harbour disappears. Keep it as the
attribution-free fallback, not the default.

The generator's default `--skip-relation 1252425` is a **Sydney** water polygon. It is
harmless elsewhere only because that relation does not exist there. It should become
an explicit per-area override the service consults — which is also the mechanism for
"my estuary is drawn as land" support.

## 10. Hosting

It is already running: an Incus container on `mega`, `coast`, Debian 13 on `br0` at
`131.84.1.41`, sharing the host kernel. **40 MB RSS** hosting uvicorn and FastAPI —
the same job as a VM at 828 MiB doing nothing. Network and CPU are the host's, so the
"2 vCPU" question disappears; the only thing to watch is the transient cost of
parsing a 5 MB reply, which is a few hundred MB for a second or two.

`systemd` unit `coast.service` runs `/srv/coast/venv/bin/uvicorn app:app` as the
`coast` user on port 8000. Today `app.py` is a four-line `/healthz` placeholder so the
box could be proven end to end — it answers in 7 ms from the LAN and the Mac can see
it, which is the part that used to waste an afternoon.

No database needed at this scale: SQLite for the cache index, a directory for blobs,
no Redis, no broker, no object store. Nightly `sqlite .backup` plus an rsync of the
blob store; `/healthz` for the uptime check; the budget counter from §3. The service
must outlive the warranty — at 7 KB a map, keep every blob forever.

Public front: the `caddy` container at `131.84.1.23` already terminates TLS for the
other services, so a hostname is a proxy block, not new infrastructure.

For development it runs on the Mac and the panel points at it: the base URL is a
build-time default with an override in settings, so `http://192.168.1.x:8000` works
without deploying anything.

## 11. Failure modes, and what the customer sees

| failure | panel says | recovery |
|---|---|---|
| service down | `Map service unreachable — old map kept` | Generate again |
| no internet | same; the feed is already dead too | fix Wi-Fi first |
| Overpass 502 everywhere | `Map data unavailable` | automatic retry, then Generate |
| blob fails its check | `Map failed its check — old map kept` | Generate again |
| landlocked | `No coastline within 50 nm` | renders rings only |
| fjords too fine | `Detailed coast — shading 6 px` | none needed |
| wrong location typed | map is centred somewhere else | fix the fields, Generate |

## 12. Build order

1. **Partition + loader + About line** — half a day, one USB flash, unblocks everything.
2. **`coastgen.py --format bin`** with header and CRC — two hours; it already has the arrays.
3. **The endpoint** — FastAPI, cache, Overpass client, 45 s cap — a day, maybe two.
4. **Generate row on the config page** — the fetch task and its status — half a day.
5. **Preview site** — the Python rasteriser and the screenshot gate — two days, optional.

Estimates, not promises. Step 3 is the one that grows, because the mirrors misbehave.

## 13. Decisions for you

1. **Blob, or per-customer firmware?** Blob needs the partition change now and keeps
   one firmware line forever. Firmware-per-customer ships this week and forks the fleet.
2. **Inland buyers?** At 50 nm, a customer 100 km inland gets rings and nothing else.
   Detecting it is a flag; rivers and lakes is a second query shape and about a day.
3. **Preview site in v1, or endpoint only?** Endpoint only is genuinely enough to sell
   and test; the preview is what makes it feel like a product.
4. **Public endpoint, or keyed?** Open with per-IP limits is fine at hobby scale; a
   shared key baked into the firmware is one line and stops a crawler.
