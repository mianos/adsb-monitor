# Landmarks on the scope

**Status, 1 Dec: working on the 7B.** The settings page has a map with the
coastline and the range rings on it. An SVG or PNG is dropped in, dragged to a
place, given a colour, and saved to the monitor; the monitor draws it at that
latitude and longitude on every boot, before Wi-Fi is up.

The point is orientation. "That's the airport, that's the bridge" is how someone
reads a radar picture of their own city, and it is the one thing the coastline
alone cannot say.

## 1. What is stored

One blob, in the `assets` partition, holding up to 24 glyphs:

| | |
|---|---|
| header | 24 bytes |
| records | 32 bytes each, one per glyph |
| masks | 4 bits per pixel, two pixels per byte, high nibble first |

All little-endian.

```
header
  0  u32  magic "GLY1"                 0x31594C47
  4  u16  format                       1
  6  u16  header bytes                 24
  8  u32  payload bytes                records + masks
 12  u32  crc32 of the payload
 16  u16  count                       0..24
 18  u16  reserved                    0
 20  u32  reserved                    0

record (count of them, at 24)
  0  i32  latitude  x 1e7
  4  i32  longitude x 1e7
  8  u16  colour, RGB565
 10  u8   width   1..64
 11  u8   height  1..64
 12  u32  mask offset, from the start of the payload
 16  char name[16], NUL padded
```

The payload begins at 24 and its first `count * 32` bytes are the records, so a
mask offset below that overlaps them and is rejected. A row is `(width + 1) / 2`
bytes; the last byte of an odd row has a zero low nibble.

Limits: **24 glyphs, 8192 bytes** including the 12-byte slot header
(`Glyphs.cpp` refuses to store more; the page refuses to pack more). At 32 px a
glyph is 512 bytes, so sixteen fit; at 48 px it is 1152 and seven do. At 16 px it
is 128, so the twenty-four glyph limit is reached with 3 KB to spare. A wider,
flatter icon costs less.

## 2. Why it lives in flash

The panel draws the set before the network is up, on the first frame of every
boot, the same way the compiled coastline is drawn. Nothing has to be fetched,
so a monitor on someone else's network with no route to `adsb.mianos.com` still
has its landmarks.

`Glyphs::adopt()` is the pattern from `CoastRuntime::adopt()`: every field is
checked into locals — magic, format, header size, payload length, CRC, count,
record table, each width and height, each offset, each name byte — and only then
is anything published. A blob that fails leaves the set in use untouched.

## 3. The assets partition

The 128 KB partition at `0xC20000` now carries two kinds of asset:

```
0x00000  coastline slot 0   56 KB
0x0E000  coastline slot 1   56 KB
0x1C000  landmark slot 0     8 KB
0x1E000  landmark slot 1     8 KB
```

Each has two slots and a sequence number, so a write that is interrupted costs
the new copy and not the old one; both readers take the newest slot that passes
its CRC. The coast slots were 64 KB each before the landmarks arrived. A Sydney
map is 7 KB and the worst realistic case is 40–80 KB, so 56 KB still holds
ordinary maps; one that does not fit is adopted into RAM and only re-fetched on
the next boot. `Assets.h` is the one place these numbers live.

The partition table itself is unchanged, so this went out as an OTA update.

## 4. The page

`GET /glyphs.bin` returns the stored blob and `GET /coast.bin` the coastline the
scope is drawing — the fetched map, or the compiled one written back out as a
blob. The page parses both, draws the coast under the rings and the glyphs on
top, and packs the whole set again on save.

Uploads are rasterised in the browser, not on the panel:

- the image is drawn into a 96×96 canvas, fitted;
- if any pixel is less than opaque the file is treated as ink-on-transparent and
  the alpha channel is the mask; otherwise the mask is darkness, which is what a
  black glyph on a white sheet needs;
- the ink is cropped to its bounding box and box-filtered down to the size
  chosen on the page, on its long side, then quantised to 4 bits. Each output
  pixel takes the larger of the cell's average and 85% of its peak, so a
  one-pixel stroke does not fade to a quarter of its value when a glyph is
  made small; filled shapes are unaffected.

The size is chosen at upload, on a slider between 12 and 48 px with 24 the
default, and the mask is authored at exactly that size, so the panel draws it 1:1: no resampling between the browser and
the glass. (The first cut authored everything at 48 and the panel averaged it down
to 32, which is a 2/3 blur on every glyph; that is why they looked soft.) On a
smaller board the mask is scaled by its `kPx / 32`, so the 4" panel draws a 48 px
glyph at 25. A glyph is drawn as an A8 image with its colour as `recolor`: one
blend, no per-pixel arithmetic of ours.

Placement is a click on the map (an inverse haversine from the pixel) or a typed
latitude and longitude. The screenshot check: `curl -o screen.bmp
http://<host>/screenshot` after saving.

The airport, the bridge, the opera house and the Parramatta towers are about
2–11 nm from the default Sydney centre. The bridge and the opera house are a
kilometre apart, so at 25 nm their glyphs sit on top of each other — four pixels
between centres — and they separate at 10 nm and below. Nothing is hidden: what
the page shows overlapped is what the panel shows overlapped.

## 5. Where the drawing sits

`Ui.cpp` bakes the glyphs into the scope background, after the coast and before
the rings. They do not move between range changes any more than the coast does,
so they cost nothing per frame. `ui::refreshGlyphs()` bumps a generation that
the UI tick compares; a change rebuilds the background once.

Landmarks outside the visible radius are skipped, as are the ones whose box
falls into a corner the round case hides.
