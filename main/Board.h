#pragma once
#include <cstdint>

#include "driver/gpio.h"

// Boards, picked by Kconfig (ADS-B monitor -> Board) so the same UI code runs on
// all of them: the 4" ESP32-S3 panel with its SPI LCD, and the two 7" 1024x600
// panels Waveshare makes, one on an ESP32-S3 (RGB565) and one on an ESP32-P4
// (MIPI-DSI).
#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B

// Waveshare ESP32-S3-Touch-LCD-7B: 1024x600 RGB565 parallel panel, GT911 touch,
// and a CH422G-style I/O expander at 0x24 that owns the backlight and both
// resets. Pins from the board's own rgb_lcd_port.h and io_extension.h.
namespace board {

constexpr int kWidth = 1024;
constexpr int kHeight = 600;

constexpr gpio_num_t kLcdPclk = GPIO_NUM_7;
constexpr gpio_num_t kLcdDe = GPIO_NUM_5;
constexpr gpio_num_t kLcdHsync = GPIO_NUM_46;
constexpr gpio_num_t kLcdVsync = GPIO_NUM_3;
// Sixteen data lines, low bit first: B3-B7, G2-G7, R3-R7.
inline constexpr gpio_num_t kLcdData[16] = {
    GPIO_NUM_14, GPIO_NUM_38, GPIO_NUM_18, GPIO_NUM_17, GPIO_NUM_10,
    GPIO_NUM_39, GPIO_NUM_0,  GPIO_NUM_45, GPIO_NUM_48, GPIO_NUM_47, GPIO_NUM_21,
    GPIO_NUM_1,  GPIO_NUM_2,  GPIO_NUM_42, GPIO_NUM_41, GPIO_NUM_40,
};
constexpr int kLcdPclkHz = 30 * 1000 * 1000 + 850 * 1000;

constexpr gpio_num_t kTouchSda = GPIO_NUM_8;
constexpr gpio_num_t kTouchScl = GPIO_NUM_9;
constexpr gpio_num_t kTouchInt = GPIO_NUM_4;
constexpr gpio_num_t kTouchRst = GPIO_NUM_NC;  // pulsed through the expander

constexpr uint8_t kExpanderAddr = 0x24;
constexpr int kExpanderTouchRst = 1;
constexpr int kExpanderBacklight = 2;  // DISP
constexpr int kExpanderPanelRst = 3;
// LCD_VDD_EN: the panel's VCOM rail. Nothing is drawn until this is driven,
// whatever the RGB signals are doing.
constexpr int kExpanderLcdVdd = 6;

// GPIO0 is a red data line on this board, so there is no BOOT key to hold.
constexpr gpio_num_t kBootKey = GPIO_NUM_NC;
constexpr bool kHasBootKey = false;
// ESP-Touch is marginal here (the RGB panel saturates the radio during the
// handover), so this board also offers the SoftAP portal.
constexpr bool kWifiPortal = true;

}  // namespace board

#elif CONFIG_ADSB_BOARD_WAVESHARE_P4_7B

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
constexpr bool kWifiPortal = false;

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
constexpr bool kWifiPortal = false;

// Panel is 320x480 portrait; the UI runs landscape.
constexpr int kPanelW = 320;
constexpr int kPanelH = 480;
constexpr int kWidth = 480;
constexpr int kHeight = 320;

}  // namespace board

#endif
