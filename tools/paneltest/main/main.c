// Panel-only bring-up test for the Waveshare ESP32-S3-Touch-LCD-7B.
//
// Drives the I/O expander, then cycles solid colours through the RGB panel with
// no LVGL and no application code, so a failure here is the panel path and a
// success means the panel path is fine.
#include <string.h>

#include "driver/i2c_master.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_rgb.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "paneltest";

#define EXP_ADDR 0x24
#define EXIO_VDD 6
#define EXIO_RST 3
#define EXIO_BL 2

static const gpio_num_t kData[16] = {
    GPIO_NUM_14, GPIO_NUM_38, GPIO_NUM_18, GPIO_NUM_17, GPIO_NUM_10,
    GPIO_NUM_39, GPIO_NUM_0,  GPIO_NUM_45, GPIO_NUM_48, GPIO_NUM_47,
    GPIO_NUM_21, GPIO_NUM_1,  GPIO_NUM_2,  GPIO_NUM_42, GPIO_NUM_41,
    GPIO_NUM_40,
};

static i2c_master_dev_handle_t s_exp;

static void exp_write(uint8_t reg, uint8_t val) {
  const uint8_t buf[2] = {reg, val};
  ESP_ERROR_CHECK(i2c_master_transmit(s_exp, buf, sizeof buf, 100));
}

void app_main(void) {
  i2c_master_bus_config_t bus = {};
  bus.i2c_port = I2C_NUM_0;
  bus.sda_io_num = GPIO_NUM_8;
  bus.scl_io_num = GPIO_NUM_9;
  bus.clk_source = I2C_CLK_SRC_DEFAULT;
  bus.glitch_ignore_cnt = 7;
  bus.flags.enable_internal_pullup = true;
  i2c_master_bus_handle_t i2c = NULL;
  ESP_ERROR_CHECK(i2c_new_master_bus(&bus, &i2c));

  i2c_device_config_t dev = {};
  dev.dev_addr_length = I2C_ADDR_BIT_LEN_7;
  dev.device_address = EXP_ADDR;
  dev.scl_speed_hz = 400000;
  ESP_ERROR_CHECK(i2c_master_bus_add_device(i2c, &dev, &s_exp));

  exp_write(0x02, 0xff);  // all outputs
  exp_write(0x03, 0x00);  // everything low
  ESP_LOGI(TAG, "expander found, VDD off");
  exp_write(0x03, 1u << EXIO_VDD);
  ESP_LOGI(TAG, "VDD on");
  vTaskDelay(pdMS_TO_TICKS(100));
  exp_write(0x03, (1u << EXIO_VDD) | (1u << EXIO_RST));
  ESP_LOGI(TAG, "panel reset released");
  vTaskDelay(pdMS_TO_TICKS(100));
  exp_write(0x03, (1u << EXIO_VDD) | (1u << EXIO_RST) | (1u << EXIO_BL));
  ESP_LOGI(TAG, "backlight on");

  esp_lcd_rgb_panel_config_t cfg = {};
  cfg.clk_src = LCD_CLK_SRC_DEFAULT;
  cfg.timings.pclk_hz = 30 * 1000 * 1000 + 850 * 1000;
  cfg.timings.h_res = 1024;
  cfg.timings.v_res = 600;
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
  cfg.bounce_buffer_size_px = 1024 * 10;
  cfg.dma_burst_size = 64;
  cfg.hsync_gpio_num = GPIO_NUM_46;
  cfg.vsync_gpio_num = GPIO_NUM_3;
  cfg.de_gpio_num = GPIO_NUM_5;
  cfg.pclk_gpio_num = GPIO_NUM_7;
  cfg.disp_gpio_num = GPIO_NUM_NC;
  for (int i = 0; i < 16; ++i) cfg.data_gpio_nums[i] = kData[i];
  cfg.flags.fb_in_psram = 1;

  esp_lcd_panel_handle_t panel = NULL;
  ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&cfg, &panel));
  ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
  ESP_LOGI(TAG, "rgb panel up");

  void *fb[2] = {NULL, NULL};
  ESP_ERROR_CHECK(esp_lcd_rgb_panel_get_frame_buffer(panel, 2, &fb[0], &fb[1]));
  ESP_LOGI(TAG, "frame buffers %p %p", fb[0], fb[1]);

  const uint16_t colours[] = {0xF800, 0x07E0, 0x001F, 0xFFFF, 0x0000};
  const char *names[] = {"red", "green", "blue", "white", "black"};
  for (int round = 0; round < 20; ++round) {
    for (int c = 0; c < 5; ++c) {
      uint16_t *px = (uint16_t *)fb[0];
      for (size_t i = 0; i < 1024u * 600u; ++i) px[i] = colours[c];
      ESP_LOGI(TAG, "round %d colour %s", round, names[c]);
      esp_lcd_panel_draw_bitmap(panel, 0, 0, 1024, 600, fb[0]);
      vTaskDelay(pdMS_TO_TICKS(1200));
    }
  }
  ESP_LOGI(TAG, "done");
  for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
}
