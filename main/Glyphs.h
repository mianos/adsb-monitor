#pragma once

#include <cstddef>
#include <cstdint>

#include "Board.h"

// Landmarks drawn on the scope: a handful of small masks uploaded from the web
// page, each pinned to a latitude and longitude. They are decoration, but they
// are stored in flash and drawn before Wi-Fi comes up, so the scope looks the
// same on the first frame of every boot.
//
// The set is one blob, the format is in docs/landmarks.md and the page packs it:
//
//   24-byte header  magic "GLY1", format, length, CRC32, count
//   32-byte records latitude, longitude, colour, width, height, data offset, name
//   masks           4 bits per pixel, two pixels per byte, high nibble first
//
// Everything is validated before a pointer is published: a blob that fails is
// rejected whole and the set in use is left alone.
namespace glyphs {

// What "32 px" means on this board's scope: the page authors at that size and
// the panel draws it untouched, so nothing is resampled on the way to the glass.
constexpr int kPx = board::kHeight * 32 / 600;
// A glyph may be authored up to 48 px (on a 600 px scope) for more detail; the
// 4" panel scales that by its own kPx, since it has a third of the pixels.
constexpr int kMaxPx = kPx * 48 / 32;

constexpr int kMax = 24;

struct Glyph {
  double lat = 0, lon = 0;
  uint16_t rgb565 = 0;
  int w = 0, h = 0;        // as drawn on this scope, after scaling
  const uint8_t* alpha = nullptr;  // w*h, 8-bit, owned by this module
  char name[17] = {};
};

int count();
const Glyph* at(int i);

// The blob the set in use came from, for the page to read back; null when no
// set has been adopted or restored.
const uint8_t* blob();
size_t blobLen();
bool stored();  // false when the set is only in RAM (a failed flash write)

// Load the stored set. Called once at boot, before the first frame.
bool restore();
// Validate a blob and make it the set in use. Copies, so the caller keeps its
// buffer.
bool adopt(const uint8_t* blob, size_t len);
// Write the blob to the older of the two slots and read it back.
bool persist(const uint8_t* blob, size_t len);
void clear();

// Bumped whenever the set changes, so the UI task knows to redraw.
uint32_t generation();

}  // namespace glyphs
