#pragma once
#include "driver/gpio.h"

// Two boards, picked by Kconfig (ADS-B monitor -> Board) so the same UI code
// runs on both: the original 4" ESP32-S3 panel and the 7" ESP32-P4 one.
#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B

// Waveshare ESP32-P4-WIFI6-Touch-LCD-7B: 1024x600 IPS on MIPI-DSI (EK79007),
// GT911 touch on the shared I2C bus, Wi-Fi on an ESP32-C6 over SDIO. Pins from
// the board's own BSP (waveshare/esp32_p4_wifi6_touch_lcd_7b 3.0.1).
namespace board {

constexpr gpio_num_t kLcdBacklight = GPIO_NUM_32;
constexpr gpio_num_t kLcdRst = GPIO_NUM_33;

constexpr gpio_num_t kTouchSda = GPIO_NUM_7;
constexpr gpio_num_t kTouchScl = GPIO_NUM_8;
// Both are wired to nothing on this board: the controller is reset with the
// panel and polled, so it needs no interrupt.
constexpr gpio_num_t kTouchRst = GPIO_NUM_NC;
constexpr gpio_num_t kTouchInt = GPIO_NUM_NC;

// The BSP declares no buttons, and the BOOT key's GPIO is not in it either, so
// Wi-Fi is reset from the page (POST /reset) rather than by holding a key.
constexpr gpio_num_t kBootKey = GPIO_NUM_NC;
constexpr bool kHasBootKey = false;

// The panel is natively landscape, so the UI's axes are the panel's.
constexpr int kPanelW = 1024;
constexpr int kPanelH = 600;
constexpr int kWidth = 1024;
constexpr int kHeight = 600;

}  // namespace board

#else

// Freenove FNK0104S (ESP32-S3R8, 4.0" ST7796 IPS + FT6336U). Pins from Freenove's
// TFT_eSPI setup FNK0104S_4.0_320x480_ST7796.h and its Tutorial_With_Touch sketches.
namespace board {

constexpr gpio_num_t kLcdMosi = GPIO_NUM_11;
constexpr gpio_num_t kLcdSclk = GPIO_NUM_12;
constexpr gpio_num_t kLcdCs = GPIO_NUM_10;
constexpr gpio_num_t kLcdDc = GPIO_NUM_46;
constexpr gpio_num_t kLcdBacklight = GPIO_NUM_45;
constexpr int kLcdSpiHz = 80 * 1000 * 1000;

constexpr gpio_num_t kTouchSda = GPIO_NUM_16;
constexpr gpio_num_t kTouchScl = GPIO_NUM_15;
constexpr gpio_num_t kTouchRst = GPIO_NUM_18;
constexpr gpio_num_t kTouchInt = GPIO_NUM_17;

constexpr gpio_num_t kBootKey = GPIO_NUM_0;
constexpr bool kHasBootKey = true;

// Panel is 320x480 portrait; the UI runs landscape.
constexpr int kPanelW = 320;
constexpr int kPanelH = 480;
constexpr int kWidth = 480;
constexpr int kHeight = 320;

}  // namespace board

#endif
