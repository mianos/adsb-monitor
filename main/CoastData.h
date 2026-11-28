#pragma once

// The coastline tables are pixels from the scope's centre, simplified to one
// pixel of the scope they were baked for, so the boards get one each: 320 px
// (150 px radius) for the 4" panel, 600 px (290 px radius) for both 7" ones.
// Ui.cpp static_asserts that the one it drew is the one it was baked at.
#if CONFIG_ADSB_BOARD_FREENOVE_S3
#include "Coastline.h"
#else
#include "Coastline600.h"
#endif
