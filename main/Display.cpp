#include "Display.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>

#include "Board.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B
#include "esp_lcd_panel_rgb.h"
#include "esp_lcd_touch_gt911.h"
#elif CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
#include "esp_lcd_ek79007.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_ldo_regulator.h"
#else
#include "driver/spi_master.h"
#include "esp_lcd_st7796.h"
#include "esp_lcd_touch_ft5x06.h"
#endif

namespace display {
namespace {

constexpr char TAG[] = "display";
constexpr int kBufLines = 40;
constexpr ledc_channel_t kBlChannel = LEDC_CHANNEL_0;

esp_lcd_panel_handle_t s_panel = nullptr;
esp_lcd_touch_handle_t s_touch = nullptr;
lv_display_t* s_disp = nullptr;
SemaphoreHandle_t s_mutex = nullptr;
std::atomic<uint32_t> s_slowestUs{0};

#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B
// The 7" S3 board's backlight, touch reset and panel reset are bits on an I2C
// expander, so the bus exists before the panel does and is shared with the GT911.
i2c_master_bus_handle_t s_i2c = nullptr;
i2c_master_dev_handle_t s_expander = nullptr;
uint8_t s_expanderOut = 0;

void expanderWrite(uint8_t reg, uint8_t value) {
  const uint8_t buf[2] = {reg, value};
  ESP_ERROR_CHECK(i2c_master_transmit(s_expander, buf, sizeof buf, 100));
}

void expanderBit(int bit, bool on) {
  if (on) {
    s_expanderOut |= static_cast<uint8_t>(1u << bit);
  } else {
    s_expanderOut &= static_cast<uint8_t>(~(1u << bit));
  }
  expanderWrite(0x03, s_expanderOut);
}

// The RGB panel's completion callback has to live in IRAM.
IRAM_ATTR bool onColorDone(esp_lcd_panel_handle_t, const esp_lcd_rgb_panel_event_data_t*, void* ctx) {
  lv_display_flush_ready(static_cast<lv_display_t*>(ctx));
  return false;
}
#elif CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
// The DPI panel's "transfer done" fires from inside esp_lcd_panel_draw_bitmap,
// once the pixels are in the frame buffer.
bool onColorDone(esp_lcd_panel_handle_t, esp_lcd_dpi_panel_event_data_t*, void* ctx) {
  lv_display_flush_ready(static_cast<lv_display_t*>(ctx));
  return false;
}
#else
bool onColorDone(esp_lcd_panel_io_handle_t, esp_lcd_panel_io_event_data_t*, void* ctx) {
  lv_display_flush_ready(static_cast<lv_display_t*>(ctx));
  return false;
}
#endif

void flush(lv_display_t* disp, const lv_area_t* area, uint8_t* px) {
#if CONFIG_ADSB_BOARD_FREENOVE_S3
  // LVGL renders little-endian RGB565; the panel takes it big-endian over SPI.
  lv_draw_sw_rgb565_swap(px, lv_area_get_size(area));
#endif
  esp_lcd_panel_draw_bitmap(s_panel, area->x1, area->y1, area->x2 + 1, area->y2 + 1, px);
}

struct Touch {
  int16_t x, y;
  bool pressed;
};
QueueHandle_t s_touches = nullptr;
constexpr uint32_t kTouchPollMs = 10;

// The controller is polled on its own task, so a tap that starts and ends inside
// one long render pass still reaches LVGL as a press followed by a release.
void touchTask(void*) {
  Touch last = {0, 0, false};
  while (true) {
    esp_lcd_touch_point_data_t pt[1];
    uint8_t count = 0;
    Touch t = last;
    t.pressed = esp_lcd_touch_read_data(s_touch) == ESP_OK &&
                esp_lcd_touch_get_data(s_touch, pt, &count, 1) == ESP_OK && count > 0;
    if (t.pressed) {
#if CONFIG_ADSB_BOARD_FREENOVE_S3
      // FT6336U reports in the panel's portrait frame; Freenove's landscape sketches
      // map it as x = raw y, y = 320 - raw x.
      t.x = pt[0].y;
      t.y = board::kPanelW - 1 - pt[0].x;
#else
      // Both 7" boards put the GT911 the same way up as the panel, so the driver's
      // coordinates are already the UI's.
      t.x = pt[0].x;
      t.y = pt[0].y;
#endif
    }
    if (t.pressed != last.pressed || (t.pressed && (t.x != last.x || t.y != last.y))) {
      if (xQueueSend(s_touches, &t, 0) != pdTRUE) {
        Touch dropped;  // the oldest; losing the newest could leave a release unseen
        xQueueReceive(s_touches, &dropped, 0);
        xQueueSend(s_touches, &t, 0);
      }
      last = t;
    }
    vTaskDelay(pdMS_TO_TICKS(kTouchPollMs));
  }
}

void readTouch(lv_indev_t*, lv_indev_data_t* data) {
  static Touch last = {0, 0, false};
  xQueueReceive(s_touches, &last, 0);
  data->point.x = last.x;
  data->point.y = last.y;
  data->state = last.pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
  data->continue_reading = uxQueueMessagesWaiting(s_touches) > 0;
}

uint32_t tickMs() { return esp_timer_get_time() / 1000; }

// LVGL's two partial-render strips, in internal DMA RAM because the panel reads
// them directly on the 4" board. Narrower rather than fatal: the 7" screens'
// strips are twice as wide and the Wi-Fi buffers share that RAM.
struct Strips {
  void* a;
  void* b;
  size_t bytes;
};

Strips allocStrips() {
  // The 4" panel reads these over SPI DMA, so they must be internal. On the 7"
  // board the driver copies them into the PSRAM frame buffer, so they can live in
  // PSRAM too -- which is worth ~160 KB of internal RAM that Wi-Fi and TLS want.
#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B
  const uint32_t caps = MALLOC_CAP_SPIRAM;
#else
  const uint32_t caps = MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL;
#endif
  for (int lines = kBufLines; lines >= 8; lines /= 2) {
    const size_t bytes = board::kWidth * lines * sizeof(uint16_t);
    void* a = heap_caps_malloc(bytes, caps);
    void* b = heap_caps_malloc(bytes, caps);
    if (a && b) {
      if (lines != kBufLines) ESP_LOGW(TAG, "%d-line strips: %d did not fit", lines, kBufLines);
      return {a, b, bytes};
    }
    heap_caps_free(a);
    heap_caps_free(b);
  }
  ESP_LOGE(TAG, "no room for the draw buffers");
  abort();
}

void lvglTask(void*) {
  while (true) {
    lock();
    const int64_t start = esp_timer_get_time();
    const uint32_t next = lv_timer_handler();
    const uint32_t took = esp_timer_get_time() - start;
    if (took > s_slowestUs) s_slowestUs = took;
    unlock();
    vTaskDelay(pdMS_TO_TICKS(next < 5 ? 5 : (next > 30 ? 30 : next)));
  }
}

#if !CONFIG_ADSB_BOARD_WAVESHARE_S3_7B
void initBacklight() {
  ledc_timer_config_t timer = {};
  timer.speed_mode = LEDC_LOW_SPEED_MODE;
  timer.duty_resolution = LEDC_TIMER_10_BIT;
  timer.timer_num = LEDC_TIMER_0;
  timer.freq_hz = 5000;
  timer.clk_cfg = LEDC_AUTO_CLK;
  ESP_ERROR_CHECK(ledc_timer_config(&timer));
  ledc_channel_config_t ch = {};
  ch.gpio_num = board::kLcdBacklight;
  ch.speed_mode = LEDC_LOW_SPEED_MODE;
  ch.channel = kBlChannel;
  ch.timer_sel = LEDC_TIMER_0;
  ch.duty = 0;
#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
  // The 7" backlight is driven through an active-low dimmer, as in the board's
  // own BSP, so a duty of 0 would otherwise be full brightness.
  ch.flags.output_invert = 1;
#endif
  ESP_ERROR_CHECK(ledc_channel_config(&ch));
}
#endif

#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B
void initPanel() {
  // Sixteen data lines, DE and the three syncs, frames in PSRAM (the S3 cannot
  // scan out of PSRAM directly, so the driver bounces them through SRAM).
  esp_lcd_rgb_panel_config_t cfg = {};
  cfg.clk_src = LCD_CLK_SRC_DEFAULT;
  cfg.timings.pclk_hz = board::kLcdPclkHz;
  cfg.timings.h_res = board::kWidth;
  cfg.timings.v_res = board::kHeight;
  cfg.timings.hsync_pulse_width = 162;
  cfg.timings.hsync_back_porch = 152;
  cfg.timings.hsync_front_porch = 48;
  cfg.timings.vsync_pulse_width = 45;
  cfg.timings.vsync_back_porch = 13;
  cfg.timings.vsync_front_porch = 3;
  cfg.timings.flags.pclk_active_neg = 1;
  cfg.data_width = 16;
  cfg.in_color_format = LCD_COLOR_FMT_RGB565;
  cfg.out_color_format = LCD_COLOR_FMT_RGB565;
  cfg.num_fbs = 2;
  cfg.bounce_buffer_size_px = board::kWidth * 10;
  cfg.dma_burst_size = 64;
  cfg.hsync_gpio_num = board::kLcdHsync;
  cfg.vsync_gpio_num = board::kLcdVsync;
  cfg.de_gpio_num = board::kLcdDe;
  cfg.pclk_gpio_num = board::kLcdPclk;
  cfg.disp_gpio_num = GPIO_NUM_NC;
  for (int i = 0; i < 16; ++i) cfg.data_gpio_nums[i] = board::kLcdData[i];
  cfg.flags.fb_in_psram = 1;
  ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&cfg, &s_panel));

  // Out of reset, then let the panel settle before the first frame.
  expanderBit(board::kExpanderPanelRst, true);
  vTaskDelay(pdMS_TO_TICKS(100));
  ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));

  s_disp = lv_display_create(board::kWidth, board::kHeight);

  // The panel's own buffers power up white and LVGL only paints what changes, so
  // clear them before the first frame or the screen boots into a white flash.
  // Rendering is partial for now, which tears: the vendor's tear-free recipe for
  // this panel is TRIPLE_PARTIAL through esp_lvgl_adapter (demo 17), three buffers
  // with a diff flush, not the DIRECT mode tried here, which rebooted the board.
  void* fb[2] = {nullptr, nullptr};
  ESP_ERROR_CHECK(esp_lcd_rgb_panel_get_frame_buffer(s_panel, 2, &fb[0], &fb[1]));
  const size_t fbBytes = static_cast<size_t>(board::kWidth) * board::kHeight * sizeof(uint16_t);
  memset(fb[0], 0, fbBytes);
  memset(fb[1], 0, fbBytes);
  esp_lcd_panel_draw_bitmap(s_panel, 0, 0, board::kWidth, board::kHeight, fb[0]);

  const Strips strips = allocStrips();
  lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(s_disp, strips.a, strips.b, strips.bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(s_disp, flush);

  const esp_lcd_rgb_panel_event_callbacks_t cbs = {.on_color_trans_done = onColorDone};

  // GPIO0 is a green data line here and also the boot strap: at a warm reset it
  // floats low, the ROM re-enters download mode, and every flash then needed a
  // power cycle. The pad's pull setting outlives a CPU reset, so hold it high.
  gpio_set_pull_mode(GPIO_NUM_0, GPIO_PULLUP_ONLY);
  ESP_ERROR_CHECK(esp_lcd_rgb_panel_register_event_callbacks(s_panel, &cbs, s_disp));
}

void initTouch() {
  // The controller straps its address from the interrupt line when its reset is
  // released, so hold INT low through the release to get 0x5D.
  gpio_config_t intCfg = {};
  intCfg.pin_bit_mask = 1ULL << board::kTouchInt;
  intCfg.mode = GPIO_MODE_INPUT;
  intCfg.pull_down_en = GPIO_PULLDOWN_ENABLE;
  intCfg.pull_up_en = GPIO_PULLUP_DISABLE;
  ESP_ERROR_CHECK(gpio_config(&intCfg));
  // Pulse the controller's reset the way the vendor does, and give it time to boot
  // its firmware before the first I2C probe: 100 ms low, 200 ms after release.
  expanderBit(board::kExpanderTouchRst, false);
  vTaskDelay(pdMS_TO_TICKS(100));
  expanderBit(board::kExpanderTouchRst, true);
  vTaskDelay(pdMS_TO_TICKS(200));

  esp_lcd_touch_config_t cfg = {};
  cfg.x_max = board::kWidth;
  cfg.y_max = board::kHeight;
  cfg.rst_gpio_num = board::kTouchRst;
  cfg.int_gpio_num = board::kTouchInt;
  cfg.flags.swap_xy = 0;
  cfg.flags.mirror_x = 0;
  cfg.flags.mirror_y = 0;

  esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
  io_cfg.scl_speed_hz = 400000;
  esp_lcd_panel_io_handle_t io = nullptr;
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(s_i2c, &io_cfg, &io));
  esp_err_t err = esp_lcd_touch_new_i2c_gt911(io, &cfg, &s_touch);
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "no GT911 at 0x%02x, trying 0x%02x", ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS,
             ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP);
    ESP_ERROR_CHECK(esp_lcd_panel_io_del(io));
    io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(s_i2c, &io_cfg, &io));
    err = esp_lcd_touch_new_i2c_gt911(io, &cfg, &s_touch);
  }
  // A missing or unresponsive touch controller shouldn't stop the radar.
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "touch init failed: %s", esp_err_to_name(err));
    s_touch = nullptr;
    return;
  }
  lv_indev_t* indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_display(indev, s_disp);
  lv_indev_set_read_cb(indev, readTouch);
  lv_timer_set_period(lv_indev_get_read_timer(indev), kTouchPollMs);
  s_touches = xQueueCreate(32, sizeof(Touch));
  // Above the LVGL task on the same core, so a render pass can't delay a poll.
  xTaskCreatePinnedToCore(touchTask, "touch", 3072, nullptr, 5, nullptr, 1);
}
#elif CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
void initPanel() {
  // The MIPI DSI PHY is powered from an on-chip LDO and has to be up before the
  // bus is created. 2.5 V, channel 3, as on the board's BSP.
  esp_ldo_channel_config_t ldo = {};
  ldo.chan_id = 3;
  ldo.voltage_mv = 2500;
  static esp_ldo_channel_handle_t phyPower = nullptr;
  ESP_ERROR_CHECK(esp_ldo_acquire_channel(&ldo, &phyPower));

  esp_lcd_dsi_bus_config_t bus = {};
  bus.bus_id = 0;
  bus.num_data_lanes = 2;
  bus.lane_bit_rate_mbps = 1000;
  esp_lcd_dsi_bus_handle_t dsi = nullptr;
  ESP_ERROR_CHECK(esp_lcd_new_dsi_bus(&bus, &dsi));

  esp_lcd_dbi_io_config_t dbi = {};
  dbi.virtual_channel = 0;
  dbi.lcd_cmd_bits = 8;
  dbi.lcd_param_bits = 8;
  esp_lcd_panel_io_handle_t io = nullptr;
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_dbi(dsi, &dbi, &io));

  // 1024x600 at 60 Hz needs 52 MHz of DPI clock; one frame buffer is enough
  // because LVGL renders in strips and the driver copies them in.
  esp_lcd_dpi_panel_config_t dpi = EK79007_1024_600_PANEL_60HZ_CONFIG_CF(LCD_COLOR_FMT_RGB565);
  dpi.num_fbs = 1;

  ek79007_vendor_config_t vendor = {};
  vendor.mipi_config.dsi_bus = dsi;
  vendor.mipi_config.dpi_config = &dpi;
  vendor.mipi_config.lane_num = 2;

  esp_lcd_panel_dev_config_t panel_cfg = {};
  panel_cfg.reset_gpio_num = board::kLcdRst;
  panel_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB;
  panel_cfg.bits_per_pixel = 16;
  panel_cfg.vendor_config = &vendor;
  ESP_ERROR_CHECK(esp_lcd_new_panel_ek79007(io, &panel_cfg, &s_panel));
  ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
  ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));

  s_disp = lv_display_create(board::kWidth, board::kHeight);
  const Strips strips = allocStrips();
  lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(s_disp, strips.a, strips.b, strips.bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(s_disp, flush);

  const esp_lcd_dpi_panel_event_callbacks_t cbs = {.on_color_trans_done = onColorDone};
  ESP_ERROR_CHECK(esp_lcd_dpi_panel_register_event_callbacks(s_panel, &cbs, s_disp));
}

void initTouch() {
  i2c_master_bus_config_t bus = {};
  bus.i2c_port = I2C_NUM_0;
  bus.sda_io_num = board::kTouchSda;
  bus.scl_io_num = board::kTouchScl;
  bus.clk_source = I2C_CLK_SRC_DEFAULT;
  bus.glitch_ignore_cnt = 7;
  // The board has its own pull-ups on this bus.
  bus.flags.enable_internal_pullup = false;
  i2c_master_bus_handle_t i2c = nullptr;
  ESP_ERROR_CHECK(i2c_new_master_bus(&bus, &i2c));

  esp_lcd_touch_config_t cfg = {};
  cfg.x_max = board::kWidth;
  cfg.y_max = board::kHeight;
  cfg.rst_gpio_num = board::kTouchRst;
  cfg.int_gpio_num = board::kTouchInt;
  // The panel sits the other way up from the controller's origin.
  cfg.flags.swap_xy = 0;
  cfg.flags.mirror_x = 1;
  cfg.flags.mirror_y = 1;

  esp_lcd_panel_io_i2c_config_t io_cfg = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
  io_cfg.scl_speed_hz = 400000;
  esp_lcd_panel_io_handle_t io = nullptr;
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c, &io_cfg, &io));
  esp_err_t err = esp_lcd_touch_new_i2c_gt911(io, &cfg, &s_touch);
  if (err != ESP_OK) {
    // The address is strapped at power-on: 0x5D or, if INT was high, 0x14.
    ESP_LOGW(TAG, "no GT911 at 0x%02x, trying 0x%02x", ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS,
             ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP);
    ESP_ERROR_CHECK(esp_lcd_panel_io_del(io));
    io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c, &io_cfg, &io));
    err = esp_lcd_touch_new_i2c_gt911(io, &cfg, &s_touch);
  }
  // A missing or unresponsive touch controller shouldn't stop the radar.
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "touch init failed: %s", esp_err_to_name(err));
    s_touch = nullptr;
    return;
  }
  lv_indev_t* indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_display(indev, s_disp);
  lv_indev_set_read_cb(indev, readTouch);
  lv_timer_set_period(lv_indev_get_read_timer(indev), kTouchPollMs);
  s_touches = xQueueCreate(32, sizeof(Touch));
  // Above the LVGL task on the same core, so a render pass can't delay a poll.
  xTaskCreatePinnedToCore(touchTask, "touch", 3072, nullptr, 5, nullptr, 1);
}
#else
void initPanel() {
  spi_bus_config_t bus = {};
  bus.mosi_io_num = board::kLcdMosi;
  bus.miso_io_num = -1;
  bus.sclk_io_num = board::kLcdSclk;
  bus.quadwp_io_num = -1;
  bus.quadhd_io_num = -1;
  bus.max_transfer_sz = board::kWidth * kBufLines * sizeof(uint16_t);
  ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));

  esp_lcd_panel_io_spi_config_t io_cfg = {};
  io_cfg.cs_gpio_num = board::kLcdCs;
  io_cfg.dc_gpio_num = board::kLcdDc;
  io_cfg.spi_mode = 0;
  io_cfg.pclk_hz = board::kLcdSpiHz;
  io_cfg.trans_queue_depth = 10;
  io_cfg.lcd_cmd_bits = 8;
  io_cfg.lcd_param_bits = 8;
  esp_lcd_panel_io_handle_t io = nullptr;
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(static_cast<esp_lcd_spi_bus_handle_t>(SPI2_HOST), &io_cfg, &io));

  esp_lcd_panel_dev_config_t panel_cfg = {};
  panel_cfg.reset_gpio_num = GPIO_NUM_NC;
  // The panel wires its sub-pixels blue-first; as RGB, orange came out blue.
  panel_cfg.rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR;
  panel_cfg.bits_per_pixel = 16;
  ESP_ERROR_CHECK(esp_lcd_new_panel_st7796(io, &panel_cfg, &s_panel));
  ESP_ERROR_CHECK(esp_lcd_panel_reset(s_panel));
  ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
  ESP_ERROR_CHECK(esp_lcd_panel_invert_color(s_panel, true));
  // Landscape, matching TFT_eSPI rotation 1 on this panel (MADCTL MV only).
  ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(s_panel, true));
  ESP_ERROR_CHECK(esp_lcd_panel_mirror(s_panel, false, false));
  ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(s_panel, true));

  s_disp = lv_display_create(board::kWidth, board::kHeight);
  const Strips strips = allocStrips();
  lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(s_disp, strips.a, strips.b, strips.bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(s_disp, flush);

  const esp_lcd_panel_io_callbacks_t cbs = {.on_color_trans_done = onColorDone};
  ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(io, &cbs, s_disp));
}

void initTouch() {
  i2c_master_bus_config_t bus = {};
  bus.i2c_port = I2C_NUM_0;
  bus.sda_io_num = board::kTouchSda;
  bus.scl_io_num = board::kTouchScl;
  bus.clk_source = I2C_CLK_SRC_DEFAULT;
  bus.glitch_ignore_cnt = 7;
  bus.flags.enable_internal_pullup = true;
  i2c_master_bus_handle_t i2c = nullptr;
  ESP_ERROR_CHECK(i2c_new_master_bus(&bus, &i2c));

  esp_lcd_panel_io_i2c_config_t io_cfg = {};
  io_cfg.dev_addr = ESP_LCD_TOUCH_IO_I2C_FT5x06_ADDRESS;
  io_cfg.scl_speed_hz = 400000;
  io_cfg.control_phase_bytes = 1;
  io_cfg.lcd_cmd_bits = 8;
  io_cfg.flags.disable_control_phase = 1;
  esp_lcd_panel_io_handle_t io = nullptr;
  ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(i2c, &io_cfg, &io));

  esp_lcd_touch_config_t cfg = {};
  cfg.x_max = board::kPanelW;
  cfg.y_max = board::kPanelH;
  cfg.rst_gpio_num = board::kTouchRst;
  cfg.int_gpio_num = GPIO_NUM_NC;  // polled; INT is board::kTouchInt if ever needed
  // A missing or unresponsive touch controller shouldn't stop the radar.
  esp_err_t err = esp_lcd_touch_new_i2c_ft5x06(io, &cfg, &s_touch);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "touch init failed: %s", esp_err_to_name(err));
    s_touch = nullptr;
    return;
  }
  lv_indev_t* indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_display(indev, s_disp);
  lv_indev_set_read_cb(indev, readTouch);
  lv_timer_set_period(lv_indev_get_read_timer(indev), kTouchPollMs);
  s_touches = xQueueCreate(32, sizeof(Touch));
  // Above the LVGL task on the same core, so a render pass can't delay a poll.
  xTaskCreatePinnedToCore(touchTask, "touch", 3072, nullptr, 5, nullptr, 1);
}
#endif

}  // namespace

void init() {
  s_mutex = xSemaphoreCreateRecursiveMutex();
#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B
  // Bus and expander first: the panel is held in reset and the backlight is off
  // until they are set up.
  i2c_master_bus_config_t bus = {};
  bus.i2c_port = I2C_NUM_0;
  bus.sda_io_num = board::kTouchSda;
  bus.scl_io_num = board::kTouchScl;
  bus.clk_source = I2C_CLK_SRC_DEFAULT;
  bus.glitch_ignore_cnt = 7;
  bus.flags.enable_internal_pullup = true;
  ESP_ERROR_CHECK(i2c_new_master_bus(&bus, &s_i2c));

  i2c_device_config_t dev = {};
  dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dev.device_address = board::kExpanderAddr;
  dev.scl_speed_hz = 400000;
  ESP_ERROR_CHECK(i2c_master_bus_add_device(s_i2c, &dev, &s_expander));
  expanderWrite(0x02, 0xff);  // every pin an output
  s_expanderOut = 0x00;       // backlight off, panel and touch held in reset
  expanderWrite(0x03, s_expanderOut);
  // A software restart leaves the expander holding its outputs, so VDD has to be
  // brought down for long enough that the panel actually loses power. It was one
  // I2C write apart, which is not a power cycle: after a flashing run - 56 resets
  // with the glass powered throughout - the panel came up with its backlight
  // latched off and stayed black until the plug was pulled.
  vTaskDelay(pdMS_TO_TICKS(250));
  // The panel's VCOM rail hangs off EXIO6; with it low the glass stays black even
  // though the RGB data is arriving, which reads exactly like a broken panel.
  expanderBit(board::kExpanderLcdVdd, true);
  // The vendor's sequence gives VDD, reset and the controller 50-200 ms each.
  vTaskDelay(pdMS_TO_TICKS(100));
#else
  initBacklight();
#endif
  lv_init();
  lv_tick_set_cb(tickMs);
  initPanel();
  initTouch();
  // Pinned off core 0, which runs Wi-Fi and the TLS handshakes.
  xTaskCreatePinnedToCore(lvglTask, "lvgl", 8192, nullptr, 4, nullptr, 1);
#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B
  ESP_LOGI(TAG, "RGB565 %dx%d up, GT911 touch %s", board::kWidth, board::kHeight, s_touch ? "ok" : "missing");
#elif CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
  ESP_LOGI(TAG, "EK79007 %dx%d up, GT911 touch %s", board::kWidth, board::kHeight, s_touch ? "ok" : "missing");
#else
  ESP_LOGI(TAG, "ST7796 %dx%d up, touch %s", board::kWidth, board::kHeight, s_touch ? "ok" : "missing");
#endif
}

void setBrightness(int percent) {
  if (percent < 1) percent = 1;
  if (percent > 100) percent = 100;
#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B
  // The expander dims the backlight with an 8-bit PWM. Waveshare cap it at 97%
  // because at 100 the panel can drop out.
  if (percent > 97) percent = 97;
  expanderBit(board::kExpanderBacklight, percent > 0);
  // The expander's backlight register is active low: 0 is full brightness and 255
  // is dark, which is why a higher percentage used to dim the panel.
  expanderWrite(0x05, static_cast<uint8_t>(255 - percent * 255 / 100));
#else
  ledc_set_duty(LEDC_LOW_SPEED_MODE, kBlChannel, 1023 * percent / 100);
  ledc_update_duty(LEDC_LOW_SPEED_MODE, kBlChannel);
#endif
}

void prepareReboot() {
#if CONFIG_ADSB_BOARD_WAVESHARE_S3_7B
  // Backlight off and the panel held in reset, which puts its data inputs into
  // high impedance so GPIO0 (a green data line and the boot strap) floats and the
  // ROM reads it high. The VDD rail is left alone on purpose: cutting it while the
  // RGB peripheral is still fetching a frame faulted the bus and the restart ended
  // as a watchdog reset instead of a clean one.
  expanderBit(board::kExpanderBacklight, false);
  expanderBit(board::kExpanderPanelRst, false);
  vTaskDelay(pdMS_TO_TICKS(80));
#endif
}

bool lock(uint32_t timeoutMs) {
  const TickType_t ticks = timeoutMs == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeoutMs);
  return xSemaphoreTakeRecursive(s_mutex, ticks) == pdTRUE;
}

void unlock() { xSemaphoreGiveRecursive(s_mutex); }

uint32_t takeSlowestMs() { return (s_slowestUs.exchange(0) + 500) / 1000; }

namespace {
struct SnapshotJob {
  lv_draw_buf_t* buf;
  SemaphoreHandle_t done;
  bool ok = false;
};
}  // namespace

bool snapshot(lv_draw_buf_t* buf) {
  SnapshotJob job{buf, xSemaphoreCreateBinary()};
  if (!job.done) return false;
  {
    Guard guard;
    lv_async_call(
        [](void* arg) {
          auto* j = static_cast<SnapshotJob*>(arg);
          j->ok = lv_snapshot_take_to_draw_buf(lv_screen_active(), LV_COLOR_FORMAT_RGB565, j->buf) == LV_RESULT_OK;
          xSemaphoreGive(j->done);
        },
        &job);
  }
  xSemaphoreTake(job.done, portMAX_DELAY);  // the LVGL task always runs the call
  vSemaphoreDelete(job.done);
  return job.ok;
}

}  // namespace display
