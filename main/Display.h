#pragma once
#include <cstdint>

#include "lvgl.h"

// ST7796 panel, FT6336U touch and the LVGL glue (tick, flush, pointer input, and
// the task that runs lv_timer_handler). Other tasks must hold lock() while they
// touch LVGL objects.
namespace display {

void init();
void setBrightness(int percent);  // 1-100
// Cuts the panel's power before a restart. On the 7" board GPIO0 is both a green
// data line and the ROM's boot strap: resetting with the glass powered lands the
// chip in the download loader, where it sits until the power is pulled. Off
// first, the line floats, the strap reads high, and the app boots as it does
// from a cold start.
void prepareReboot();
bool lock(uint32_t timeoutMs = UINT32_MAX);
void unlock();
// Longest single LVGL pass (timers, layout, rendering and flushing) since the
// last call; a radar redraw after a poll is usually the slowest.
uint32_t takeSlowestMs();
// Renders the active screen into buf (RGB565, screen-sized) on the LVGL task,
// whose stack is deep enough for software rendering. Don't hold lock().
bool snapshot(lv_draw_buf_t* buf);

class Guard {
 public:
  Guard() { lock(); }
  ~Guard() { unlock(); }
  Guard(const Guard&) = delete;
  Guard& operator=(const Guard&) = delete;
};

}  // namespace display
