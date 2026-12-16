// The P4 has no radio: it reaches the ESP32-C6 through esp_wifi_remote, which
// implements the station API but not SmartConfig. mianesp's WiFiManager
// provisions with ESP-Touch (SmartConfig) on the S3, so on this board the
// credentials are handed to it as the one "found" event instead.
//
// They come from Kconfig, which build.sh fills from WIFI_SSID/WIFI_PASS in the
// environment, so they only ever live in the gitignored sdkconfig.p4. Once the
// driver has them it keeps them in its own NVS and the compiled-in copy is only
// a seed.
#include <cstring>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_smartconfig.h"
#include "esp_wifi.h"
#include "sdkconfig.h"
#include "SmartConfigP4.h"

#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B

namespace {

constexpr char TAG[] = "smartconfig";

bool haveCredentials() {
  wifi_config_t cfg = {};
  return esp_wifi_get_config(WIFI_IF_STA, &cfg) == ESP_OK && cfg.sta.ssid[0] != '\0';
}

}  // namespace

void smartconfig_p4_seed() {
  if (haveCredentials()) return;
  if (CONFIG_ADSB_WIFI_SSID[0] == '\0') {
    ESP_LOGW(TAG, "no credentials: build with WIFI_SSID=... WIFI_PASS=... BOARD=p4");
    return;
  }
  wifi_config_t cfg = {};
  std::strncpy(reinterpret_cast<char*>(cfg.sta.ssid), CONFIG_ADSB_WIFI_SSID,
               sizeof cfg.sta.ssid - 1);
  std::strncpy(reinterpret_cast<char*>(cfg.sta.password), CONFIG_ADSB_WIFI_PASSWORD,
               sizeof cfg.sta.password - 1);
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &cfg));
  ESP_LOGI(TAG, "seeded credentials for \"%s\"", CONFIG_ADSB_WIFI_SSID);
}

extern "C" {

ESP_EVENT_DEFINE_BASE(SC_EVENT);

esp_err_t esp_smartconfig_set_type(smartconfig_type_t) { return ESP_OK; }

esp_err_t esp_smartconfig_start(const smartconfig_start_config_t*) {
  smartconfig_p4_seed();

  // The same event SmartConfig would have posted, so the handler in WiFiManager
  // stores it and connects the way it always does.
  wifi_config_t cfg = {};
  if (esp_wifi_get_config(WIFI_IF_STA, &cfg) != ESP_OK || cfg.sta.ssid[0] == '\0') {
    return ESP_OK;  // nothing to join; ESP_ERROR_CHECK in the caller, so never fail
  }
  smartconfig_event_got_ssid_pswd_t found = {};
  std::memcpy(found.ssid, cfg.sta.ssid, sizeof found.ssid);
  std::memcpy(found.password, cfg.sta.password, sizeof found.password);
  ESP_ERROR_CHECK(esp_event_post(SC_EVENT, SC_EVENT_GOT_SSID_PSWD, &found, sizeof found, portMAX_DELAY));
  return ESP_OK;
}

esp_err_t esp_smartconfig_stop(void) { return ESP_OK; }

esp_err_t esp_smartconfig_get_rvd_data(uint8_t* data, uint8_t len) {
  if (data) std::memset(data, 0, len);
  return ESP_OK;
}

}  // extern "C"

#endif
