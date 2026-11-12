# Adding a coastline to the radar — plan

Status: shipped and verified on the device. `tools/coastgen.py` generates
`main/Coastline.h`, `Ui.cpp` draws it into the background image, and it was
updated over the air to the radar, which is running it. Numbers below are
measured; the per-range byte counts are for the current table.

![The radar with the coastline, at 10 nm](screenshot-coast.png)

This is the real device: the radar at 10 nm, its home near Sydney Airport, the
coast of Botany Bay and the eastern beaches drawn under the rings, trails and
blips.

## What is built

Four fixed ranges, one small array of line data per range, all in flash. No
filesystem, no partition change, no mounting, no trigonometry on the device.

| Range | Coastline | Bytes |
|---|---|---|
| 5 nm | 5 lines, 169 points | 363 |
| 10 nm | 3 lines, 245 points | 505 |
| 25 nm | 12 lines, 409 points | 878 |
| 50 nm | 6 lines, 349 points | 728 |
| | tables | **2,502 in all** |

The extra 26 bytes over the plain outline is one `kLineLand` flag per line: which
side of that line the land is on.

For comparison: one 320×320 RGB565 background image is 204,800 bytes, so the
whole coastline is 1.2% of a single screen buffer. `tools/coastgen.py`
regenerates the header in under a second from the cached OSM extract.

Each scale is its own projection. The 25 nm outline carries 409 points because a
pixel is 300 m there; the 50 nm outline carries 349 over four times the area
because a pixel is 600 m. Nothing is stored that could not be distinguished on
screen.

![5 nm](coastline-5nm.png) ![25 nm](coastline-25nm.png)

## What the four ranges mean for the UI

This is the part that changes behaviour, and it is worth being explicit:

- `radius_nm` stops being a free number and becomes one of the four presets. The
  **−** and **+** buttons step through them instead of applying a zoom factor.
- The separate `zoom` setting (0, 1, 2) goes away: the ranges *are* the zoom.
  `viewNm()` becomes `s.radiusNm`, and `kZoom` is deleted.
- `feed::Config.radiusNm` follows, so stepping to 5 nm fetches a 5 nm feed. The
  aircraft list gets shorter, which is correct for a tighter scope.
- `coast::kRangeNm` is the single source of truth for the four values, so the
  screen and the generated data cannot drift apart.

On a stored `zoom` from an older build: the simplest migration is to ignore it
and start at the configured range.

## Drawing it

The scope already has exactly the structure this wants. `renderBackground()`
draws the rings, the cross, the labels and the home mark once into a 320×320
RGB565 canvas in PSRAM (`s_bgBuf`), and every strip the display renders copies
from that image. The coastline has the same lifetime — it changes with the range
and the location, and with nothing else — so it goes into the same image, drawn
before the rings.

The whole of the drawing code is a decode loop:

```cpp
#include "Coastline.h"

// The points are pixels from the home the arrays were generated for, so a
// different location would draw someone else's coast: skip it instead.
bool coastApplies() {
  float dist, bearing;
  geo::rangeBearing(s.homeLat, s.homeLon, coast::kHomeLat, coast::kHomeLon, dist, bearing);
  return dist < 0.1f;
}

void drawCoast(int scale) {
  const uint16_t colour = lv_color_to_u16(kCoast);
  uint16_t shades[3];   // light at the shore, mid, dark inland
  for (int i = 0; i < 3; ++i) shades[i] = lv_color_to_u16(kCoastHash[i]);
  int drawn = 0, walked = 0;
  walkCoast(scale, [&](int line, int x, int y, int nx, int ny) {
    const float side = static_cast<float>(coast::kLineLand[line]);
    const float seg = std::sqrt(static_cast<float>((nx - x) * (nx - x) + (ny - y) * (ny - y)));
    const float ux = seg > 0.0f ? side * (ny - y) / seg : 0.0f;   // landward
    const float uy = seg > 0.0f ? -side * (nx - x) / seg : 0.0f;
    bool head = true;                        // the previous segment's last pixel
    walkPixels(x, y, nx, ny, [&](int px, int py) {
      if (head) { head = false; return; }    // do not count a vertex twice
      if (++walked < coast::kHashGap + kGapWobble[drawn & 3]) return;
      walked = 0;
      s_strokes[drawn++] = stroke_from(px, py, ux, uy);   // round, then lengthen
    });
  });
  // Strokes first, the coast last: a hachure can then never eat the shoreline.
  for (int s = 0; s < drawn; ++s) {
    const CoastStroke t = s_strokes[s];
    walkPixels(t.x0, t.y0, t.x1, t.y1, [&](int x, int y) {
      // Distance to the tip picks the shade: dark at the point, light at the
      // shoulder against the shore, so the band fades inland instead of
      // ending on a hard line of its own.
      const int far = std::max(std::abs(x - t.x1), std::abs(y - t.y1));
      s_bgPixels[y * kScope + x] = shades[far < 2 ? 2 : far < 4 ? 1 : 0];
    });
  }
  walkCoast(scale, [&](int, int x, int y, int nx, int ny) { plotLine(x, y, nx, ny, colour); });
}
```

`plotLine` is a Bresenham into the RGB565 buffer. There is no clipping, because
the generator already cut at the 150 px radius; no projection, because the
points are pixels already; and no allocation — the stroke list is a fixed array
of 1,024, about three times the worst range (320 strokes at 25 nm). The ramp itself is
one array of three `uint16_t`, so it costs no per-stroke state.

The one thing that is easy to miss: today `updateScope()` decides the background
is stale only when `viewNm()` changes. A location change at the same range, or
toggling the coastline, would leave a stale chart. The background needs a full
key:

```cpp
struct BgKey {
  float nm; bool metric; double lat, lon; bool coast;
  bool operator==(const BgKey&) const = default;   // C++20
};

bool renderBackground() {          // was void
  const BgKey key{viewNm(), s.metric, s.homeLat, s.homeLon, s_coast};
  if (key == s_bgKey) return false;
  s_bgKey = key;
  lv_canvas_fill_bg(s_bgCanvas, kBg, LV_OPA_COVER);
  if (s_coast && coastApplies()) drawCoast(bgPixels, kScope, kScope / 2, kScope / 2, scale);
  lv_canvas_init_layer(s_bgCanvas, &layer);
  ...rings, cross, labels, home mark...
  lv_canvas_finish_layer(s_bgCanvas, &layer);
  return true;
}
```

and `updateScope()` becomes `if (renderBackground()) { lv_obj_invalidate(s_scope); return; }`.
`applyUnits()` loses its `s_bgNm = -1` hack, which this replaces.

Drawing is about 2,000 pixel writes at the 25 nm scale — some 1,150 of them
hachure — on a range change or a settings toggle. Never per frame.

## Hachures

The land side of the coast is hatched, old-chart style: a stroke every 4 px of
coastline, 5 px long, perpendicular to it, pointing inland, in a ramp that is
light at the shore and dark at the point (`kCoastHash`, `0x24513d`, `0x1a3d2d`,
`0x122a1f`). The shoreline is drawn brighter than any of them (`kCoast`,
`0x2c604a`), so the coast is the brightest line on the map and the hatching is
tone beside it. The four greys were judged on the panel at screen brightness 100.

The stroke density is a deliberate compromise. At 3 px the band read as a solid
yellow-brown smear at 10 nm and swallowed the shore; at 4 px it reads as a fringe
again and the coast keeps its own weight, while the strokes stay far denser than a
printed comb. At 10 nm that is 223 strokes, 1,129 hachure pixels on 899 px of
coast: 96% of coast pixels have hachure within 2 px and all of them within 4. Both
the gap and the length wobble over a short fixed repeating pattern (the gap by
±1 px, the length by +0–2) so the rhythm is uneven the way a hand pushing a burin
is, and each stroke starts one pixel past its base so the shoreline keeps the
coast colour and never goes dashed.

The ramp is what stops the fringe ending on a line of its own. Each stroke pixel's
shade comes from its Chebyshev distance to the stroke's point: the last two pixels
go dark, the two behind them mid, the shoulder against the shore light. The band
therefore fades inland from light through mid to dark while the shore stays
bright, instead of being one flat colour that a hard dark edge closes off. On the
near-vertical coast the strokes run west, so a 5–7 px stroke is one light pixel, two
mid and the rest dark — dark outnumbering light is structural there, not a bug.

They are collected during the walk and the coast is plotted over them afterwards.
Drawing each stroke where it is found punches a hole in the shoreline wherever a
stroke happens to cross a hairpin bend, which speckles the coast; underneath, the
shore stays continuous. The coast still cuts back the strokes in a creek narrower
than `kHashLen`, which is the right result — the fringe thins into the creek
instead of crossing it.

Beyond that they are derived, not stored. Baking the strokes would have cost
three bytes each and roughly doubled the tables, for geometry that is already
implied by the line: the same pixel walk that plots the coast drops a hachure
every `kHashGap` pixels, offset `kHashLen` pixels along the segment's normal.

That needs one fact the deltas do not carry — which side the land is on — so the
generator emits `kLineLand`, one byte per line, `+1` when the land is to the left
of the stored point order. OSM coastline ways are drawn land-on-the-left by
convention, and projecting east/north onto the scope's x/−y keeps that handedness
(the y flip mirrors the geometry, which is exactly why the check was made against
a land/sea ray cast rather than by eye). `--land-side right` exists for a source
that does otherwise.

Rendered at every range, the strokes are checked at the pixel level against the
host harness, and the hatching side was verified by casting a ray east from each
hachure tip through the OSM extract and counting crossings: 96% of tips land on
land at 5 nm, 83% at 10, 78% at 25 and 82% at 50, against 13–27% for the mirrored
side — the misses are tips that fall into the harbour and Botany Bay, where water
is enclosed by the coast and the parity test calls it land.


## The generator

```sh
./tools/coastgen.py --ranges 5,10,25,50 --lat -33.8688 --lon 151.2093
```

- Standard library only — the projection, Douglas–Peucker, circle clipping and
  the PNG previews are all hand-rolled, because this machine's Python has no
  numpy or shapely.
- OSM coastline from Overpass, cached in `tools/.cache/` so changing the ranges
  or the tolerance does not refetch. `--source ne` uses a Natural Earth GeoJSON
  instead: public domain, no attribution, but far too coarse above 25 nm.
- Join the ways first. OSM splits the coast every few kilometres; left alone the
  25 nm disc is 295 line fragments, and joining takes it to 8. That alone is
  most of the size saving.
- Simplify to `--tol-px` (default 1 px) *at each range*, clip to the disc, round
  to whole pixels, then encode: one absolute start per line and int8 steps.
- Emits `main/Coastline.h` and one preview PNG per range in `docs/`, so the data
  can be looked at before it is flashed.

`--ranges` is the only thing to change if 5/10/25/50 is not the set you want.
`--tol-px 0.75` costs about 25% more bytes and is sharper; `2` saves about 20%
and starts to look angular.

## What was built

1. `Ui.cpp`: `plotLine`, `drawCoast`, `coastApplies`, the `BgKey` change,
   `renderBackground` returning `bool`, and `applyCoast`. `Coastline.h` is
   included; nothing in CMake changed.
2. Four ranges instead of radius + zoom: `kZoom` deleted, the +/− buttons
   stepping `coast::kRangeNm`, `viewNm()` returning `s.radiusNm`, the status
   line no longer having a "of N in air" case because the fetch radius and the
   scope range are now the same number.
3. `Settings.h`: `coast` field, plus `snapRadius()` so a stored or typed radius
   that is not one of the four moves to the nearest.
4. `main.cpp`: `setCoast` / `onChange("coast")` / `onCoastChosen`, and
   `onRangeChosen` wired to `saveInt("radius_nm", ...)` so stepping the range
   goes through the same path as the web page.
5. `WebPage.h`: Coastline select, radius select, `'coast'` in `ints`.
6. On-screen settings: `Sweep`, `Metric` and `Coast` three across at
   `montserrat_12`, 45 px each.

## Testing

- Compare `/screenshot` at each range against the preview PNGs — same pixels, or
  the decode is wrong.
- Set the location 20 nm away and confirm the coastline is *not* drawn — the
  data is pixels from the baked home, and `coastApplies()` is what stops it from
  sprawling around a centre it was never cut for. Regenerate to get it back.
- Check a plane over water is drawn over water at 5 nm.
- Check the first paint after boot: `renderBackground()` runs in `init()`.
- Check the hatching lands on land at each range — a host harness that includes
  `Coastline.h` and re-implements `drawCoast` matches the generator's preview
  pixel for pixel, and a ray cast through the OSM extract at each hachure tip
  says whether the tip is on land.
- Check the hachures against the screenshot statistics, since the fringe is
  judged in counts rather than by eye: the hachure ramp must stay at
  `(36, 81, 61)`, `(26, 61, 45)` and `(18, 42, 31)` and the coast at
  `(44, 96, 74)`; no coast pixel may be left wearing a hachure shade (0 lost,
  0 isolated); and at 10 nm there should be roughly 220 strokes reaching 5–7 px,
  so that every one of the ~900 coast pixels has hachure within 4 px.

## Limits and risks

- **One location.** The points are pixels from the configured home, so moving
  the radar means regenerating; until you do, the header's `kHomeLat`/`kHomeLon`
  make the firmware skip the coastline rather than draw it in the wrong place. This
  is the real cost of storing pixels instead of lat/lon, and at 2.3 KB a
  regenerate-and-flash is cheap. If the location needs to change often, store
  nm offsets from home and accept ~2× the size plus a projection at draw time.
- **Four ranges, fixed at build time.** That is the trade that made the arrays
  small. Changing them is one command plus a rebuild.
- **Denser coastlines cost more.** Sydney gives 2.3 KB; a fjord or archipelago
  can be several times that. The tool prints the totals, and the previews show
  what would be drawn.
- **OSM is ODbL**, so credit it in the README and on the settings page.
  `--source ne` is public domain.
- **Do not draw the coast after `lv_canvas_finish_layer`**, or it covers the
  rings and labels.
- **Overpass is only needed to regenerate**, never to build or run.
