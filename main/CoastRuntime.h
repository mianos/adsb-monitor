#pragma once

// The coastline the scope draws, which is either the map compiled into the image
// (main/Coastline600.h) or one fetched for the configured location and kept in
// the `assets` partition.
//
// The tables are the same bytes either way — tools/coastgen.py --format bin writes
// exactly the arrays the header declares — so the draw code reads through pointers
// rather than caring where they came from.

#include <cstddef>
#include <cstdint>

namespace coast {

extern const int16_t* lineX;
extern const int16_t* lineY;
extern const int8_t* lineLand;
extern const uint16_t* lineDelta;  // lines + 1 entries
extern const int8_t* delta;
extern const uint16_t* scaleStart;  // kScales + 1 entries
extern int lines;
extern int lineSpacing;
extern int lineCount;
extern double homeLat;
extern double homeLon;

// Back to the compiled-in map. Also the state before anything is loaded.
void useCompiled();

// Take a blob as the map in use: magic, format, scope, radius, ranges and CRC32
// are all checked first, and on any failure the previous map stays. Copies into
// PSRAM, so the caller's buffer can go away.
bool adopt(const uint8_t* blob, size_t len);

// The assets partition: two slots, highest sequence wins, a bad CRC is skipped.
bool restore();
bool persist(const uint8_t* blob, size_t len);

bool fromFlash();
bool matches(double lat, double lon);  // the map in use is cut for this location

// Fetch the map for a location from the map service and adopt it. Blocking; the
// caller owns the task. Returns false and leaves the map alone on any failure.
bool fetch(double lat, double lon, size_t* bytes);

const char* source();  // "compiled", "flash" or "fetched"

// The blob in use, or the compiled map written as one, for the settings page to
// draw under the landmark editor. PSRAM, owned by this module.
bool blob(const uint8_t** out, size_t* len);

}  // namespace coast
