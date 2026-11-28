#pragma once

// The coastline tables are pixels from the scope's centre, simplified to one
// pixel of the scope they were baked for, so each board gets its own: 320 px
// (150 px radius) for the 4" panel, 600 px (290 px radius) for the 7" one.
// Ui.cpp static_asserts that the one it drew is the one it was baked at.
#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
#include "CoastlineP4.h"
#else
#include "Coastline.h"
#endif
