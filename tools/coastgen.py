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
"""

import argparse
import json
import math
import os
import sys
import urllib.parse
import urllib.request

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

def overpass_query(lat, lon, radius_nm):
    dlat = radius_nm / 60.0 * 1.08
    dlon = dlat / max(math.cos(lat * DEG), 0.1)
    bbox = f"{lat - dlat:.4f},{lon - dlon:.4f},{lat + dlat:.4f},{lon + dlon:.4f}"
    return f'[out:json][timeout:180];way["natural"="coastline"]({bbox});out geom;'


def fetch_osm(lat, lon, radius_nm, cache_dir):
    key = f"{lat:.3f}_{lon:.3f}_{radius_nm:.0f}.json"
    path = os.path.join(cache_dir, key)
    os.makedirs(cache_dir, exist_ok=True)
    if os.path.exists(path):
        print(f"cached   {path}")
        return json.load(open(path))
    query = overpass_query(lat, lon, radius_nm)
    print(f"fetching {len(query)} byte query from Overpass (can take a minute)...")
    req = urllib.request.Request(
        "https://overpass-api.de/api/interpreter",
        data=urllib.parse.urlencode({"data": query}).encode(),
        headers={"User-Agent": "adsb-monitor coastgen/1.0"})
    with urllib.request.urlopen(req, timeout=300) as r:
        raw = r.read()
    json.loads(raw)  # fail here rather than at the first use
    with open(path, "wb") as f:
        f.write(raw)
    print(f"saved    {path} ({len(raw) / 1024:.0f} KB)")
    return json.loads(raw)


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


# --------------------------------------------------------------------------
# Output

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
    """C's lroundf: half away from zero, not Python's banker's rounding."""
    return int(math.floor(v + 0.5)) if v >= 0 else -int(math.floor(-v + 0.5))


def hachures(line, side, gap, length):
    """Short landward strokes along one line, as (x0, y0, x1, y1) in pixels.

    Mirrors drawCoast() in Ui.cpp: one stroke every `gap` pixels walked along
    the line, running `length` pixels perpendicular to the segment towards the
    land. Keeping the two in step is what makes a preview a truthful picture of
    what the device draws.
    """
    out, since = [], 0
    for (x0, y0), (x1, y1) in zip(line, line[1:]):
        dx, dy = x1 - x0, y1 - y0
        seg = math.hypot(dx, dy)
        if seg == 0:
            continue
        ux, uy = side * dy / seg, -side * dx / seg  # landward, one pixel long
        sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
        ax, ay = abs(dx), abs(dy)
        err, x, y = ax - ay, x0, y0
        head = True  # the pixel the previous segment ended on: not counted twice
        while True:
            if head:
                head = False
            elif since + 1 >= gap:
                since = 0
                hx, hy = x + iround(length * ux), y + iround(length * uy)
                if (hx, hy) != (x, y):
                    out.append((x, y, hx, hy))
            else:
                since += 1
            if x == x1 and y == y1:
                break
            e2 = 2 * err
            if e2 > -ay:
                err -= ay
                x += sx
            if e2 < ax:
                err += ax
                y += sy
    return out


def draw_segment(px, w, h, cx, cy, x0, y0, x1, y1, colour):
    """Bresenham, clipped to the canvas: the same walk plotLine() makes."""
    dx, dy = abs(x1 - x0), abs(y1 - y0)
    sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
    err = dx - dy
    while True:
        X, Y = cx + x0, cy + y0
        if 0 <= X < w and 0 <= Y < h:
            px[Y * w + X] = colour
        if x0 == x1 and y0 == y1:
            break
        e2 = 2 * err
        if e2 > -dy:
            err -= dy
            x0 += sx
        if e2 < dx:
            err += dx
            y0 += sy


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


def hachures(line, side, gap, length):
    """Short landward strokes along one line, as (x0, y0, x1, y1) in pixels.

    Mirrors drawCoast() in Ui.cpp: the stroke is placed every `gap` pixels of
    line walked, and runs `length` pixels perpendicular to the segment, to the
    side the land is on. Keeping the two in step is what makes a preview a
    truthful picture of the device.
    """
    out, since = [], 0
    for (x0, y0), (x1, y1) in zip(line, line[1:]):
        dx, dy = x1 - x0, y1 - y0
        seg = math.hypot(dx, dy)
        if seg == 0:
            continue
        ux, uy = side * dy / seg, -side * dx / seg  # landward, one pixel long
        sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
        ax, ay = abs(dx), abs(dy)
        err, x, y = ax - ay, x0, y0
        head = True  # the pixel the previous segment ended on: not counted twice
        while True:
            if head:
                head = False
            elif since + 1 >= gap:
                since = 0
                hx, hy = x + iround(length * ux), y + iround(length * uy)
                if (hx, hy) != (x, y):
                    out.append((x, y, hx, hy))
            else:
                since += 1
            if x == x1 and y == y1:
                break
            e2 = 2 * err
            if e2 > -ay:
                err -= ay
                x += sx
            if e2 < ax:
                err += ax
                y += sy
    return out


def iround(v):
    """C's lroundf: half away from zero, not Python's banker's rounding."""
    return int(math.floor(v + 0.5)) if v >= 0 else -int(math.floor(-v + 0.5))


def bresenham(px, w, x0, y0, x1, y1, cx, cy, colour):
    dx, dy = abs(x1 - x0), abs(y1 - y0)
    sx, sy = (1 if x0 < x1 else -1), (1 if y0 < y1 else -1)
    err = dx - dy
    while True:
        X, Y = cx + x0, cy + y0
        if 0 <= X < w and 0 <= cy + y0 * 0 + (y0 + cy) - cy < w:
            pass
        if 0 <= X < w and 0 <= Y < len(px) // w:
            px[Y * w + X] = colour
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
    bg, ring, coast, hash_ = (0, 0, 0), (0x1f, 0x4d, 0x2b), (0x24, 0x4a, 0x3a), (0x1c, 0x3a, 0x2d)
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
    for line, side in zip(lines, sides):
        for (x0, y0), (x1, y1) in zip(line, line[1:]):
            draw_segment(px, w, h, cx, cy, x0, y0, x1, y1, coast)
        for hx0, hy0, hx1, hy1 in hachures(line, side, args.hash_gap, args.hash_len):
            draw_segment(px, w, h, cx, cy, hx0, hy0, hx1, hy1, hash_)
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


def emit_c(path, scales, args, counts):
    """One header of constexpr arrays: they live in flash, and only the one
    translation unit that includes it pays for them."""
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
    ranges = ", ".join(f"{r:g}" for r in args.ranges)

    body = f'''// Generated by tools/coastgen.py — do not edit.
//
// Coastline for the radar's ranges, already projected to the {args.scope} px scope,
// simplified to {args.tol_px:g} px and clipped to its {args.radius_px} px radius, so the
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
// stored point order, -1 to the right. OSM coastline ways carry land on their
// left, and projecting east/north onto x/-y keeps that handedness, so it is +1
// throughout here; the array is per line because a source that does not follow
// the convention can reverse individual ways.
//
// The hachures are drawn at draw time from kHashGap and kHashLen rather than
// baked: they are strokes along the line, not geometry of their own, and
// storing them would cost more than the coast itself.
#pragma once
#include <cstdint>

namespace coast {{

inline constexpr int kScales = {len(scales)};
inline constexpr float kRangeNm[kScales] = {{{", ".join(cfloat(r) for r in args.ranges)}}};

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

inline constexpr int8_t kHashGap = {args.hash_gap};  // px of coast between hachures
inline constexpr int8_t kHashLen = {args.hash_len};  // hachure length, landward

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


# --------------------------------------------------------------------------

def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--lat", type=float, default=-33.8688)
    p.add_argument("--lon", type=float, default=151.2093)
    p.add_argument("--ranges", default="5,10,25,50", help="the radar's ranges in nm, smallest first")
    p.add_argument("--tol-px", type=float, default=1.0, help="simplification tolerance in scope pixels")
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
    p.add_argument("--hash-gap", type=int, default=3, help="pixels of coast between hachures")
    p.add_argument("--hash-len", type=int, default=5, help="hachure length in pixels, landward")
    p.add_argument("--no-preview", action="store_true")
    args = p.parse_args()

    args.ranges = [float(r) for r in args.ranges.split(",")]
    args.land_side = 1 if args.land_side == "left" else -1

    if args.source == "ne":
        if not args.ne_path:
            sys.exit("--source ne needs --ne-path")
        src = lines_from_ne(args.ne_path)
    else:
        src = lines_from_osm(fetch_osm(args.lat, args.lon, max(args.ranges), args.cache))

    raw = []
    for line in src:
        pts = []
        for lat, lon in line:
            dist, brg = range_bearing(args.lat, args.lon, lat, lon)
            pts.append((dist * math.sin(brg * DEG), dist * math.cos(brg * DEG)))
        raw.append(pts)

    scales, summary = [], []
    for r in args.ranges:
        scale = args.radius_px / r
        kept = []
        for pts in raw:
            if all(math.hypot(*p) > r * 1.05 for p in pts):
                continue
            kept.extend(clip_circle(douglas_peucker(pts, args.tol_px / scale), r))
        lines = to_pixels(join_lines(kept), scale)
        scales.append({"range": r, "lines": lines, "sides": [args.land_side] * len(lines)})
        summary.append(f"{r:g} nm {len(lines)} lines {sum(len(l) for l in lines)} points")

    counts = "; ".join(summary)
    total = emit_c(args.out, scales, args, counts)
    print(f"\n{args.out}: {total} bytes of tables")
    for s in scales:
        n = sum(len(l) for l in s["lines"])
        print(f"  {s['range']:6g} nm   {len(s['lines']):3d} lines  {n:5d} points")

    if not args.no_preview:
        os.makedirs(args.preview_dir, exist_ok=True)
        for s in scales:
            path = os.path.join(args.preview_dir, f"coastline-{s['range']:g}nm.png")
            preview(s["lines"], s["sides"], args, path)
            print(f"  preview {path}")


if __name__ == "__main__":
    main()
