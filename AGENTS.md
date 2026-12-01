# Notes for whoever works on this next

Rules that already cost us a bug here, or would have. They are about the code,
not about the product: `docs/setup.md` covers the hardware and how to flash,
`docs/coastline-service.md` covers the hosted map service.

## Strings and buffers

**Prefer `std::string`.** A fixed buffer is a size that has to stay correct in
two places for ever, and the second place always rots.

**Never `snprintf` a number.** Use `std::to_chars` into a `std::array`, and build
the string from the returned end pointer:

```cpp
std::array<char, 24> buf{};
const auto [end, ec] = std::to_chars(buf.data(), buf.data() + buf.size(), v);
return ec == std::errc() ? std::string(buf.data(), end) : std::string();
```

`Ui.cpp` has `number`, `padded` and `fixed` for this. `to_chars` cannot overrun,
reports failure instead of truncating silently, and needs no format string to
get wrong.

**When `snprintf` is unavoidable**, pass `sizeof` of the very array it writes
into (never a separate constant), and check the return: `n >= sizeof` means the
output was cut. `%.0f` of a float can be wider than expected, and `%s` of a
string that is not NUL-terminated reads past its end.

**Give LVGL text that outlives the frame.** A draw task keeps `dsc.text` until
the layer is flushed, so a stack buffer or a temporary `std::string` is read
back after it is gone — the header painted one-pixel slivers this way.
Formatting for a row belongs in the `Row`, for a header in `s_headerText`.

**The same goes for an image.** `lv_draw_image` copies the `lv_draw_image_dsc_t`
but keeps the `src` pointer, and a variable image is that `lv_image_dsc_t`, read
when the layer is flushed. A local one decoded to nothing at all: the glyphs
were invisible until the descriptor moved to a static array (`Ui.cpp`,
`drawGlyphs`). If the pixels can change, the buffer they point at has to outlive
the frame too — `Glyphs` keeps the previous set for one generation for exactly
that reason.

## Data from anywhere else

**Treat every byte from HTTP, flash, NVS or the feed as hostile.** Check
magic, format, length, CRC and range before believing any of it, in that order,
and only then start writing globals — `CoastRuntime::adopt()` is the pattern:
it validates everything into locals and publishes in one step.

**Never let a non-finite float reach an integer conversion.** `lround(NaN)` is
undefined behaviour and shows up as a wild number, not a crash, which is worse.
Test `std::isfinite` first and render nothing: a gap says "not reported", a
number says a fact.

**Index against `std::size`,** not against a hand-written count, and do not do
pointer arithmetic on a fetched buffer without a bounds check against the
length that came with it.

**Validate JSON numbers before narrowing** (`float` → `int`, `long` → `u16`).
Compare against the type's limits; a squawk of 1e9 is a parser bug, not a
squawk.

## Idiomatic C++

- `std::array` and `std::string_view` over C arrays and `const char*` tables;
  `std::size(x)` over `sizeof x / sizeof x[0]`.
- `switch` over an `enum class` covers every enumerator, with no silent
  `default:` fallback — `-Wswitch` then makes a new enumerator a compile error.
  Close with `std::unreachable()` where a return is needed.
- Validate at construction time: `static_assert` a table is non-empty and its
  shares positive rather than dividing by a sum that could be zero.
- `std::lock_guard` for the settings mutex; UI state changes happen on the UI
  task, other tasks post and let `tick()` apply them.
- `heap_caps_malloc` is the one place raw allocation is right (PSRAM), and it
  is checked for null every time.
- Comments explain why, not what. If a line needs a "what" comment, rename
  something instead.

## Screens

**Per-board differences live in `Board.h` and `Layout.h`, not in `#ifdef`s
scattered through the drawing code.** The aircraft table is declared there as
`std::array<Column>`: widths are shares, so deleting a column downsizes the
table and rescales the rest. Adding a 5" board should mean a new table, not a
new draw path.

**Build both boards before pushing.** `BOARD=ws7b ./build.sh` and
`BOARD=s3 ./build.sh`; they share every file in `main/`.

## Working style

- One decisive change with a measurement beats five guesses. When the panel is
  the only way to see the result, measure the screenshot (`/screenshot` returns
  a BMP): column edges, ink counts, frame times from `/metrics`.
- Say which numbers were measured and which were estimated.
- A reset can leave this board in the ROM loader; that is a hardware fact of
  the 7B, not a firmware bug. See `docs/setup.md`.
