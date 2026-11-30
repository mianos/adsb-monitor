#!/usr/bin/env python3
"""Bake the coastline the radar can show into a few small arrays.

The radar has a handful of fixed ranges, and each one shows a disc only 150 px
in radius. Anything finer than a pixel is thrown away by the display, so this
tool projects the coastline to scope pixels at each range, simplifies it to a
pixel or so, clips it to the disc, and emits a C header of line and delta
arrays. The firmware then plots pixels: no trigonometry, no projection, no
clipping, no file to mount.

    ./tools/coastgen.py --lat -33.8688 --lon 151.2093 --ranges 5,10,25,50

Standard library only; the machine this runs on has no numpy or shapely.

Each line is stored as one absolute start point plus int8 steps, which is what
keeps a 25 nm scale down to about a kilobyte. Points are rounded to whole
pixels before encoding, so what is drawn is exactly what the preview shows.

The landward shading is parallel lines set back from the shore, each one a shade
darker than the last. They are derived at draw time from --line-spacing and
--line-count, so they cost the header two bytes rather than a table of their own.

OSM does not put every inlet on the coastline. Sydney Harbour, Middle Harbour,
Broken Bay, Pittwater and North Harbour are natural=water/water=harbour
polygons, and the coastline runs straight across their mouths, so a
coastline-only bake shows the open sea and nothing else. Those polygons are
fetched as well and their outer rings drawn as shore, and the crude closure
ways the coastline uses at each mouth are dropped so the entrance stays open.
"""

import argparse
import json
import math
import os
import struct
import sys
import time
import urllib.parse
import urllib.request
import zlib

EARTH_R_NM = 3440.065
DEG = math.pi / 180.0


# --------------------------------------------------------------------------
# Geometry

def range_bearing(lat0, lon0, lat, lon):
    """Great-circle distance and initial bearing, as Geo.h does on the device.

    Matching the aircraft convention is the point of the exercise: a plane the
    feed puts over water must be drawn over water.
    """
    p1, p2 = lat0 * DEG, lat * DEG
    dp, dl = p2 - p1, (lon - lon0) * DEG
    a = math.sin(dp / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(dl / 2) ** 2
    dist = 2 * EARTH_R_NM * math.atan2(math.sqrt(a), math.sqrt(1 - a))
    y = math.sin(dl) * math.cos(p2)
    x = math.cos(p1) * math.sin(p2) - math.sin(p1) * math.cos(p2) * math.cos(dl)
    return dist, (math.degrees(math.atan2(y, x)) + 360.0) % 360.0


def douglas_peucker(pts, tol):
    """Iterative DP in whatever units `pts` are in; `tol` the same units."""
    if len(pts) < 3:
        return list(pts)
    keep = {0, len(pts) - 1}
    stack = [(0, len(pts) - 1)]
    while stack:
        a, b = stack.pop()
        if b <= a + 1:
            continue
        x1, y1 = pts[a]
        x2, y2 = pts[b]
        dx, dy = x2 - x1, y2 - y1
        seg = math.hypot(dx, dy)
        best, idx = -1.0, None
        for i in range(a + 1, b):
            px, py = pts[i]
            if seg == 0:
                d = math.hypot(px - x1, py - y1)
            else:
                d = abs(dy * (px - x1) - dx * (py - y1)) / seg
            if d > best:
                best, idx = d, i
        if best > tol:
            keep.add(idx)
            stack += [(a, idx), (idx, b)]
    return [pts[i] for i in sorted(keep)]


def clip_circle(pts, r):
    """Keep the parts of a polyline inside a circle of radius r at the origin.

    Segments are cut where they cross the circle, so a line runs cleanly off
    the edge of the scope instead of stopping short of it.
    """
    out, cur = [], []
    for i in range(len(pts) - 1):
        p, q = pts[i], pts[i + 1]
        din, dout = math.hypot(*p) <= r, math.hypot(*q) <= r
        if din and dout:
            if not cur:
                cur = [p]
            cur.append(q)
            continue
        dx, dy = q[0] - p[0], q[1] - p[1]
        a = dx * dx + dy * dy
        b = 2 * (p[0] * dx + p[1] * dy)
        c = p[0] ** 2 + p[1] ** 2 - r * r
        ts = []
        if a > 1e-12:
            disc = b * b - 4 * a * c
            if disc >= 0:
                root = math.sqrt(disc)
                ts = sorted(t for t in ((-b - root) / (2 * a), (-b + root) / (2 * a)) if 0 <= t <= 1)
        if len(ts) == 2:  # passes right through: a piece of its own
            if cur:
                out.append(cur)
                cur = []
            out.append([(p[0] + dx * ts[0], p[1] + dy * ts[0]),
                        (p[0] + dx * ts[1], p[1] + dy * ts[1])])
            continue
        if din and ts:  # leaving the disc
            if not cur:
                cur = [p]
            cur.append((p[0] + dx * ts[0], p[1] + dy * ts[0]))
            out.append(cur)
            cur = []
        elif dout and ts:  # entering it
            if cur:
                out.append(cur)
            cur = [(p[0] + dx * ts[0], p[1] + dy * ts[0]), q]
    if len(cur) > 1:
        out.append(cur)
    return [l for l in out if len(l) > 1]


def join_lines(lines):
    """Chain ways that meet end to end.

    OSM splits the coast into ways every few kilometres. Left alone, each one
    costs its own start point and index entry — after joining, Sydney's 25 nm
    disc goes from 295 lines to 20, which is most of the saving.
    """
    live = [list(l) for l in lines if len(l) > 1]
    changed = True
    while changed:
        changed = False
        heads = {}
        for i, l in enumerate(live):
            if l:
                heads[(round(l[0][0], 6), round(l[0][1], 6))] = i
        for i, l in enumerate(live):
            if not l:
                continue
            k = (round(l[-1][0], 6), round(l[-1][1], 6))
            j = heads.get(k)
            if j is not None and j != i and live[j]:
                l.extend(live[j][1:])
                live[j] = []
                heads[k] = i
                changed = True
    return [l for l in live if len(l) > 1]


def to_pixels(lines, scale):
    """Round to whole pixels and drop points that land on the previous one."""
    out = []
    for line in lines:
        px = []
        for x, y in line:
            p = (round(x * scale), round(-y * scale))
            if not px or px[-1] != p:
                px.append(p)
        if len(px) > 1:
            out.append(px)
    return out


# --------------------------------------------------------------------------
# Sources

def bbox_csv(lat, lon, radius_nm):
    dlat = radius_nm / 60.0 * 1.08
    dlon = dlat / max(math.cos(lat * DEG), 0.1)
    return f"{lat - dlat:.4f},{lon - dlon:.4f},{lat + dlat:.4f},{lon + dlon:.4f}"


def overpass_query(lat, lon, radius_nm):
    return (f'[out:json][timeout:180];'
            f'way["natural"="coastline"]({bbox_csv(lat, lon, radius_nm)});out geom;')


def water_query(lat, lon, radius_nm):
    """Harbours are water polygons, not coastline; see the module docstring."""
    return (f'[out:json][timeout:180];'
            f'relation["natural"="water"]["water"="harbour"]'
            f'({bbox_csv(lat, lon, radius_nm)});out geom;')


OVERPASS = ("https://overpass-api.de/api/interpreter",
            "https://overpass.kumi.systems/api/interpreter")


def overpass(query, timeout=300):
    """Run one query, trying each mirror twice: overpass-api.de 502s a lot."""
    last = None
    for url in OVERPASS:
        for _ in range(2):
            try:
                req = urllib.request.Request(
                    url, data=urllib.parse.urlencode({"data": query}).encode(),
                    headers={"User-Agent": "adsb-monitor coastgen/1.0"})
                with urllib.request.urlopen(req, timeout=timeout) as r:
                    raw = r.read()
                json.loads(raw)  # a truncated reply is not a cache entry
                return raw
            except Exception as e:  # noqa: BLE001 - any failure is worth a retry
                last = e
                time.sleep(2)
    raise SystemExit(f"Overpass failed on both mirrors: {last}")


def fetch(query, key, cache_dir):
    path = os.path.join(cache_dir, key)
    os.makedirs(cache_dir, exist_ok=True)
    if os.path.exists(path):
        print(f"cached   {path}")
        return json.load(open(path))
    print(f"fetching {len(query)} byte query from Overpass (can take a minute)...")
    raw = overpass(query)
    with open(path, "wb") as f:
        f.write(raw)
    print(f"saved    {path} ({len(raw) / 1024:.0f} KB)")
    return json.loads(raw)


def fetch_osm(lat, lon, radius_nm, cache_dir):
    return fetch(overpass_query(lat, lon, radius_nm),
                 f"{lat:.3f}_{lon:.3f}_{radius_nm:.0f}.json", cache_dir)


def fetch_water(lat, lon, radius_nm, cache_dir):
    return fetch(water_query(lat, lon, radius_nm),
                 f"{lat:.3f}_{lon:.3f}_{radius_nm:.0f}.water.json", cache_dir)


def lines_from_osm(doc):
    for el in doc.get("elements", []):
        geom = el.get("geometry") or []
        if len(geom) >= 2:
            yield [(p["lat"], p["lon"]) for p in geom]


def lines_from_ne(path):
    doc = json.load(open(path))
    for feat in doc["features"]:
        g = feat["geometry"]
        if g["type"] == "LineString":
            yield [(c[1], c[0]) for c in g["coordinates"]]
        else:
            for part in g["coordinates"]:
                yield [(c[1], c[0]) for c in part]


# Harbours: OSM keeps these as water polygons, not coastline.

def assemble_rings(members, role):
    """Chain a relation's member ways into rings, in the order given."""
    segs = {}
    for m in members:
        geom = m.get("geometry") or []
        if m.get("type") == "way" and m.get("role") == role and len(geom) >= 2:
            segs[m["ref"]] = [(p["lat"], p["lon"]) for p in geom]
    used, rings = set(), []
    for start in list(segs):
        if start in used:
            continue
        chain = list(segs[start])
        used.add(start)
        while len(chain) > 1 and chain[0] != chain[-1]:
            tail = chain[-1]
            nxt = None
            for wid, w in segs.items():
                if wid in used:
                    continue
                if w[0] == tail:
                    nxt = (wid, w[1:])
                    break
                if w[-1] == tail:
                    nxt = (wid, list(reversed(w))[1:])
                    break
            if nxt is None:
                break
            used.add(nxt[0])
            chain.extend(nxt[1])
        if len(chain) > 3:
            rings.append(chain)
    return rings


def ring_area(pts):
    """Signed shoelace area; positive means counter-clockwise (y up)."""
    a = 0.0
    for (x1, y1), (x2, y2) in zip(pts, pts[1:]):
        a += x1 * y2 - x2 * y1
    return a / 2.0


def point_in_ring(p, ring):
    x, y = p
    hit = False
    j = len(ring) - 1
    for i in range(len(ring)):
        xi, yi = ring[i]
        xj, yj = ring[j]
        if (yi > y) != (yj > y):
            if x < xj + (xi - xj) * (y - yj) / (yi - yj):
                hit = not hit
        j = i
    return hit


def harbour_rings(doc, skip=()):
    """Outer rings of the harbour water polygons, coarser copies dropped.

    OSM carries more than one polygon for Port Jackson: the detailed one, and
    an older 'Sydney Harbour' traced on council boundaries (its own note says
    so). A body whose sample points mostly sit inside a larger body is a copy
    and is skipped; `skip` names relations by id for the copies that rule
    cannot separate.
    """
    bodies = []
    for el in doc.get("elements", []):
        if el.get("id") in skip:
            print(f"  water    skipping relation {el.get('id')} "
                  f"({el.get('tags', {}).get('name')}) by request")
            continue
        rings = assemble_rings(el.get("members", []), "outer")
        if not rings:
            continue
        area = sum(abs(ring_area(r)) for r in rings)
        bodies.append((area, el.get("id"), el.get("tags", {}).get("name"), rings))
    bodies.sort(reverse=True)
    keep = []
    for area, rid, name, rings in bodies:
        biggest = max(rings, key=lambda r: abs(ring_area(r)))
        sample = [biggest[i] for i in range(0, len(biggest) - 1,
                                            max(1, len(biggest) // 12))][:12]
        dup = False
        for _, krid, kname, krings in keep:
            outer = max(krings, key=lambda r: abs(ring_area(r)))
            if sum(1 for p in sample if point_in_ring(p, outer)) >= len(sample) * 2 // 3:
                print(f"  water    dropping relation {rid} ({name}) — inside {krid} ({kname})")
                dup = True
                break
        if not dup:
            keep.append((area, rid, name, rings))
            print(f"  water    keeping relation {rid} ({name}), {len(rings)} ring(s)")
    return [r for _, _, _, rings in keep for r in rings]


def split_long(pts, max_len):
    """Cut a ring where it takes a straight shortcut.

    The polygons are closed across their mouths with the same crude ways the
    coastline uses there, so a segment hundreds of metres long where every
    other one is ten is a closure line, not shore. Leaving it out is what makes
    the harbour mouth read as an opening.
    """
    out, cur = [], [pts[0]]
    for q in pts[1:]:
        if math.hypot(q[0] - cur[-1][0], q[1] - cur[-1][1]) > max_len:
            if len(cur) > 1:
                out.append(cur)
            cur = [q]
        else:
            cur.append(q)
    if len(cur) > 1:
        out.append(cur)
    return out


def inside_fraction(pts, polys, step_nm=0.014):
    """Share of a way's length that lies in harbour water."""
    lo_x = min(p[0] for p in pts) - 0.01
    hi_x = max(p[0] for p in pts) + 0.01
    lo_y = min(p[1] for p in pts) - 0.01
    hi_y = max(p[1] for p in pts) + 0.01
    near = [r for r in polys
            if not (max(p[0] for p in r) < lo_x or min(p[0] for p in r) > hi_x
                    or max(p[1] for p in r) < lo_y or min(p[1] for p in r) > hi_y)]
    if not near:
        return 0.0
    total = inside = 0.0
    for (a1, o1), (a2, o2) in zip(pts, pts[1:]):
        d = math.hypot(a2 - a1, o2 - o1)
        if d == 0:
            continue
        n = max(1, int(d / step_nm))
        for k in range(n):
            t = (k + 0.5) / n
            p = (a1 + (a2 - a1) * t, o1 + (o2 - o1) * t)
            total += d / n
            if any(point_in_ring(p, r) for r in near):
                inside += d / n
    return inside / total if total else 0.0


def write_png(path, px, w, h):
    """8-bit RGB PNG; zlib and struct are enough, so no library is needed."""
    import struct
    import zlib

    def chunk(kind, body):
        return (struct.pack(">I", len(body)) + kind + body
                + struct.pack(">I", zlib.crc32(kind + body) & 0xFFFFFFFF))

    raw = bytearray()
    for y in range(h):
        raw.append(0)  # filter: none
        for x in range(w):
            raw += bytes(px[y * w + x])
    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(bytes(raw), 9))
           + chunk(b"IEND", b""))
    with open(path, "wb") as f:
        f.write(png)


def iround(v):
    """C++ lround: nearest integer, halves away from zero."""
    return int(math.floor(v + 0.5)) if v >= 0 else -int(math.floor(-v + 0.5))


def bresenham(px, w, x0, y0, x1, y1, cx, cy, colour):
    """Clipped pixel walk; `colour` is an RGB triple, or a shade function."""
    dx, dy = abs(x1 - x0), abs(y1 - y0)
    sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
    err = dx - dy
    while True:
        X, Y = cx + x0, cy + y0
        if 0 <= X < w and 0 <= Y < len(px) // w:
            px[Y * w + X] = colour(X, Y) if callable(colour) else colour
        if x0 == x1 and y0 == y1:
            break
        e2 = 2 * err
        if e2 > -dy:
            err -= dy
            x0 += sx
        if e2 < dx:
            err += dx
            y0 += sy


def preview(lines, sides, args, path):
    w = h = args.scope
    cx = cy = w // 2
    bg, ring = (0, 0, 0), (0x1f, 0x4d, 0x2b)
    coast = (0x2c, 0x60, 0x4a)
    shades = [(0x12, 0x2a, 0x1f), (0x0c, 0x1c, 0x15), (0x07, 0x11, 0x0c)]
    px = [bg] * (w * h)
    for i in (1, 2, 3):
        r = args.radius_px * i // 3
        for deg in range(0, 3600):
            t = deg / 3600 * 2 * math.pi
            x, y = int(cx + r * math.sin(t)), int(cy - r * math.cos(t))
            if 0 <= x < w and 0 <= y < h:
                px[y * w + x] = ring
    for x in range(cx - args.radius_px, cx + args.radius_px):
        if 0 <= x < w:
            px[cy * w + x] = ring
    for y in range(cy - args.radius_px, cy + args.radius_px):
        if 0 <= y < h:
            px[y * w + cx] = ring

    ink = set(shades) | {coast}

    def inked(X, Y):
        return 0 <= X < w and 0 <= Y < h and px[Y * w + X] in ink

    def paint(x0, y0, x1, y1, colour):
        bresenham(px, w, x0, y0, x1, y1, cx, cy, colour)

    def paint_over(x0, y0, x1, y1, colour):
        bresenham(px, w, x0, y0, x1, y1, cx, cy,
                  lambda X, Y: px[Y * w + X] if inked(X, Y) else colour)

    # Segments in the order the device walks them, so the room array indexes the
    # same way there and here.
    segs = []
    for line, side in zip(lines, sides):
        for (x0, y0), (x1, y1) in zip(line, line[1:]):
            dx, dy = x1 - x0, y1 - y0
            seg = math.hypot(dx, dy)
            ux, uy = (side * dy / seg, -side * dx / seg) if seg else (0.0, 0.0)
            segs.append((ux, uy, x0, y0, x1, y1))

    # Shore first, because the room test measures against it.
    for line in lines:
        for (x0, y0), (x1, y1) in zip(line, line[1:]):
            paint(x0, y0, x1, y1, coast)

    cap = args.line_spacing * (max(1, args.line_count) - 1) + 1
    room = []
    for ux, uy, x0, y0, x1, y1 in segs:
        mx, my = (x0 + x1) / 2, (y0 + y1) / 2
        r = cap
        for d in range(args.line_spacing + 1, cap + args.line_spacing + 1):
            X, Y = iround(mx + ux * d), iround(my + uy * d)
            if not (0 <= cx + X < w and 0 <= cy + Y < h):
                break
            if inked(cx + X, cy + Y):
                r = d - args.line_spacing
                break
        room.append(r)
    # Minimum over each segment and its neighbours, so levels drop out over a
    # stretch of feature instead of stippling segment by segment.
    room = [min(room[max(0, i - 1):i + 2]) for i in range(len(room))]

    for level in range(args.line_count):
        off = args.line_spacing * (level + 1)
        need = off - args.line_spacing
        for (ux, uy, x0, y0, x1, y1), r in zip(segs, room):
            if r < need or (ux == 0.0 and uy == 0.0):
                continue
            ox, oy = iround(off * ux), iround(off * uy)
            paint_over(x0 + ox, y0 + oy, x1 + ox, y1 + oy, shades[level])
    for line in lines:
        for (x0, y0), (x1, y1) in zip(line, line[1:]):
            paint(x0, y0, x1, y1, coast)
    write_png(path, px, w, h)


def cfloat(v):
    """A valid C++ float literal: 5f is not one, 5.0f is."""
    text = f"{v:g}"
    if "." not in text and "e" not in text:
        text += ".0"
    return text + "f"


def wrap(values, per_line=12, indent="    "):
    return "\n".join(indent + ", ".join(str(v) for v in values[i:i + per_line]) + ","
                     for i in range(0, len(values), per_line))


def build_tables(scales, args):
    """The arrays both emitters write: pixel lines, which side the land is on, and
    the int8 step table. Same bytes whether they land in a header or a blob."""
    line_x, line_y, line_land, line_delta = [], [], [], []
    deltas = bytearray()
    scale_start = [0]
    for scale in scales:
        for line, side in zip(scale["lines"], scale["sides"]):
            line_x.append(line[0][0])
            line_land.append(side)
            line_y.append(line[0][1])
            line_delta.append(len(deltas))
            x, y = line[0]
            for nx, ny in line[1:]:
                while True:  # int8 holds +-127
                    dx = max(-127, min(127, nx - x))
                    dy = max(-127, min(127, ny - y))
                    deltas += bytes(((dx + 256) % 256, (dy + 256) % 256))
                    x, y = x + dx, y + dy
                    if (x, y) == (nx, ny):
                        break
        scale_start.append(len(line_x))
    line_delta.append(len(deltas))

    total = (4 * len(scales) + 2 * len(scale_start) + 2 * len(line_x) + 2 * len(line_y)
             + len(line_land) + 2 * len(line_delta) + len(deltas))
    return {"line_x": line_x, "line_y": line_y, "line_land": line_land,
            "line_delta": line_delta, "deltas": deltas,
            "scale_start": scale_start, "total": total}


def emit_c(path, scales, args, counts, tables):
    """One header of constexpr arrays: they live in flash, and only the one
    translation unit that includes it pays for them."""
    line_x, line_y = tables["line_x"], tables["line_y"]
    line_land, line_delta = tables["line_land"], tables["line_delta"]
    deltas, scale_start = tables["deltas"], tables["scale_start"]
    total = tables["total"]
    ranges = ", ".join(f"{r:g}" for r in args.ranges)

    body = f'''// Generated by tools/coastgen.py — do not edit.
//
// Coastline for the radar's ranges, already projected to the {args.scope} px scope,
// simplified to {" / ".join(f"{t:g}" for t in args.tol_px)} px and clipped to its {args.radius_px} px radius, so the
// firmware only ever plots pixels.
//
//   home    {args.lat:g}, {args.lon:g}
//   ranges  {ranges} nm
//   {counts}
//   {total} bytes of tables, in flash
//
// Each line is its first point (kLineX/kLineY) plus int8 steps from
// kDelta[kLineDelta[i]] to kDelta[kLineDelta[i + 1]], as dx, dy pairs.
// Lines [kScaleStart[s], kScaleStart[s + 1]) belong to kRangeNm[s].
//
// kLineLand[i] says which side of line i the land is on: +1 to the left of the
// stored point order, -1 to the right, 0 for no shading at all (the coarse
// ranges, where the parallels would smear). OSM coastline ways carry land on their
// left, and projecting east/north onto x/-y keeps that handedness, so it is +1
// throughout here; the array is per line because a source that does not follow
// the convention can reverse individual ways.
//
// The land shading is drawn at draw time from kLineSpacing and kLineCount rather
// than baked: the parallels are derived from the coast, not geometry of their
// own, and storing them would cost several times what the coast itself does.
#pragma once
#include <cstdint>

namespace coast {{

inline constexpr int kScales = {len(scales)};
inline constexpr float kRangeNm[kScales] = {{{", ".join(cfloat(r) for r in args.ranges)}}};

// The scope these pixels were cut for. The radar draws them against a radius
// that has to be the same one, and does not compile if it is not.
inline constexpr int kScope = {args.scope};
inline constexpr int kRadiusPx = {args.radius_px};

// The points below are pixels from this home. If the configured location is
// somewhere else, they mean nothing — check before drawing.
inline constexpr double kHomeLat = {args.lat!r};
inline constexpr double kHomeLon = {args.lon!r};
inline constexpr uint16_t kScaleStart[kScales + 1] = {{{", ".join(str(v) for v in scale_start)}}};

inline constexpr int16_t kLineX[] = {{
{wrap(line_x)}
}};

inline constexpr int16_t kLineY[] = {{
{wrap(line_y)}
}};

inline constexpr int8_t kLineLand[] = {{
{wrap(line_land)}
}};

inline constexpr int8_t kLineSpacing = {args.line_spacing};  // px between parallels
inline constexpr int8_t kLineCount = {args.line_count};      // parallels, shore outward

inline constexpr uint16_t kLineDelta[] = {{
{wrap(line_delta)}
}};

inline constexpr int8_t kDelta[] = {{
{wrap([v - 256 if v > 127 else v for v in deltas])}
}};

}}  // namespace coast
'''
    with open(path, "w") as f:
        f.write(body)
    return total


BLOB_MAGIC = b"ACST"
BLOB_VERSION = 1
BLOB_HEADER = 40
BLOB_GENERATOR = 1  # bump when the geometry changes enough to matter


def emit_bin(path, tables, args):
    """The same tables as emit_c, little-endian, behind a header the panel checks.

    Layout, all little-endian, no alignment padding:

        0   'ACST'                     magic
        4   u16  format = 1            the firmware refuses formats it cannot parse
        6   u16  header bytes = 40
        8   u32  payload bytes
        12  u32  crc32 of the payload
        16  i32  latitude  x 1e7
        20  i32  longitude x 1e7
        24  u16  scope px
        26  u16  radius px
        28  u8   number of ranges
        29  u8   line spacing px
        30  u8   line count
        31  u8   flags, bit 0 = inland (a valid map with nothing on it)
        32  u16  number of lines
        34  u16  number of delta bytes
        36  u16  generator version
        38  u16  reserved, zero

    Then the arrays in the order the header declares them: kRangeNm as f32,
    kScaleStart u16, kLineX i16, kLineY i16, kLineLand i8, kLineDelta u16 and
    kDelta as i8 dx/dy pairs. Every count comes from the header, so the parser
    never has to guess where one array ends.

    A map with no coastline in range is still a valid map: zero lines, flag set.
    """
    payload = bytearray()
    payload += struct.pack(f"<{len(args.ranges)}f", *args.ranges)
    payload += struct.pack(f"<{len(tables['scale_start'])}H", *tables["scale_start"])
    payload += struct.pack(f"<{len(tables['line_x'])}h", *tables["line_x"])
    payload += struct.pack(f"<{len(tables['line_y'])}h", *tables["line_y"])
    payload += bytes((v + 256) % 256 for v in tables["line_land"])
    if len(tables["line_x"]) & 1:
        # One byte of padding keeps the u16 tables that follow on even offsets:
        # the panel reads them as int16_t and Xtensa does not like them misaligned.
        payload += b"\x00"
    payload += struct.pack(f"<{len(tables['line_delta'])}H", *tables["line_delta"])
    payload += tables["deltas"]

    header = bytearray(BLOB_HEADER)
    header[0:4] = BLOB_MAGIC
    struct.pack_into(
        "<HHIIiiHHBBBBHHH", header, 4,
        BLOB_VERSION, BLOB_HEADER, len(payload), zlib.crc32(bytes(payload)),
        int(round(args.lat * 1e7)), int(round(args.lon * 1e7)),
        args.scope, args.radius_px,
        len(args.ranges), args.line_spacing, args.line_count,
        0 if tables["line_x"] else 1,
        len(tables["line_x"]), len(tables["deltas"]),
        BLOB_GENERATOR)
    with open(path, "wb") as f:
        f.write(header)
        f.write(payload)
    return BLOB_HEADER + len(payload)


# --------------------------------------------------------------------------

def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--lat", type=float, default=-33.8688)
    p.add_argument("--lon", type=float, default=151.2093)
    p.add_argument("--ranges", default="5,10,25,50", help="the radar's ranges in nm, smallest first")
    p.add_argument("--tol-px", default="1.0",
                   help="simplification tolerance in scope pixels: one value, "
                        "or one per range (e.g. 1,1,1.4,2) — coarse ranges need "
                        "more, or a harbour two pixels wide turns to smear")
    p.add_argument("--scope", type=int, default=320)
    p.add_argument("--radius-px", type=int, default=150, help="kScopeR")
    p.add_argument("--source", default="osm", choices=("osm", "ne"),
                   help="osm via Overpass, or a Natural Earth GeoJSON")
    p.add_argument("--ne-path")
    p.add_argument("--cache", default="tools/.cache")
    p.add_argument("--out", default="main/Coastline.h")
    p.add_argument("--preview-dir", default="docs")
    p.add_argument("--land-side", default="left", choices=("left", "right"),
                   help="which side of the ways the land is on; OSM coastlines are 'left'")
    p.add_argument("--line-spacing", type=int, default=2,
                   help="pixels between the landward parallels")
    p.add_argument("--shade-ranges", default="5,10",
                   help="ranges that get the landward shading; at 25 nm and out "
                        "the parallels are kilometres apart and smear the harbour")
    p.add_argument("--line-count", type=int, default=3,
                   help="number of landward parallels; 0 turns the shading off")
    p.add_argument("--skip-relation", type=int, action="append", metavar="ID",
                   help="water relation id to ignore (default 1252425, the "
                        "'Sydney Harbour' polygon traced on council boundaries)")
    p.add_argument("--no-harbours", action="store_true",
                   help="coastline only; leaves Sydney Harbour and the other "
                        "water-polygon inlets off the scope")
    p.add_argument("--max-segment-nm", type=float, default=0.324,
                   help="harbour rings are cut at segments longer than this "
                        "(metres: 600) — those are closure chords across a mouth")
    p.add_argument("--no-preview", action="store_true")
    p.add_argument("--format", default="c", choices=("c", "bin", "both"),
                   help="c: the constexpr header (default); bin: the blob the panel "
                        "reads at run time; both: header to --out, blob to --bin-out")
    p.add_argument("--bin-out",
                   help="blob path for --format both (default: --out with .bin)")
    args = p.parse_args()

    args.ranges = [float(r) for r in args.ranges.split(",")]
    args.shade_ranges = [float(r) for r in str(args.shade_ranges).split(",")]
    args.tol_px = [float(t) for t in str(args.tol_px).split(",")]
    if len(args.tol_px) == 1:
        args.tol_px *= len(args.ranges)
    if len(args.tol_px) != len(args.ranges):
        sys.exit("--tol-px needs one value or one per --ranges entry")
    if args.skip_relation is None:
        args.skip_relation = [1252425]
    args.land_side = 1 if args.land_side == "left" else -1

    if args.source == "ne":
        if not args.ne_path:
            sys.exit("--source ne needs --ne-path")
        src = lines_from_ne(args.ne_path)
    else:
        src = lines_from_osm(fetch_osm(args.lat, args.lon, max(args.ranges), args.cache))

    def project(line):
        pts = []
        for lat, lon in line:
            dist, brg = range_bearing(args.lat, args.lon, lat, lon)
            pts.append((dist * math.sin(brg * DEG), dist * math.cos(brg * DEG)))
        return pts

    raw = [project(line) for line in src]

    water = []
    if args.source == "osm" and not args.no_harbours:
        rings = harbour_rings(fetch_water(args.lat, args.lon, max(args.ranges), args.cache),
                              set(args.skip_relation))
        for ring in rings:
            pts = project(ring)
            if ring_area(pts) < 0:  # store every ring with the water on its left
                pts.reverse()
            water.extend(split_long(pts, args.max_segment_nm))
        if water:
            before = len(raw)
            raw = [w for w in raw if inside_fraction(w, water) < 0.5]
            print(f"  water    {len(water)} shore lines; dropped "
                  f"{before - len(raw)} coastline ways that run through water")

    scales, summary = [], []
    for r, tol_px in zip(args.ranges, args.tol_px):
        scale = args.radius_px / r
        coast, shore = [], []
        for pts in raw:
            if all(math.hypot(*p) > r * 1.05 for p in pts):
                continue
            coast.extend(clip_circle(douglas_peucker(pts, tol_px / scale), r))
        for pts in water:
            if all(math.hypot(*p) > r * 1.05 for p in pts):
                continue
            shore.extend(clip_circle(douglas_peucker(pts, tol_px / scale), r))
        coast_lines = to_pixels(join_lines(coast), scale)
        shore_lines = to_pixels(join_lines(shore), scale)
        lines = coast_lines + shore_lines
        # 0 means "no shading here": three parallels six pixels apart are 4 km of
        # land at 25 nm, so they smear a harbour instead of shading it.
        shade = any(abs(r - q) < 1e-6 for q in args.shade_ranges)
        side = args.land_side if shade else 0

        def has_room(line):
            """Whether three parallels at this spacing fit inside the feature.

            A small island fills up solid and reads as a blob rather than as
            shading — New York has hundreds of them, and they turned the scope
            into a dark mass. Anything shorter than six spacings across stays
            unshaded and is drawn as a plain outline.
            """
            xs = [p[0] for p in line]
            ys = [p[1] for p in line]
            return math.hypot(max(xs) - min(xs), max(ys) - min(ys)) >= 6 * args.line_spacing

        # Harbour rings are never shaded. Their bays are a few pixels wide, so a
        # band running inland from both banks fills the water and the port reads
        # as land — the one thing the coastline is there to prevent.
        sides = ([side if has_room(l) else 0 for l in coast_lines]
                 + [0] * len(shore_lines))
        scales.append({"range": r, "lines": lines, "sides": sides,
                       "coast": len(coast_lines), "shore": len(shore_lines)})
        summary.append(f"{r:g} nm {len(lines)} lines ({len(coast_lines)} coast, "
                       f"{len(shore_lines)} harbour) {sum(len(l) for l in lines)} points")

    # How many parallels the shading gets is a property of the coast, not a taste:
    # three bands across Sydney's open water read as a gradient, three across New
    # York's islands fill every channel between them and the scope turns to mud.
    total_lines = sum(len(sc["lines"]) for sc in scales)
    bands = 3 if total_lines <= 120 else (2 if total_lines <= 300 else 1)
    if bands != args.line_count:
        print(f"  shading  {total_lines} lines of coast -> {bands} parallel(s)")
        args.line_count = bands

    counts = "; ".join(summary)
    tables = build_tables(scales, args)
    if args.format in ("c", "both"):
        total = emit_c(args.out, scales, args, counts, tables)
        print(f"\n{args.out}: {total} bytes of tables")
    if args.format in ("bin", "both"):
        if args.format == "bin":
            bin_path = args.bin_out or args.out
        else:
            bin_path = args.bin_out or os.path.splitext(args.out)[0] + ".bin"
        written = emit_bin(bin_path, tables, args)
        print(f"{bin_path}: {written} byte blob "
              f"({len(tables['line_x'])} lines, {len(tables['deltas'])} delta bytes)")
    for s in scales:
        n = sum(len(l) for l in s["lines"])
        print(f"  {s['range']:6g} nm   {len(s['lines']):3d} lines "
              f"({s['coast']} coast, {s['shore']} harbour)  {n:5d} points")

    if not args.no_preview:
        os.makedirs(args.preview_dir, exist_ok=True)
        for s in scales:
            path = os.path.join(args.preview_dir, f"coastline-{s['range']:g}nm.png")
            preview(s["lines"], s["sides"], args, path)
            print(f"  preview {path}")


if __name__ == "__main__":
    main()
