#pragma once

// mianesp's wifimanager names this header WifiManager.h and then includes it as
// wifimanager.h, which resolves on macOS's case-insensitive filesystem and not on
// the Linux build host. The root CMakeLists puts this directory on that
// component's include path so both spellings work; our own code uses the real name.
#include "WifiManager.h"
