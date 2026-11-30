#pragma once

#include "Board.h"
#include "lvgl.h"

// The aircraft table, declared per panel instead of positioned in the drawing
// code. A column is a share of the row's width rather than a pixel count, so
// taking one out rescales the rest instead of leaving a hole, and one draw loop
// serves the 4" panel (three fields) and the two 7" ones (six).
//
// To downsize a screen, delete a line from its table: the header, the row
// height and the list's body height all follow kColumns, and nothing in Ui.cpp
// names a field or a width.
namespace layout {

enum class Field { Callsign, Type, Altitude, Speed, Track, Distance };

struct Column {
  Field field;
  int share;           // relative width, scaled to whatever the panel gives
  bool right;          // numbers align on their last digit
  const char* header;  // the cell's text; the units are added at draw time
};

#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B || CONFIG_ADSB_BOARD_WAVESHARE_P4_7B

// 7" 1024x600: 416 px of panel beside the scope. Everything the feed knows
// about an aircraft now fits in the row, so type, speed and track come out of
// the detail page and into the list.
inline constexpr Column kColumns[] = {
    {Field::Callsign, 32, false, "FLIGHT"},
    {Field::Type, 13, false, "TYPE"},
    {Field::Altitude, 16, true, "ALT"},
    {Field::Speed, 13, true, "GS"},
    {Field::Track, 10, true, "TRK"},
    {Field::Distance, 16, true, "DIST"},
};
// A header earns its 18 px at this width: it says which unit each number is in,
// and that is the main thing the panel's settings change.
constexpr bool kHeader = true;
constexpr int kRowH = 26;
constexpr int kHeaderH = 18;

#else

// 4" 480x320: 160 px of panel. Three fields, and no header, which would cost a
// row and a half of a list that only has room for twelve.
inline constexpr Column kColumns[] = {
    {Field::Callsign, 46, false, "FLIGHT"},
    {Field::Altitude, 31, true, "ALT"},
    {Field::Distance, 23, true, "DIST"},
};
constexpr bool kHeader = false;
constexpr int kRowH = 24;
constexpr int kHeaderH = 0;

#endif

constexpr int kColumnCount = sizeof kColumns / sizeof kColumns[0];

// Sum of the shares, for turning one column's share into pixels.
constexpr int kShares = [] {
  int total = 0;
  for (const Column& c : kColumns) total += c.share;
  return total;
}();

// Left edge of column i in a row `w` pixels wide. The rounding is done from the
// running share rather than per column, so the columns tile exactly and the last
// one ends on the row's edge.
inline int columnX(int i, int w) {
  int before = 0;
  for (int k = 0; k < i; ++k) before += kColumns[k].share;
  return (w * before + kShares / 2) / kShares;
}

inline int columnW(int i, int w) { return columnX(i + 1, w) - columnX(i, w); }

}  // namespace layout
