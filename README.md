# adsb-monitor

A desk radar for planes around you. It runs on the Freenove FNK0104S (ESP32-S3 with a
4.0 inch 320x480 IPS touch screen) and on the Waveshare ESP32-P4-WIFI6-Touch-LCD-7B
(7.0 inch 1024x600). It fetches aircraft positions from a free online ADS-B
aggregator ([adsb.fi](https://adsb.fi) by default) over Wi-Fi, or from your own
receiver on the local network.

![The radar and aircraft list on the display](docs/screenshot.png)

![The same screen on the 7" panel](docs/screenshot-7b.png)

## What it shows

The screen is landscape, laid out for a case with a round window over the radar
and a rectangular one over the panel:

- **Radar (left):** you're in the middle, north is up, and there are three range
  rings with their distance in nautical miles. Nothing is drawn in the corners
  outside the circle. A dim coastline shows where the land is, so a plane leaving
  over water reads as one. It is generated for the four ranges and this location
  (see [Coastline](#coastline)); `Coast` in the settings turns it off. Each plane is a small plane shape pointing the way it's
  flying, and each helicopter a dot with a rotor cross, with the callsign next
  to it. A fading trail shows where it's been. A sweep line goes round every
  4 seconds, and each aircraft moves, or first appears, as the beam passes it,
  then dims until the next pass, like the glow on a real scope. With the sweep
  turned off, aircraft move steadily between updates instead.
  The colour shows the altitude:
  - grey: on the ground
  - orange: below 2,000 ft
  - yellow: below 10,000 ft
  - green: below 20,000 ft
  - blue: below 30,000 ft
  - purple: 30,000 ft and above
  - red: the plane is squawking an emergency

  Units are feet, nautical miles and knots, as in aviation, unless Metric is
  on. In the list, altitudes above 18,000 ft are shown as flight levels, for
  example FL350.
- **List (top right):** the aircraft on the radar, up to 30, one line each with
  callsign, altitude (with an arrow if it is climbing or descending) and
  distance. Flying aircraft come first, nearest
  first, then those on the ground. A tighter range fetches less, so the list
  shortens with it. Swipe to scroll.
- **Status (bottom right):**
  - the time, how many aircraft are in the air now, and how long ago the data
    was updated (red with STALE if the last update failed)
  - the provider and how long its last request took, plus the HTTP error and
    rate-limit counts if it sends them
  - traffic: the average number in the air over the last hour, and how many
    different aircraft flew in that hour (counted since boot until it has run
    an hour)
  - **−** and **+** to change the range, and the gear for settings

Touch:

- **Tap a plane or a list row** to see its details: registration, type, altitude,
  climb or descent rate, speed, track, distance and bearing, squawk, and ICAO hex.
  Tap the details to go back.
- **Tap an empty part of the radar**, or use **+** and **−**, to step through the
  four ranges: 50, 25, 10 and 5 nm. **+** steps in, **−** out, and tapping the
  radar at 5 nm goes back to 50. The range is the fetch radius too, so a tighter
  scope fetches less, and it is remembered across restarts.
- **Tap the gear** to choose how aircraft on the ground are shown: grouped into
  count badges, each one, or hidden, and to turn the **Sweep**, **Metric** units
  and **Coast** coastline on or off. The choices are saved, the same as on the settings page.
  Tap **Done** or the gear again to go back to the list.

## First start

The card that ships in the box is [docs/quickstart.md](docs/quickstart.md), printed
as [docs/quickstart.pdf](docs/quickstart.pdf); it is written for whoever receives
the monitor, not for the person who built it.

**4" panel (ESP32-S3).** Power it from USB-C. The screen asks for Wi-Fi; send it with
the ESP-Touch app on your phone (version 2). To set it up again, hold **BOOT** for
three seconds within the first minute of a boot.

**7" panel (ESP32-S3-Touch-LCD-7B).** Power it. With no network stored it comes up
as the access point **adsb-setup**: join it from a phone and the setup page opens by
itself (or go to `192.168.4.1`). To set it up again — a new router, or a monitor that
has moved house — tap the gear, then **Reset Wi-Fi** twice. A stored network that is
out of range keeps the board from offering the access point, so that reset is the
first thing to do with a second-hand one.

**7" P4 panel.** Its Wi-Fi lives on the ESP32-C6 and reaches the P4 through
esp_wifi_remote, which implements the station API but not SmartConfig, so its
credentials are compiled in instead, from the environment, and land only in the
gitignored `sdkconfig.p4`:

```sh
BOARD=p4 WIFI_SSID=myssid WIFI_PASS=mysecret ./build.sh flash
```

They are seeded into the driver's own NVS on first boot, so changing them later means
rebuilding with the new values.

## Settings page

Open `http://adsb/` or `http://adsb.mianos.com/`. You can change:

- the network name
- screen brightness
- time zone
- your location, and the range to show (5, 10, 25 or 50 nm)
- how aircraft on the ground are shown, the units, the radar sweep and the coastline
- landmarks: small glyphs for the airport, the bridge, the opera house, placed on
  a map and drawn at that spot on the scope (see [Landmarks](#landmarks))
- where the data comes from (see [Data providers](#data-providers))

Changing the network name restarts the monitor. Every other change applies
straight away. The page also lists the aircraft currently in range.

The same settings as JSON:

```sh
curl http://adsb.mianos.com/config
curl -X POST -d '{"radius_nm":50}' http://adsb.mianos.com/config
curl http://adsb.mianos.com/aircraft
curl -o screen.bmp http://adsb.mianos.com/screenshot   # what the display shows now
curl -o glyphs.bin http://adsb.mianos.com/glyphs.bin    # the landmark set
curl -o coast.bin  http://adsb.mianos.com/coast.bin     # the coastline it draws
```

## Coastline

The land outline is OpenStreetMap coastline (© OpenStreetMap contributors, ODbL),
cut to what the screen can show and stored in `main/Coastline.h` as four small
arrays. In all they are 4,566 bytes of flash, and the device only plots pixels
from them — no projection, no clipping, no trigonometry:

| Range | Coast ways | Harbour rings | Points | Bytes |
|---|---|---|---|---|
| 5 nm | 5 | 9 | 420 | 910 |
| 10 nm | 3 | 4 | 782 | 1,599 |
| 25 nm | 22 | 5 | 553 | 1,241 |
| 50 nm | 13 | 5 | 349 | 788 |

The tables are pixels from the scope's centre, so each board has its own: those
above are cut for the 320 px scope of the 4" panel. `main/CoastlineP4.h` is the
same coastline cut for the 600 px scope of the 7" one — the same four ranges, the
same simplification in pixels, twice the radius: 3,310 points in 7,028 bytes.
`main/CoastData.h` picks one at compile time, and `Ui.cpp` asserts that its scope
and radius are the panel's, so a table baked for the other board fails to compile
rather than drawing the coast in the wrong place. `docs/p4/` holds the previews
for the bigger scope.

![The radar at 10 nm with the coastline](docs/screenshot-coast.png)

Sydney Harbour is on the scope because it is fetched from a second source. OSM
does not put every inlet on the coastline: Port Jackson, Middle Harbour, North
Harbour, Broken Bay and Pittwater are `natural=water`/`water=harbour` polygons,
and the coastline runs straight across their mouths in three-point ways. A
coastline-only bake shows the open sea and nothing else — which is what the
radar showed before this. `coastgen.py` now fetches the harbour polygons as well
and draws their outer rings as shore, drops the coastline ways that lie mostly
inside that water (the crude closure ways, which is what keeps a mouth an
opening rather than a bar), and cuts a ring where it takes a segment over 600 m,
since those are the same closure chords.

OSM carries more than one polygon for Port Jackson. The detailed one is
`15522136`; `1252425` is an older "Sydney Harbour" outline traced on council
boundaries, and drawing it too puts straight lines through the city, so it is
skipped by id (`--skip-relation`). Where two polygons cover the same water the
smaller one is dropped automatically.

The land side of the ocean coast is shaded with two lines running parallel to the shore,
2 and 4 pixels inland, the shoreline itself making the third. Each parallel is a
step darker outward so the band thins into the interior instead of ending on a hard
edge, and the whole lot sits well below the shoreline so the coast itself reads as
the brightest line on the map. The shades are deliberately dim — the brightest of
them is only as dark as the old hatched band used to bottom out at — because three
continuous lines beside a bright shore read as clutter unless their own weight is
low. Each parallel is placed by offsetting every coast segment along its landward
normal, so it follows the shore's own bends instead of combing across them.
The parallels thin out where the water is narrow. Three lines need room, and a river
mouth is four pixels across, so a line set six back from one bank is already on the
other and the band doubles into a smear. Every segment therefore measures the first
chart ink along its own landward normal, and a line whose offset would reach past it
is skipped — the measure is minimum-filtered over neighbouring segments so lines
drop out over a stretch of feature rather than stippling, and the innermost line is
never dropped, so every creek keeps its own edge.
Harbour rings are never shaded, at any range: a harbour bay is two to six pixels
wide, so a band running inland from both banks fills the water and the port reads
as land — the whole point of drawing it is to have it read as water.

The shading is on at 5 and 10 nm only. Three parallels six pixels apart are 0.4 km
of land at 5 nm, which is engraving, and 4 km at 50 nm, where it fills the space
between one harbour peninsula and the next and turns the inlet into a smear; at
25 and 50 nm the tables therefore carry a side of `0`, which means draw the shore
and shade nothing. `--shade-ranges` picks which ranges get it.

The four greys were judged on the panel at screen brightness 100.
They are not stored: they are derived while the line is drawn, from the same pixel
walk. Levels run inward out, each leaving any pixel that already carries ink, so a
near line beats a far one and nothing eats the shore; the coast is repainted over
the top to close the gaps. The tables therefore carry only one byte per line
(`kLineLand`) saying which side the land is on. OSM coastline ways carry land on their left, and projecting them to
the scope keeps that, so coast lines are `+1`. Harbour rings carry `0`, as do all
lines at 25 and 50 nm: that means draw the shore and shade nothing.

The data is generated for one location and those four ranges, because each range
is simplified to a pixel of that scale. To move the radar, or to use other
ranges:

```sh
./tools/coastgen.py --lat -33.9200194 --lon 151.1998104 --ranges 5,10,25,50 --tol-px 1,1,1.4,2
./build.sh flash
```

The 7" boards use twice the pixels for the same geometry, so their header is cut
with a wider land band and shading out to 25 nm, which is where their default
range sits:

```sh
./tools/coastgen.py --lat -33.9200194 --lon 151.1998104 --ranges 5,10,25,50 \
    --tol-px 1,1,1.4,2 --scope 600 --radius-px 290 \
    --line-spacing 4 --shade-ranges 5,10,25 --out main/Coastline600.h
```

`--tol-px` takes one value for all ranges or one per range; the coarse ranges
need more, or a harbour two pixels wide turns to smear. `--no-harbours` goes
back to coastline only, and `--skip-relation ID` drops a water polygon by id.

Each run writes the header and a preview PNG per range into `docs/`, so the
result can be looked at before it is flashed. `--line-spacing` sets the gap between
the parallels and `--line-count` how many of them there are — the defaults read as a
faint graded band, a larger spacing spreads it, 0 lines turns the shading off — and
`--land-side right` flips it for a source that stores coast with the land on the other side. If the
location in the settings is not the one the data was cut for, the coastline is
not drawn at all rather than drawn in the wrong place. `--tol-px` trades detail
for size: 0.75 is sharper, 2 is coarser and smaller.

For selling units, where the map has to be made per customer instead of baked at
build time, see [docs/coastline-service.md](docs/coastline-service.md) — the design
for a hosted generator, and why the map should become a 7 KB blob rather than part
of the image. The host it runs on is [docs/setup.md](docs/setup.md).

## Landmarks

The scope can carry a few glyphs pinned to places: the airport, the bridge, the
opera house, a block of towers. They are made in the browser — drop an SVG or PNG
into **Landmarks** on the settings page, drag it to where it belongs, give it a
colour — and saved to the monitor, which draws them at every boot, before Wi-Fi is
up.

![The landmark editor: the same coastline and rings the scope draws, with four glyphs placed](docs/landmarks.png)

The page shows the same coastline the scope is drawing, with the range rings, so a
glyph can be put on the harbour rather than at whatever latitude the file happened
to be authored for. The mask is authored at the size the panel draws — 24, 32, 40
or 48 px — so there is no resampling between the browser and the glass. 48 is the
detailed end; 24 and 32 keep the scope readable, and a glyph smaller than its
drawing can carry loses its inside lines first. Two landmarks a kilometre apart — the bridge and the opera
house — overlap at 25 nm and separate as the range comes down, which is what the
preview shows too. The masks are packed in the browser and the monitor validates
the whole set before using any of it; a torn write costs the new set and not the
old one.

Up to 24 glyphs, 8 KB in all (sixteen at 32 px, seven at 48), stored in the same
`assets` partition as the coastline. The format, the partition layout and why it is flash rather than a
fetch are in [docs/landmarks.md](docs/landmarks.md).

## Data providers

The **Provider** menu picks an entry from the **Providers (JSON)** table on the
settings page. You can edit the table there: change a URL, add an entry, or add an
API key. The default table:

```json
{
 "adsb.fi":  {"url": "https://opendata.adsb.fi/api/v2/lat/{lat}/lon/{lon}/dist/{nm}", "poll_s": 5},
 "adsb.lol": {"url": "https://api.adsb.lol/v2/point/{lat}/{lon}/{nm}", "poll_s": 180},
 "local":    {"url": "http://readsb.local/data/aircraft.json", "poll_s": 1}
}
```

- `url`: `{lat}`, `{lon}` and `{nm}` are replaced with your location and radius.
  The response can list aircraft under `ac` or `aircraft`, as readsb-style services do.
- `poll_s`: seconds between requests, 1 to 3600 (default 5).
- `headers`: optional extra request headers, for example `{"api-auth": "your key"}`.

Notes:

- adsb.lol allows 500 requests a day without a key, which is why its entry polls
  every 3 minutes.
- For your own receiver, point `local` at its readsb `aircraft.json`, for example
  `http://192.168.1.50/data/aircraft.json`. Aircraft outside your radius are dropped.
- HTTPS certificates are checked against the built-in CA bundle.
- Requests ask for `Accept-Encoding: gzip` and inflate the answer on the board
  (ROM `tinfl`, so no flash cost). The aircraft JSON is the same twenty-odd keys
  over and over, so it compresses to about a quarter: at 25 nm that is 6.4 KB off
  the network per poll instead of 23 KB, roughly 4.4 MB an hour rather than 17.
  A provider that ignores the header, or answers with a body that is not exactly
  one gzip member, just gets parsed uncompressed. `/healthz` reports `wire_bytes`
  and `json_bytes` for the last poll so the difference is visible without a
  packet capture.
- Saving is refused if the JSON is invalid, an entry has no `url`, or the chosen
  provider isn't in the table.
- Headers, including API keys, are stored on the board and shown to anyone on your
  network who opens the settings page or `/config`.

To switch from the command line:

```sh
curl -X POST -d '{"provider":"local"}' http://adsb.mianos.com/config
```

## Building

ESP-IDF v6.1.1. `./build.sh` builds the firmware for the 4" board, `./build.sh flash`
builds and flashes it over USB, and `./build.sh monitor` also shows the log.
`BOARD=ws7b ./build.sh` builds it for the Waveshare ESP32-S3 Touch 7B and
`BOARD=p4 ./build.sh` for the ESP32-P4 one; each keeps its own build directory and
sdkconfig, so switching does not need a `set-target`. On macOS the port is the first `/dev/cu.usbmodem*`; set `PORT` to
use another (the 7" board enumerates as `/dev/ttyACM*`, a CH343 bridge).

On the `esp-builder` container the panel's node has to be attached from the host,
because the container's `/dev` is its own tmpfs and a device plugged in afterwards
never gets one:

```sh
incus config device add esp-builder tty-acm1 unix-char path=/dev/ttyACM1 major=166 minor=1
```

The major/minor are the second CH343's, `cat /sys/class/tty/ttyACM1/dev` says which.

On the S3 7" board the USB-Serial/JTAG link drops out part-way through a large
write, so `idf.py flash` stops in the app image ("Serial data stream stopped"). Write
the app in 32 KB chunks instead, which each verify on their own:

```sh
cd build-ws7b && split -b 32768 adsb-monitor.bin chunks/p
off=0x20000; for f in chunks/p*; do
  python -m esptool -p /dev/ttyACM0 -b 115200 --chip esp32s3 \
    write-flash $off $f && off=$((off + 32768)); done
```

then power-cycle: esptool's reset leaves this chip in download mode.

After the first USB flash, updates can go over Wi-Fi:

```sh
curl --data-binary @build/adsb-monitor.bin http://adsb.mianos.com/firmware
```

If a new firmware doesn't get onto Wi-Fi within 2 minutes, the board goes back to
the previous firmware.

Other endpoints: `GET /healthz`, `GET /log` (`?prev` for the previous boot), `POST /reboot`.

### Checking a build

`/healthz` is the first stop: `reset_reason` and `partition` say what the board is
running, `lvgl_slowest_ms` is the longest LVGL pass since the last call (a radar
redraw after a poll is usually the slowest), and `heap_free` beside `psram_free`
says whether the big allocations really landed in PSRAM. `/screenshot` returns the
frame as a 24-bit BMP, which is how the layout is judged without standing at the
panel.

On the 7" board the boot log should say, in this order:

- `display: RGB565 1024x600 up, GT911 touch ok` on the S3 board, or
  `display: EK79007 1024x600 up, GT911 touch ok` on the P4 one. `touch missing`, or `no GT911 at
  0x5d` followed by a failure, is the I2C bus or the address strap, not the panel —
  the radar still runs without touch.
- the ESP-Hosted lines for the C6, then `WiFi Connected to AP`. The C6 runs its own
  slave image, which has to match `esp_hosted`; an RPC version mismatch shows there
  and no amount of credentials will fix it.
- `feed: N aircraft, ... bytes on the wire ...` once a poll succeeds.

The display and the UI come up before Wi-Fi does, so a board that draws the radar
and then reboots for ever is failing at `esp_wifi_init` — the C6 link, not the
panel. The radar staying up with "Connecting to Wi-Fi..." means the opposite: the
link works and the credentials did not arrive.

The S3 board's panel also needs the I/O expander: EXIO6 is LCD_VDD_EN, and with it
low the glass stays black however good the RGB signal is. `tools/paneltest` is a
standalone firmware that drives only the expander and the panel, cycling solid
colours — if that works and the radar does not, the fault is above the panel driver.

Four things about this board cost a long evening, all of them silent failures:

- **The clock settings come as a set.** 120 MHz PSRAM only applies with 120 MHz
  flash, `SPI_FLASH_HPM_ENA` and a DC-aware bootloader; without them Kconfig falls
  back to 40 MHz PSRAM without a word, which reads as heavy tearing.
- **Code must run from PSRAM** (`CONFIG_SPIRAM_XIP_FROM_PSRAM`). With it off the RGB
  driver's bounce-buffer refill cannot keep up at 30.85 MHz and the panel goes
  black, even though LVGL renders fine and `/screenshot` shows the radar.
- **Editing a defaults file changes nothing on an existing sdkconfig.** Delete
  `sdkconfig.ws7b` before rebuilding, or the old values stay.
- **Changing the flash clocking changes the bootloader.** Writing only the app in
  chunks leaves the old loader in place and the ROM reports "Invalid image block".
  After any clocking change, write `build-ws7b/bootloader/bootloader.bin` at 0x0 and
  the partition table at 0x8000 as well.

Three things are only right if the panel agrees with Waveshare's BSP, and each has
a one-line fix if it does not: the touch axes (tap **+** at the bottom right and
watch the range step in — otherwise the mirror flags in `Display.cpp`), the
backlight scale (80% in the settings should look like 80%, otherwise drop
`output_invert`), and the colours (an inverted image wants
`esp_lcd_panel_invert_color`, which the 4" panel needs and the BSP does not call).

## Hardware notes

A board is picked at build time (Kconfig `ADS-B monitor -> Board`, defaulting to
the chip's own board). The pins come from Freenove's TFT_eSPI setup file and
sample sketches
([Freenove_ESP32_S3_Display](https://github.com/Freenove/Freenove_ESP32_S3_Display))
and from Waveshare's BSP
([waveshare/esp32_p4_wifi6_touch_lcd_7b](https://github.com/waveshareteam/ESP32-P4-WIFI6-Touch-LCD-7B)):

| Part | 4" (ESP32-S3) | 7" (ESP32-P4) |
|---|---|---|
| LCD | ST7796, SPI 80 MHz: MOSI 11, SCLK 12, CS 10, DC 46, backlight 45, no reset | EK79007, MIPI-DSI 2 lanes at 1 Gb/s: backlight 32 (PWM, active low), reset 33, PHY on LDO 3 at 2.5 V |
| Touch | FT6336U, I2C: SDA 16, SCL 15, RST 18, INT 17 (not used) | GT911, I2C: SDA 7, SCL 8, no reset or interrupt (polled) |
| Screen | 320x480 panel, 480x320 UI | 1024x600 panel, 1024x600 UI |
| BOOT key | 0, hold 3 s for Wi-Fi reset | none available, so Wi-Fi is reset from the page |

The ESP32-S3 7" board is an ESP32-S3-WROOM-1-N16R8 with the same 16 MB of flash and
8 MB of octal PSRAM. Its panel is 1024x600 RGB565 over sixteen data lines plus DE and
the syncs (PCLK 30.85 MHz), a GT911 on I2C 8/9, and its backlight, touch reset, panel
reset and VCOM rail are bits on an I2C expander at 0x24 (EXIO1 touch reset, EXIO2
DISP, EXIO3 panel reset, EXIO6 LCD_VDD_EN). Nothing is drawn until EXIO6 is driven,
which looks exactly like a dead panel. GPIO0 is one of the green data lines, so the
BOOT key cannot be used while the panel is connected.

The 4" chip is an ESP32-S3R8, with 8 MB of octal PSRAM and 16 MB of flash. The 7"
board is an ESP32-P4NRW32 with 32 MB of PSRAM and 32 MB of flash, whose Wi-Fi is an
ESP32-C6 on the same PCB reached over SDIO (ESP-Hosted), so the firmware uses
`esp_wifi_remote` and the C6 keeps its own slave image. The partition table is the
same on both: two 6 MB OTA slots from 0x20000, which fits inside the 16 MB part.

The C6's image is not in Waveshare's repository and has to match the host's
`esp_hosted`; if it does not, the board reboots at `esp_wifi_init` and nothing on the
P4 side fixes it. Waveshare's FAQ says how to reflash it — hold `C6_IO9` low at
power-on to put the C6 in download mode and use its own UART — and
[esphome/esp-hosted-firmware](https://github.com/esphome/esp-hosted-firmware) carries
slave images keyed to host versions.

The shared infrastructure comes from [mianesp](https://github.com/mianos/mianesp):
Wi-Fi provisioning, the web server, settings and NVS. Two of its parts aren't used:

- mianesp's `button` component has the same name as the one Espressif's
  `esp_lvgl_port` looks for, so this project drives LVGL directly.
- mianesp's `HttpClient` doesn't check HTTPS certificates, so the HTTPS fetch is
  done in `Feed.cpp`.
