#include "Display.h"

#include <atomic>
#include <cstdlib>

#include "Board.h"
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

#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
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

#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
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
#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
      // The GT911 driver has already applied the panel's swap/mirror flags.
      t.x = pt[0].x;
      t.y = pt[0].y;
#else
      // FT6336U reports in the panel's portrait frame; Freenove's landscape sketches
      // map it as x = raw y, y = 320 - raw x.
      t.x = pt[0].y;
      t.y = board::kPanelW - 1 - pt[0].x;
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
// them directly on the 4" board. Narrower rather than fatal: the 7" screen's
// strips are twice as wide and the Wi-Fi buffers share that RAM.
struct Strips {
  void* a;
  void* b;
  size_t bytes;
};

Strips allocStrips() {
  for (int lines = kBufLines; lines >= 8; lines /= 2) {
    const size_t bytes = board::kWidth * lines * sizeof(uint16_t);
    void* a = heap_caps_malloc(bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void* b = heap_caps_malloc(bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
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

#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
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
#endif

#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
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
  initBacklight();
  lv_init();
  lv_tick_set_cb(tickMs);
  initPanel();
  initTouch();
  // Pinned off core 0, which runs Wi-Fi and the TLS handshakes.
  xTaskCreatePinnedToCore(lvglTask, "lvgl", 8192, nullptr, 4, nullptr, 1);
#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
  ESP_LOGI(TAG, "EK79007 %dx%d up, GT911 touch %s", board::kWidth, board::kHeight, s_touch ? "ok" : "missing");
#else
  ESP_LOGI(TAG, "ST7796 %dx%d up, touch %s", board::kWidth, board::kHeight, s_touch ? "ok" : "missing");
#endif
}

void setBrightness(int percent) {
  if (percent < 1) percent = 1;
  if (percent > 100) percent = 100;
  ledc_set_duty(LEDC_LOW_SPEED_MODE, kBlChannel, 1023 * percent / 100);
  ledc_update_duty(LEDC_LOW_SPEED_MODE, kBlChannel);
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
