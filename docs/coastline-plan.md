# Adding a coastline to the radar — plan

Status: shipped and verified on the device. `tools/coastgen.py` generates
`main/Coastline.h`, `Ui.cpp` draws it into the background image, and it was
updated over the air to the radar, which is running it. Numbers below are
measured; the per-range byte counts are for the current table.

The first version drew only the OSM coastline, and the OSM coastline in Sydney
skips the harbour — Sydney Harbour, Middle Harbour and Broken Bay are water
polygons cut straight across their mouths. The radar showed the ocean shore and
no harbour at any range. That is fixed (see "Harbours" below); the table now
carries both sources.

![The radar with the coastline, at 10 nm](screenshot-coast.png)

This is the real device: the radar at 10 nm, its home near Sydney Airport, the
coast of Botany Bay and the eastern beaches drawn under the rings, trails and
blips.

## What is built

Four fixed ranges, one small array of line data per range, all in flash. No
filesystem, no partition change, no mounting, no trigonometry on the device.

| Range | Coast + harbour lines | Points | Bytes |
|---|---|---|---|
| 5 nm | 5 + 9 | 420 | 910 |
| 10 nm | 3 + 4 | 782 | 1,599 |
| 25 nm | 22 + 5 | 553 | 1,241 |
| 50 nm | 13 + 5 | 349 | 788 |
| | | | **4,566 in all** |

The extra byte over the plain outline is one `kLineLand` flag per line: which side
of that line the land is on, or `0` for a range the shading is off on.

For comparison: one 320×320 RGB565 background image is 204,800 bytes, so the
whole coastline is 2.2% of a single screen buffer. `tools/coastgen.py`
regenerates the header in about five seconds from the cached OSM extract.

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
  uint16_t shades[coast::kLineCount];   // one shade per parallel, lightest first
  for (int i = 0; i < coast::kLineCount; ++i) shades[i] = lv_color_to_u16(kCoastHash[i]);
  for (int l = coast::kLineCount - 1; l >= 0; --l) {
    const float off = static_cast<float>(coast::kLineSpacing * (l + 1));
    walkCoast(scale, [&](int i, int x, int y, int nx, int ny) {
      const int dx = nx - x, dy = ny - y;
      const float seg = std::sqrt(static_cast<float>(dx * dx + dy * dy));
      if (seg <= 0.0f) return;
      const float side = static_cast<float>(coast::kLineLand[i]);
      // Landward normal, one pixel long: left of the walk — where the land is —
      // is (dy, -dx), and y runs down the scope.
      const float ux = side * dy / seg, uy = -side * dx / seg;
      // Rounded once per segment, not per pixel: the parallels only have to
      // follow the shore, and a per-pixel normal makes a diagonal crawl.
      const int ox = static_cast<int>(lroundf(off * ux));
      const int oy = static_cast<int>(lroundf(off * uy));
      plotLine(x + ox, y + oy, nx + ox, ny + oy, shades[l]);
    });
  }
  // The parallels descend from the far, dark one to the near, light one and the
  // shoreline is drawn last, so the coast can never be punched through and a
  // dark line can never land on top of a lighter one.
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

Drawing is about 2,000 pixel writes at the 10 nm scale, four fifths of them shading,
and some 5,000 at 25 nm. On a range change or a settings toggle; never per frame.

## Inland parallels

The land side of the coast is shaded with lines that run parallel to it, two and
four pixels inland, the shoreline making the third, in a ramp that steps darker
outward (`kCoastHash`, `0x122a1f`, `0x0c1c15`, `0x07110c`). The shoreline is drawn
brighter than any of them (`kCoast`, `0x2c604a`), so the coast is the brightest
line on the map and the shading is tone beside it. The four greys were judged on
the panel at screen brightness 100.

Each parallel is placed by offsetting every coast segment along its own landward
normal, so it follows the shore's bends instead of combing across them. The
normal is `(side * dy, -side * dx) / |seg|` — y runs down the scope, so the left of
the walk, where the land is, is `(dy, -dx)` — and it is rounded once per segment
rather than per pixel, because a per-pixel normal makes a diagonal crawl. Both
segment endpoints take the same offset, so each parallel stays a translation of
the shore rather than a resampling of it.

The shades are deliberately dim: the brightest parallel is only as dark as the
whole hatched band this replaced used to bottom out at, each level roughly half
its former value. The density is worth it — it is continuous, so it reaches every
coast pixel — but three continuous lines beside a bright shore read as clutter
unless their own weight is low, and at the old brightness the band competed with
the shore instead of receding behind it.

The parallels thin out where the water is narrow. Three lines need room, and this
harbour has rivers four pixels across: a line set six back from one bank is already
on the other, so the band folds back over itself and reads as a smear rather than
as tone. Every segment therefore measures the first chart ink along its own
landward normal, and a level whose offset would reach past that is dropped. The
measure is minimum-filtered over each segment and its two neighbours so a level
drops out over a stretch of feature instead of stippling segment by segment, and
the innermost line has a requirement of zero, so it is never dropped and every
creek keeps its own edge. The measure is capped at the furthest offset, and the
edge of the canvas counts as free: clipping is what ends it there, not water.

Ordering follows from the measure. The shore is drawn first, because the room test
has to measure against it, then the levels run inward out, each leaving any pixel
that already carries ink so a near line beats a far one and nothing can eat the
coast; the shore is repainted at the end to close the gaps where a skipped pixel
grazed it. The coast still cuts back the parallels in a creek narrower than twice
the spacing, which is the right result — the shading thins into the creek instead
of crossing it.

Beyond that they are derived, not stored. Baking them would have cost a byte per
parallel per point and roughly tripled the tables, for geometry that is already
implied by the line: the same pixel walk that plots the coast is walked again,
once per level, with that level's normal offset.

That needs one fact the deltas do not carry — which side the land is on — so the
generator emits `kLineLand`, one byte per line, `+1` when the land is to the left
of the stored point order. OSM coastline ways are drawn land-on-the-left by
convention, and projecting east/north onto the scope's x/−y keeps that handedness
(the y flip mirrors the geometry, which is exactly why the check was made against
a land/sea ray cast rather than by eye). `--land-side right` exists for a source
that does otherwise.

Coverage is total: at 10 nm every one of the 2,497 coast pixels has shade within
2 px, and the three levels together are 5,065 pixels. That figure was 854 of 899
before the harbour was in the table, when the 10 nm disc held only three coast ways.

The land side of the *coastline* was verified by casting a ray east from each
parallel's point through the OSM extract and counting crossings: 96% of points land
on land at 5 nm, 83% at 10, 78% at 25 and 82% at 50, against 13–27% for the mirrored
side — the misses are points that fall into the harbour and Botany Bay, where water
is enclosed by the coast and the parity test calls it land.

The side of a harbour ring does not matter, because rings are not shaded: that
paragraph measured a version that did, and 7 of 1,125 tips were in water then
(0.6%, all on the shoreline where a pixel straddles the edge). With the shading
off the harbour reads as water on the panel, which is the property worth testing:
switch `coast` off and back on and the black bays of the port fill in.

## Harbours

The first version of this only asked Overpass for `way["natural"="coastline"]`, and
the radar showed no Sydney Harbour at any range. The cause is in OSM, not in the
table: Sydney's harbour shoreline is not coastline. Port Jackson is relation
15522136 (`natural=water`, `water=harbour`), and Middle Harbour, North Harbour,
Broken Bay and Pittwater are separate ones. Where a water polygon takes over, the
coastline does not go into the inlet at all — it closes across the mouth with a
crude way of three points, so at the Heads the coastline runs from the inner north
shore straight out to sea. A coastline-only bake therefore draws the open shore and
nothing inside the heads, which reads as a harbour that is not there.

The generator now fetches `relation["natural"="water"]["water"="harbour"]` for the
same bounding box, assembles each relation's outer member ways into rings, and
draws those rings as shore in the water colour. Three details make it look right:

- **Drop the coastline ways that run through the water.** A way with more than half
  its sampled length inside a harbour polygon is a closure way, not shore; two of
  them cover the Heads, 39 in all over the four harbour systems. Dropping them is
  what leaves the mouth an opening rather than a bar.
- **Cut the ring at any segment over 600 m.** The polygons are closed with the same
  crude ways, so the rings carry the same chords; every other segment in the Port
  Jackson ring is about 10 m, and only two reach past 600 m.
- **Skip relation 1252425.** It is an older "Sydney Harbour" polygon traced on
  council boundaries — its own OSM note says so — and drawing it as well puts
  straight lines through the city. `--skip-relation` names it; any two polygons
  that cover the same water are separated automatically by sampling one against the
  other.

The rings are **not** shaded, at any range. This was the second thing that went
wrong: shading them is cartographically correct — the land round a harbour bay is
land — but a bay is two to six pixels across, so three parallels running inland
from each bank fill the water, and at 10 nm the port came out as solid land. The
device showed a thicket where the harbour should be, which is a worse result than
not drawing it. Harbour lines therefore carry `kLineLand = 0`, and the water they
enclose stays black. The ocean coast keeps its band.

The four harbours add 2,064 bytes to the tables and turn a scope with a bare ocean
shore into a map of the port.

## The generator

```sh
./tools/coastgen.py --ranges 5,10,25,50 --lat -33.9200194 --lon 151.1998104 --tol-px 1,1,1.4,2
```

- Standard library only — the projection, Douglas–Peucker, circle clipping and
  the PNG previews are all hand-rolled, because this machine's Python has no
  numpy or shapely.
- OSM coastline from Overpass, cached in `tools/.cache/` so changing the ranges
  or the tolerance does not refetch, and the harbour polygons cached next to it
  under a `.water.json` key. Overpass 502s often enough that each query is tried
  on two mirrors twice before giving up. `--source ne` uses a Natural Earth
  GeoJSON instead: public domain, no attribution, but far too coarse above 25 nm
  and it has no harbours, so `--no-harbours` is implied.
- Join the ways first. OSM splits the coast every few kilometres; left alone the
  25 nm disc is 295 line fragments, and joining takes it to 8. That alone is
  most of the size saving.
- Simplify to `--tol-px` *at each range*, clip to the disc, round to whole
  pixels, then encode: one absolute start per line and int8 steps. `--tol-px`
  takes one value or one per range — 1,1,1.4,2 here — because a harbour two pixels
  wide at 50 nm aliases into a smear at a tolerance meant for 5 nm.
- Emits `main/Coastline.h` and one preview PNG per range in `docs/`, so the data
  can be looked at before it is flashed.

`--ranges` is the only thing to change if 5/10/25/50 is not the set you want.
`--tol-px 0.75` costs about 25% more bytes and is sharper; `2` saves about 20%
and starts to look angular. `--shade-ranges` picks which ranges get the landward
parallels (5,10 by default: at 25 nm and out they are kilometres apart and fill the
space between harbour peninsulas), and `--no-harbours` goes back to coastline only.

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
- Check the shading lands on land at each range — a host harness that includes
  `Coastline.h` and re-implements `drawCoast` matches the generator's preview
  pixel for pixel, and a ray cast through the OSM extract at each parallel's
  point says whether it is on land.
- Check the shading against the screenshot statistics, since a fence that faint is
  judged in counts rather than by eye. The RGB565 panel quantises, so read the
  capture in its rendered values: the ramp must be `(16, 40, 24)`, `(8, 28, 16)`
  and `(0, 16, 8)` against a coast of `(41, 97, 74)`, with no pixel within 3 units
  per channel of two classes. No coast pixel may be lost, differing from the mask,
  or left isolated (0 / 0 / 0 beyond the ~10 that the ring and markers already
  cause); the lightest parallel must peak at 2 px from the shore, the mid at 4 and
  the dark at 6; and every drawn coast pixel must have shade within 2 px.
- Check the harbour at each range: 5 and 10 nm must show the branching system, the
  25 and 50 nm rings a compact inlet, and the Heads must stay an opening rather
  than a bar. The generated table makes that checkable without a device — the
  10 nm mouth at (67, −77) is 4 px from the nearest drawn shore, and a table with a
  closure way left in scores 0.
- Check the thinning against the same capture: the two outer levels must nearly
  vanish over the rivers and the harbour and be untouched on open water. A box on
  the Cooks River is the standing case — the outer levels fall by roughly a half
  and three quarters there while the light line does not move — and a box on the
  southern ocean front is the control, where all three survive. If the outer levels
  disappear on open water the room measure is reading the shore's own pixels.

## Limits and risks

- **One location.** The points are pixels from the configured home, so moving
  the radar means regenerating; until you do, the header's `kHomeLat`/`kHomeLon`
  make the firmware skip the coastline rather than draw it in the wrong place. This
  is the real cost of storing pixels instead of lat/lon, and at 4.6 KB a
  regenerate-and-flash is cheap. If the location needs to change often, store
  nm offsets from home and accept ~2× the size plus a projection at draw time.
- **Four ranges, fixed at build time.** That is the trade that made the arrays
  small. Changing them is one command plus a rebuild.
- **Denser coastlines cost more.** Sydney gives 4.6 KB; a fjord or archipelago
  can be several times that. The tool prints the totals, and the previews show
  what would be drawn.
- **OSM is ODbL**, so credit it in the README and on the settings page.
  `--source ne` is public domain.
- **Do not draw the coast after `lv_canvas_finish_layer`**, or it covers the
  rings and labels.
- **Overpass is only needed to regenerate**, never to build or run.
