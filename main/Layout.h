#pragma once

#include <array>
#include <cstddef>
#include <string_view>

#include "Board.h"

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
  int share;                // relative width, scaled to whatever the panel gives
  bool right;               // numbers align on their last digit
  std::string_view header;  // the cell's text; the units are added at draw time
};

#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B || CONFIG_ADSB_BOARD_WAVESHARE_P4_7B

// 7" 1024x600: 416 px of panel beside the scope. Everything the feed knows
// about an aircraft now fits in the row, so type, speed and track come out of
// the detail page and into the list.
inline constexpr std::array kColumns{
    Column{Field::Callsign, 32, false, "FLIGHT"},
    Column{Field::Type, 13, false, "TYPE"},
    Column{Field::Altitude, 16, true, "ALT"},
    Column{Field::Speed, 13, true, "GS"},
    Column{Field::Track, 10, true, "TRK"},
    Column{Field::Distance, 16, true, "DIST"},
};
// A header earns its 18 px at this width: it says which unit each number is in,
// and that is the main thing the panel's settings change.
constexpr bool kHeader = true;
constexpr int kRowH = 26;
constexpr int kHeaderH = 18;

#else

// 4" 480x320: 160 px of panel. Three fields, and no header, which would cost a
// row and a half of a list that only has room for twelve.
inline constexpr std::array kColumns{
    Column{Field::Callsign, 46, false, "FLIGHT"},
    Column{Field::Altitude, 31, true, "ALT"},
    Column{Field::Distance, 23, true, "DIST"},
};
constexpr bool kHeader = false;
constexpr int kRowH = 24;
constexpr int kHeaderH = 0;

#endif

constexpr std::size_t kColumnCount = kColumns.size();

static_assert(kColumnCount > 0, "the table needs at least one column");
static_assert([] {
  for (const Column& c : kColumns) {
    if (c.share <= 0 || c.header.empty()) return false;
  }
  return true;
}(), "every column needs a positive share and a header");

// Prefix sums of the shares, so a column's left edge is one lookup and the
// columns tile exactly: the last one ends on the row's edge at any width.
constexpr std::array<int, kColumnCount + 1> columnEdges() {
  std::array<int, kColumnCount + 1> edges{};
  for (std::size_t i = 0; i < kColumnCount; ++i) edges[i + 1] = edges[i] + kColumns[i].share;
  return edges;
}
inline constexpr auto kEdges = columnEdges();
constexpr int kShares = kEdges.back();

// Left edge of column i in a row `w` pixels wide, rounded from the running
// share so the columns tile without gaps.
constexpr int columnX(std::size_t i, int w) { return (w * kEdges[i] + kShares / 2) / kShares; }
constexpr int columnW(std::size_t i, int w) { return columnX(i + 1, w) - columnX(i, w); }

}  // namespace layout
