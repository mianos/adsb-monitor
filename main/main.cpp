// adsb-monitor — local flight radar for the Freenove FNK0104S (ESP32-S3) and the
// Waveshare ESP32-P4 Touch 7B; Board.h picks the pins and the panel.
//
// Wi-Fi: ESP-Touch v2 provisioning on first boot (mianesp WiFiManager), then SNTP;
//       the 7" board has no SmartConfig, so its credentials are compiled in instead.
// Data: polls the selected provider (adsb.fi by default, or a local readsb) for aircraft
//       within the configured radius of home (Feed.cpp).
// Screen: radar scope plus nearest-aircraft list (Ui.cpp), LVGL on the board's panel.
// BOOT key: hold 3 s within a minute of power-on to clear Wi-Fi and reprovision
//       (boards without one reset Wi-Fi from the page).
// Settings: web page at /, or GET/POST /config. OTA: POST the .bin to /firmware.

#include <atomic>
#include <cstdlib>
#include <string>

#include "Board.h"
#include "CoastRuntime.h"
#include "Display.h"
#include "Feed.h"
#include "LogBuffer.h"
#include "MqttClient.h"
#include "NvsStorageManager.h"
#include "Settings.h"
#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
#include "SmartConfigP4.h"
#endif
#include "Ui.h"
#include "Glyphs.h"
#include "WebApi.h"
#include "cJSON.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_smartconfig.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "WifiManager.h"

// MQTT client for the interim blinds/lights control menu. Defined here (external
// linkage) so WebApi.cpp can reach it; set once in app_main, used by /ctl.
MqttClient* g_mqttCtl = nullptr;

namespace {

const char* TAG = "adsb";

constexpr TickType_t kResetHold = pdMS_TO_TICKS(3000);
// Wi-Fi reset by the BOOT key is only armed just after power-on, so a stuck key
// while running can't wipe the credentials.
constexpr TickType_t kResetWindow = pdMS_TO_TICKS(60000);
constexpr TickType_t kOtaVerifyTimeout = pdMS_TO_TICKS(120000);
// WiFiManager retries on every disconnect, but has been seen to stay off the
// network; a software restart recovers it and keeps the RTC log for /log?prev.
constexpr TickType_t kOfflineRestart = pdMS_TO_TICKS(3 * 60 * 1000);

std::atomic<ui::Net> s_net{ui::Net::Connecting};

// A coastline fetched for the configured location, so moving the panel is a
// settings change rather than a reflash. One task, woken with a coordinate pair.
TaskHandle_t s_mapTask = nullptr;
Settings* s_settings = nullptr;

// The task reads the location when it wakes rather than taking it as an argument:
// a /config save applies latitude and longitude one field at a time, so a hook on
// the first would post a map for the old longitude.
void requestMap() {
  if (s_mapTask != nullptr) xTaskNotifyGive(s_mapTask);
}

void mapTask(void*) {
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    vTaskDelay(pdMS_TO_TICKS(600));  // let the rest of the save land
    if (s_settings == nullptr) continue;
    const feed::Config c = s_settings->feedConfig();
    const double lat = c.lat, lon = c.lon;
    if (coast::matches(lat, lon)) continue;
    // A fetch before the radio is up is just a DNS failure; give it five minutes.
    for (int waited = 0; waited < 300 && s_net != ui::Net::Online; waited += 3) {
      vTaskDelay(pdMS_TO_TICKS(3000));
    }
    size_t bytes = 0;
    bool ok = false;
    for (int attempt = 0; attempt < 3 && !ok; ++attempt) {
      ok = coast::fetch(lat, lon, &bytes);
      if (!ok) vTaskDelay(pdMS_TO_TICKS(15000));
    }
    if (ok) {
      ESP_LOGI("map", "coastline for %.5f,%.5f installed: %u bytes, %d lines", lat, lon,
               static_cast<unsigned>(bytes), coast::lines);
      ui::refreshCoast();
    } else {
      ESP_LOGW("map", "no coastline for %.5f,%.5f; the old map stays", lat, lon);
    }
  }
}

// The HTTP server is started from its own task: httpd_start plus the routing
// table needs more stack than the main loop has to spare, and overflowing it
// there showed up as a board that joined Wi-Fi and then died.
WebApi* s_web = nullptr;
std::atomic<bool> s_webUp{false};
std::atomic<bool> s_webStarting{false};
std::atomic<TickType_t> s_webRetryAt{0};

void webStartTask(void*) {
  ESP_LOGI("adsb", "web: starting server task");
  if (s_web != nullptr && s_web->start() == ESP_OK) {
    s_webUp = true;
  } else {
    ESP_LOGE("adsb", "web server failed to start, OTA unavailable");
    s_webRetryAt = xTaskGetTickCount() + pdMS_TO_TICKS(5000);
  }
  s_webStarting = false;
  vTaskDelete(nullptr);
}

void applyTz(const std::string& tz) {
  setenv("TZ", tz.c_str(), 1);
  tzset();
}

// NvsStorageManager treats these as success without erasing, leaving NVS
// uninitialised (e.g. a partition left over from previous firmware).
void initNvs() {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_LOGW(TAG, "NVS partition unusable (%s), erasing", esp_err_to_name(err));
    ESP_ERROR_CHECK(nvs_flash_erase());
    err = nvs_flash_init();
  }
  ESP_ERROR_CHECK(err);
}

// A poll parses into thousands of small nodes; in internal RAM they would
// squeeze out Wi-Fi's buffers.
void jsonToPsram() {
  cJSON_Hooks hooks = {};
  hooks.malloc_fn = [](size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM); };
  hooks.free_fn = free;
  cJSON_InitHooks(&hooks);
}

// Why the last join attempt failed, in words a customer can act on. The codes
// are the driver's (esp_wifi_types.h, wifi_err_reason_t); anything unlisted is
// still better shown than hidden, because the number is searchable.
std::string joinReasonText(int reason) {
  switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT: return "wrong password";
    case WIFI_REASON_NO_AP_FOUND: return "network not found";
    case WIFI_REASON_BEACON_TIMEOUT: return "router stopped answering";
    case WIFI_REASON_ASSOC_FAIL: return "router refused the join";
    case WIFI_REASON_HANDSHAKE_TIMEOUT: return "handshake timed out";
    case WIFI_REASON_CONNECTION_FAIL: return "connection failed";
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY: return "security mode not supported";
    case 0: return "no answer yet";
    default: return "reason " + std::to_string(reason);
  }
}

// A failed password does not start working on the next try, so those are called
// out at once; every other reason is the normal scan-and-retry churn at boot and
// only becomes a verdict after the join has had a chance.
bool joinIsHopeless(int reason) {
  return reason == WIFI_REASON_AUTH_EXPIRE || reason == WIFI_REASON_AUTH_FAIL ||
         reason == WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT ||
         reason == WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY;
}

std::atomic<int> s_joinReason{0};  // last disconnect reason, 0 before the first try
std::atomic<int> s_joinFails{0};   // consecutive failures since the last address

void onIpEvent(void*, esp_event_base_t base, int32_t id, void*) {
  if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) s_net = ui::Net::Online;
}

void onWifiEvent(void*, esp_event_base_t, int32_t id, void* data) {
  if (id != WIFI_EVENT_STA_DISCONNECTED) return;
  const auto* ev = static_cast<const wifi_event_sta_disconnected_t*>(data);
  ESP_LOGW(TAG, "Wi-Fi disconnected, reason %d, rssi %d", ev->reason, ev->rssi);
  s_joinReason = ev->reason;
  s_joinFails.fetch_add(1);
  ui::Net online = ui::Net::Online;
  s_net.compare_exchange_strong(online, ui::Net::Connecting);
}

bool otaPendingVerify() {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
         state == ESP_OTA_IMG_PENDING_VERIFY;
}

void initBootKey() {
  if constexpr (board::kHasBootKey) {
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << board::kBootKey;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    ESP_ERROR_CHECK(gpio_config(&io));
  }
}

// <hostname>.local, so the page is reachable on a network with no DNS server of
// its own — the case for a board given to someone who has no Technitium. It is
// advisory: if it fails, everything else still works.
void startMdns() {
  const char* name = nullptr;
  esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (sta) esp_netif_get_hostname(sta, &name);
  if (name == nullptr || name[0] == '\0') return;
  const esp_err_t err = mdns_init();
  if (err != ESP_OK) {
    ESP_LOGW(TAG, "mDNS init: %s", esp_err_to_name(err));
    return;
  }
  mdns_hostname_set(name);
  mdns_instance_name_set("ADS-B monitor");
  mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
  ESP_LOGI(TAG, "mDNS: %s.local", name);
}

}  // namespace

// Called by the Wi-Fi manager before any restart it performs, and by app_main's
// own restarts: see display::prepareReboot for why it matters on this board.
extern "C" void adsb_prepare_reboot(void) { display::prepareReboot(); }

extern "C" void app_main(void) {
  LogBuffer::install();
  jsonToPsram();
  initNvs();
  static NvsStorageManager nvs;
  static Settings settings(nvs);
  settings.log();
  applyTz(settings.tz);

  // A map stored by an earlier run is in place before anything is drawn.
  coast::restore();
  glyphs::restore();

  display::init();
  display::setBrightness(settings.brightness);
  const feed::Config feedCfg = settings.feedConfig();
  ui::init(feedCfg.lat, feedCfg.lon, feedCfg.radiusNm);
  ui::setNet(ui::Net::Connecting, "Starting...");
  ui::setGround(ui::Ground(settings.ground));
  ui::setCoast(settings.coast != 0);
  ui::setSweep(settings.sweep != 0);
  ui::setUnits(settings.units == 1);
  ui::setBrightness(settings.brightness);

  settings.onChange("tz", [] { applyTz(settings.tz); });
  settings.onChange("ground", [] { ui::setGround(ui::Ground(settings.ground)); });
  settings.onChange("coast", [] { ui::setCoast(settings.coast != 0); });
  settings.onChange("sweep", [] { ui::setSweep(settings.sweep != 0); });
  settings.onChange("units", [] { ui::setUnits(settings.units == 1); });
  // Same path as a POST to /config, so the page and the stored value follow the buttons.
  static constexpr auto saveInt = [](const char* key, int value) {
    JsonWrapper change;
    change.AddItem(key, value);
    settings.loadFromJson(change);
    settings.save();
  };
  ui::onGroundChosen([](ui::Ground mode) { saveInt("ground", static_cast<int>(mode)); });
  // Radius is also the range the scope draws, so saving it is what steps the
  // radar: the "radius_nm" hook below reconfigures the feed and the scope.
  ui::onRangeChosen([](int nm) { saveInt("radius_nm", nm); });
  ui::onCoastChosen([](bool on) { saveInt("coast", on ? 1 : 0); });
  ui::onSweepChosen([](bool on) { saveInt("sweep", on ? 1 : 0); });
  ui::onUnitsChosen([](bool metric) { saveInt("units", metric ? 1 : 0); });
  ui::onBrightnessChosen([](int percent) { saveInt("brightness", percent); });
  settings.onChange("brightness", [] { display::setBrightness(settings.brightness); });
  auto refeed = [] {
    const feed::Config c = settings.feedConfig();
    ui::setHome(c.lat, c.lon, c.radiusNm);
    feed::configure(c);
  };
  for (const char* key : {"latitude", "longitude", "radius_nm", "provider", "providers"}) {
    settings.onChange(key, refeed);
  }

  // The location is the only thing anyone has to change: saving it asks for the
  // matching coastline, and the panel keeps working while it arrives.
  s_settings = &settings;
  const auto wantMap = [] { requestMap(); };
  settings.onChange("latitude", wantMap);
  settings.onChange("longitude", wantMap);
  xTaskCreate(mapTask, "coast_map", 8192, nullptr, 3, &s_mapTask);
  if (!coast::matches(feedCfg.lat, feedCfg.lon)) requestMap();

  // The board straps its boot pin to a display line, so the display has to be
  // parked before any restart the Wi-Fi manager performs.
  WiFiManager::setPrepareReboot(adsb_prepare_reboot);
  static WiFiManager wifi(nvs, onIpEvent, nullptr, false, board::kWifiPortal,
                          "adsb-setup");
  // Clearing the network restarts the board into its setup portal, which is where
  // a customer who changed router needs to be. It lives behind a second tap on the
  // panel's settings view, because these boards have no BOOT key to hold.
  ui::onResetChosen([] {
    ESP_LOGW(TAG, "Wi-Fi reset from the panel");
    // This runs on the UI task, which is also the task that draws, so the restart
    // goes to its own: the message has to reach the glass before the display is
    // prepared for the reset, otherwise the screen simply dies under the finger.
    ui::setNet(ui::Net::Unprovisioned, "Wi-Fi cleared.\nRestarting...");
    xTaskCreate([](void*) {
      vTaskDelay(pdMS_TO_TICKS(900));
      wifi.clear();  // erases the stored network, prepares the display, restarts
      vTaskDelete(nullptr);
    }, "wifi_reset", 4096, nullptr, 5, nullptr);
  });
#if CONFIG_ADSB_BOARD_WAVESHARE_P4_7B
  // A board that came from other firmware may still say it is provisioned, in
  // which case the SmartConfig path never runs and the credentials are never
  // applied; write them into the driver before it tries to join.
  smartconfig_p4_seed();
#endif
  // Build-time hostname only seeds a fresh device; after that the page owns it.
  std::string host;
  if (!nvs.retrieve("hostname", host)) {
    host = CONFIG_ADSB_HOSTNAME;
    wifi.configSetHostName(host);
  }
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, onWifiEvent, nullptr));

  // Interim blinds/lights control menu: talk to the same broker the bedroom panel
  // uses. It is anonymous, so no credentials. esp-mqtt reconnects by itself and the
  // wrapper queues publishes until the link is up, so starting it before Wi-Fi is
  // associated is fine.
  static std::string ctlBroker = "mqtt://mqtt2.mianos.com:1883";
  static esp_mqtt_client_config_t ctlMcfg = {};
  ctlMcfg.broker.address.uri = ctlBroker.c_str();
  ctlMcfg.credentials.client_id = "adsb-ctl";
  ctlMcfg.session.keepalive = 30;
  ctlMcfg.buffer.size = 4096;
  static MqttClient ctlMqtt(ctlMcfg, "adsb-ctl");
  g_mqttCtl = &ctlMqtt;
  ctlMqtt.start();

  static WifiWebContext webCtx(&wifi);
  static WebApi web(&webCtx, settings);
  // Served only while the station has an address. The setup portal binds port 80
  // as well, and the first server to bind keeps it: a device that has lost its
  // network has to let go of the port before the portal opens, or 192.168.4.1
  // answers with this page and the portal's own form never appears.
  s_web = &web;
  startMdns();

  wifi_config_t sta = {};
  if (esp_wifi_get_config(WIFI_IF_STA, &sta) == ESP_OK && sta.sta.ssid[0] == '\0') {
    s_net = ui::Net::Unprovisioned;
  }

  esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
  ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp_cfg));

  feed::start(feedCfg);
  initBootKey();

  bool otaPending = otaPendingVerify();
  TickType_t lastOnline = xTaskGetTickCount();
  TickType_t pressStart = 0;
  bool wasPressed = false;

  while (true) {
    const TickType_t tick = xTaskGetTickCount();

    // Stop the station sleeping between beacons. With modem sleep it advertises
    // a 300 ms listen interval and this AP - which beacons every 102.4 ms -
    // transmits into the sleep and gives up: "disconnected, not responding" at
    // -57 dBm, every few minutes, followed by a rejoin or a three-minute
    // offline restart. The panel is mains-powered, so the saving bought nothing.
    static bool psOff = false;
    if (!psOff && esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK) {
      psOff = true;
      ESP_LOGI(TAG, "Wi-Fi power save off: the station answers every beacon");
    }

    // Ask the interface rather than trusting the event: the IP event handler was
    // seen to never run on this board, which left the UI saying "can't join" and
    // the HTTP server never started, while the console showed the address being
    // assigned. A poll cannot miss it.
    static bool s_hadIp = false;
    // Once per boot: the address of the settings page, shown for a few seconds
    // after the board joins. Somebody setting it up elsewhere should not have to
    // find the router's client list to reach the page.
    static bool s_urlShown = false;
    static std::string s_url;
    static TickType_t s_urlUntil = 0;
    esp_netif_t* staNetif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ipInfo = {};
    const bool haveIp = staNetif != nullptr &&
        esp_netif_get_ip_info(staNetif, &ipInfo) == ESP_OK && ipInfo.ip.addr != 0;
    if (haveIp != s_hadIp) {
      s_hadIp = haveIp;
      s_net = haveIp ? ui::Net::Online : ui::Net::Connecting;
      if (haveIp) {
        s_joinFails = 0;
        s_joinReason = 0;
        const std::string host = settingsHostUrl();
        const std::string ip = settingsIpText();
        ui::setAddress(host, ip);
        if (!s_urlShown) {
          s_urlShown = true;
          s_url = host.empty() ? ip : host;
          s_urlUntil = tick + pdMS_TO_TICKS(12000);
        }
      } else {
        ui::setAddress("", "");
      }
    }

    const ui::Net net = s_net;
    static ui::Net lastNet = ui::Net::Connecting;
    if (net != lastNet) {
      ESP_LOGI(TAG, "net -> %d", static_cast<int>(net));
      lastNet = net;
    }
    feed::pause(net != ui::Net::Online);

    if (net == ui::Net::Online && !s_webUp && !s_webStarting &&
        tick >= s_webRetryAt.load()) {
      s_webStarting = true;
      xTaskCreate(webStartTask, "web_start", 8192, nullptr, 5, nullptr);
    } else if (net != ui::Net::Online && s_webUp) {
      if (web.stop() == ESP_OK) {
        s_webUp = false;
      } else {
        ESP_LOGW(TAG, "web server did not stop; the portal may not get port 80");
      }
    }

    // On the 4" board the RGB panel and SmartConfig compete for the same memory
    // bandwidth, and when the app's closing packet is missed the sniffer keeps
    // running: the join then fails ("no AP found") and the panel stays black. Once
    // credentials exist, end provisioning and join, once.
    //
    // The 7" boards provision over the access point, which is the same flag that
    // tells WiFiManager not to start SmartConfig at all, so stopping it there only
    // logged "smartconfig never started" on every boot.
    static bool provisioningDone = false;
    if (!provisioningDone && net != ui::Net::Online) {
      wifi_config_t sta = {};
      if (esp_wifi_get_config(WIFI_IF_STA, &sta) == ESP_OK && sta.sta.ssid[0] != '\0') {
        if constexpr (board::kWifiPortal) {
          ESP_LOGW(TAG, "credentials present: joining");
        } else {
          ESP_LOGW(TAG, "credentials present: ending SmartConfig and joining");
          esp_smartconfig_stop();
        }
        esp_wifi_connect();
        provisioningDone = true;
      }
    }

    // The driver does not re-arm itself after the AP defers an association: it
    // answers "Association refused temporarily, comeback 1101 TU", the station
    // drops to init and then sits there for ever - measured as 57 s of silence
    // with no retry and no address. Ask again, no faster than the AP's comeback
    // time, until it takes or the offline restart gives up.
    // Only while the station is not associated: esp_wifi_connect() from a
    // connected station tears the association down and starts again, and asking
    // every two seconds meant DHCP never had time to finish. The radio's own view
    // is the only honest test - net is still Connecting between association and
    // the address, which is exactly when the nudge must keep quiet.
    wifi_ap_record_t ap = {};
    const bool associated = esp_wifi_sta_get_ap_info(&ap) == ESP_OK;
    static TickType_t lastKick = 0;
    if (net == ui::Net::Connecting && !associated && !WiFiManager::portalActive() &&
        tick - lastKick > pdMS_TO_TICKS(2000)) {
      lastKick = tick;
      esp_wifi_connect();
    }

    if (net == ui::Net::Online) {
      lastOnline = tick;
    } else if (net == ui::Net::Connecting && tick - lastOnline > kOfflineRestart) {
      // Not while the setup access point is up: a restart would drop the AP in
      // the middle of someone typing their password, and it would come back
      // thirty seconds later, on and off forever.
      if (WiFiManager::portalActive()) {
        lastOnline = tick;
      } else {
        ESP_LOGE(TAG, "offline for 3 min, restarting");
        display::prepareReboot();
        esp_restart();
      }
    }

    if (otaPending && net == ui::Net::Online) {
      ESP_LOGI(TAG, "OTA image verified (got IP), cancelling rollback");
      esp_ota_mark_app_valid_cancel_rollback();
      otaPending = false;
    } else if (otaPending && tick > kOtaVerifyTimeout) {
      ESP_LOGE(TAG, "no IP within 120 s of OTA boot, rolling back");
      display::prepareReboot();
      esp_ota_mark_app_invalid_rollback_and_reboot();
    }

    bool pressed = false;
    if constexpr (board::kHasBootKey) pressed = gpio_get_level(board::kBootKey) == 0;
    if (pressed && !wasPressed) pressStart = tick;
    wasPressed = pressed;
    if (pressed && pressStart < kResetWindow && tick - pressStart >= kResetHold) {
      ui::setNet(net, "Wi-Fi reset");
      vTaskDelay(pdMS_TO_TICKS(500));  // let the message draw
      ESP_LOGW(TAG, "BOOT held 3 s: clearing Wi-Fi credentials");
      wifi.clear();  // reboots
    }

    const bool portal = WiFiManager::portalActive();
    const int reason = s_joinReason.load();
    const int fails = s_joinFails.load();
    // "Can't join" is a verdict, so it needs evidence: a reason that will not
    // improve, or 45 s of trying. Until then the panel says what the last
    // attempt was told, and the arc keeps turning.
    const bool giveUp = fails > 0 && (joinIsHopeless(reason) || tick - lastOnline > pdMS_TO_TICKS(45000));
    // The 7" boards have no BOOT key and, while a stale network is stored, no
    // setup access point either: the two-tap reset on the panel is the way back
    // in, and it is reachable with the network down.
    const char* retryHint =
        board::kHasBootKey ? "Hold BOOT for 3 s to set it up again." : "Tap the gear, then Reset Wi-Fi.";

    if (net == ui::Net::Unprovisioned) {
      ui::setNet(net, board::kWifiPortal ? "Wi-Fi setup: join \"adsb-setup\"" : "Set up Wi-Fi with the ESP-Touch app (v2)");
    } else if (net == ui::Net::Connecting && portal) {
      // The portal only comes up with no network stored; the instruction is the
      // same whether the board is new or has just been reset.
      ui::setNet(net, "Wi-Fi setup: join \"adsb-setup\"");
    } else if (net == ui::Net::Connecting && giveUp) {
      ui::setNet(net, "Can't join Wi-Fi: " + joinReasonText(reason) + "\n" + retryHint);
    } else if (net == ui::Net::Connecting && fails > 0) {
      // Still trying: this is the last attempt's reason, not a verdict.
      ui::setNet(net, "Joining Wi-Fi...\n" + joinReasonText(reason));
    } else if (net == ui::Net::Connecting) {
      ui::setNet(net, "Joining Wi-Fi...");
    } else if (!s_url.empty() && static_cast<int32_t>(s_urlUntil - tick) > 0) {
      ui::setNet(net, "Wi-Fi connected\n" + s_url);
    } else {
      ui::setNet(net, "");
    }
    ui::setBusy(net == ui::Net::Connecting && !portal && !giveUp);
    vTaskDelay(pdMS_TO_TICKS(50));
  }
}
