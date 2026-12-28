#include "WebApi.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <string>

#include "Board.h"
#include "CoastRuntime.h"
#include "Ctl.h"
#include "Display.h"
#include "Feed.h"
#include "Glyphs.h"
#include "LogBuffer.h"
#include "MqttClient.h"
#include "Ui.h"
#include "WebPage.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"

namespace {

constexpr char TAG[] = "webapi";
constexpr int kMaxConfigBody = 4 * 1024;
// All settings persist as one NVS string, capped at 4000 bytes.
constexpr size_t kMaxProviders = 2500;

esp_err_t send_json(httpd_req_t* req, const JsonWrapper& json) {
  httpd_resp_set_type(req, "application/json");
  std::string out = json.ToString();
  return httpd_resp_sendstr(req, out.c_str());
}

std::string currentHostname() {
  const char* name = nullptr;
  esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  if (sta) esp_netif_get_hostname(sta, &name);
  return name ? name : "";
}

bool validHostname(const std::string& h) {
  if (h.empty() || h.size() > 32 || h.front() == '-' || h.back() == '-') return false;
  for (char c : h) {
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-')) return false;
  }
  return true;
}

const char* resetReasonName(esp_reset_reason_t r) {
  switch (r) {
    case ESP_RST_POWERON: return "poweron";
    case ESP_RST_SW: return "sw";
    case ESP_RST_PANIC: return "panic";
    case ESP_RST_INT_WDT: return "int_wdt";
    case ESP_RST_TASK_WDT: return "task_wdt";
    case ESP_RST_WDT: return "wdt";
    case ESP_RST_BROWNOUT: return "brownout";
    case ESP_RST_DEEPSLEEP: return "deepsleep";
    default: return "other";
  }
}

void putLe(uint8_t* at, uint32_t v, int bytes) {
  for (int i = 0; i < bytes; ++i) at[i] = static_cast<uint8_t>(v >> (8 * i));
}

void restartSoon() {
  vTaskDelay(pdMS_TO_TICKS(500));  // let the response flush
  display::prepareReboot();
  esp_restart();
}

}  // namespace

std::string settingsHostUrl() {
  const std::string name = currentHostname();
  return name.empty() ? std::string() : "http://" + name + ".local";
}

std::string settingsIpText() {
  esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  esp_netif_ip_info_t info = {};
  char text[16] = {};
  if (sta == nullptr || esp_netif_get_ip_info(sta, &info) != ESP_OK || info.ip.addr == 0) return {};
  if (esp_ip4addr_ntoa(&info.ip, text, sizeof text) == nullptr) return {};
  return "http://" + std::string(text);
}

esp_err_t WebApi::start() {
  esp_err_t r = WebServer::start();
  if (r != ESP_OK) return r;

  const httpd_uri_t routes[] = {
      {.uri = "/firmware", .method = HTTP_POST, .handler = firmware_post_handler, .user_ctx = this},
      {.uri = "/log", .method = HTTP_GET, .handler = log_get_handler, .user_ctx = this},
      {.uri = "/", .method = HTTP_GET, .handler = page_get_handler, .user_ctx = this},
      {.uri = "/config", .method = HTTP_GET, .handler = config_get_handler, .user_ctx = this},
      {.uri = "/config", .method = HTTP_POST, .handler = config_post_handler, .user_ctx = this},
      {.uri = "/aircraft", .method = HTTP_GET, .handler = aircraft_get_handler, .user_ctx = this},
      {.uri = "/reboot", .method = HTTP_POST, .handler = reboot_post_handler, .user_ctx = this},
      {.uri = "/brightness", .method = HTTP_POST, .handler = brightness_post_handler, .user_ctx = this},
      {.uri = "/screenshot", .method = HTTP_GET, .handler = screenshot_get_handler, .user_ctx = this},
      {.uri = "/glyphs.bin", .method = HTTP_GET, .handler = glyphs_get_handler, .user_ctx = this},
      {.uri = "/glyphs.bin", .method = HTTP_POST, .handler = glyphs_post_handler, .user_ctx = this},
      {.uri = "/coast.bin", .method = HTTP_GET, .handler = coast_get_handler, .user_ctx = this},
      {.uri = "/ctl", .method = HTTP_POST, .handler = ctl_post_handler, .user_ctx = this},
  };
  for (const httpd_uri_t& uri : routes) {
    r = httpd_register_uri_handler(server, &uri);
    if (r != ESP_OK) {
      ESP_LOGE(TAG, "register %s: %s", uri.uri, esp_err_to_name(r));
      return r;
    }
  }
  return ESP_OK;
}

void WebApi::populate_healthz_fields(WebContext*, JsonWrapper& json) {
  const esp_app_desc_t* desc = esp_app_get_description();
  json.AddItem("version", std::string(desc->version));
  json.AddItem("partition", std::string(esp_ota_get_running_partition()->label));
  // The address itself, so the page can show it on a network with no DNS name.
  esp_netif_t* sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
  esp_netif_ip_info_t ipInfo = {};
  char ipText[16] = {};
  if (sta && esp_netif_get_ip_info(sta, &ipInfo) == ESP_OK && ipInfo.ip.addr != 0 &&
      esp_ip4addr_ntoa(&ipInfo.ip, ipText, sizeof ipText) != nullptr) {
    json.AddItem("ip", std::string(ipText));
  }
  json.AddItem("uptime_s", static_cast<int>(esp_timer_get_time() / 1000000));
  json.AddItem("heap_free", static_cast<int>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL)));
  json.AddItem("heap_min", static_cast<int>(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL)));
  json.AddItem("heap_largest", static_cast<int>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL)));
  json.AddItem("psram_free", static_cast<int>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM)));
  json.AddItem("reset_reason", std::string(resetReasonName(esp_reset_reason())));
  json.AddItem("aircraft", static_cast<int>(feed::latest()->aircraft.size()));
  json.AddItem("landmarks", glyphs::count());
  json.AddItem("glyph_px", glyphs::kPx);
  json.AddItem("glyph_max_px", glyphs::kMaxPx);
  json.AddItem("provider", feed::provider());
  json.AddItem("feed_error", feed::lastError());
  const feed::Status fs = feed::status();
  json.AddItem("http_status", fs.httpStatus);
  json.AddItem("fetch_ms", fs.fetchMs);
  json.AddItem("wire_bytes", fs.wireBytes);
  json.AddItem("json_bytes", fs.jsonBytes);
  json.AddItem("last_ok_age_s",
               fs.lastOkUs ? static_cast<int>((esp_timer_get_time() - fs.lastOkUs) / 1000000) : -1);
  if (!fs.rateLimit.empty()) json.AddItem("ratelimit_limit", fs.rateLimit);
  if (fs.rateRemaining >= 0) json.AddItem("ratelimit_remaining", fs.rateRemaining);
  if (fs.retryAfterS >= 0) json.AddItem("retry_after_s", fs.retryAfterS);
  // Lowest free stack ever seen on the main loop's task, in bytes.
  if (TaskHandle_t main = xTaskGetHandle("main")) {
    json.AddItem("main_stack_min_free", static_cast<int>(uxTaskGetStackHighWaterMark(main)));
  }
  if (TaskHandle_t lvgl = xTaskGetHandle("lvgl")) {
    json.AddItem("lvgl_stack_min_free", static_cast<int>(uxTaskGetStackHighWaterMark(lvgl)));
  }
  // OTA receive and image verification run on this task.
  if (TaskHandle_t httpd = xTaskGetHandle("httpd")) {
    json.AddItem("httpd_stack_min_free", static_cast<int>(uxTaskGetStackHighWaterMark(httpd)));
  }
  json.AddItem("lvgl_slowest_ms", static_cast<int>(display::takeSlowestMs()));
}

// Raw .bin body streamed into the inactive OTA slot, which becomes the next boot
// partition, then reboot.
esp_err_t WebApi::firmware_post_handler(httpd_req_t* req) {
  const esp_partition_t* target = esp_ota_get_next_update_partition(nullptr);
  if (!target) return sendJsonError(req, 500, "no OTA partition available");
  if (req->content_len <= 0) return sendJsonError(req, 400, "empty body (POST the .bin)");
  if (static_cast<size_t>(req->content_len) > target->size)
    return sendJsonError(req, 413, "image larger than the OTA partition");

  ESP_LOGW(TAG, "OTA: %d bytes -> %s", req->content_len, target->label);

  esp_ota_handle_t handle = 0;
  esp_err_t err = esp_ota_begin(target, req->content_len, &handle);
  if (err != ESP_OK) return sendJsonError(req, 500, esp_err_to_name(err));

  char buf[1024];
  int remaining = req->content_len;
  while (remaining > 0) {
    const int got = httpd_req_recv(req, buf, std::min<int>(remaining, sizeof buf));
    if (got == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (got <= 0) {
      esp_ota_abort(handle);
      return sendJsonError(req, 400, "upload aborted");
    }
    err = esp_ota_write(handle, buf, got);
    if (err != ESP_OK) {
      esp_ota_abort(handle);
      return sendJsonError(req, 500, esp_err_to_name(err));
    }
    remaining -= got;
  }

  err = esp_ota_end(handle);
  if (err != ESP_OK) return sendJsonError(req, 500, esp_err_to_name(err));
  err = esp_ota_set_boot_partition(target);
  if (err != ESP_OK) return sendJsonError(req, 500, esp_err_to_name(err));

  JsonWrapper resp;
  resp.AddItem("status", std::string("ok, rebooting"));
  resp.AddItem("partition", std::string(target->label));
  esp_err_t r = send_json(req, resp);
  ESP_LOGW(TAG, "OTA complete, rebooting into %s (httpd stack min free %u)", target->label,
           static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)));
  vTaskDelay(pdMS_TO_TICKS(500));  // let the response flush
  esp_restart();
  return r;
}

// The slider posts here while it is dragged: applying through the settings hook
// gives the panel the new level at once, without the whole config round trip (and
// without the hostname change that can restart the board).
esp_err_t WebApi::brightness_post_handler(httpd_req_t* req) {
  auto* self = static_cast<WebApi*>(req->user_ctx);
  char body[96] = {};
  const int len = httpd_req_recv(req, body, sizeof body - 1);
  if (len <= 0) return sendJsonError(req, 400, "empty body");
  cJSON* root = cJSON_ParseWithLength(body, len);
  if (root == nullptr) return sendJsonError(req, 400, "bad json");
  const cJSON* item = cJSON_GetObjectItemCaseSensitive(root, "brightness");
  const int value = cJSON_IsNumber(item) ? item->valueint : -1;
  cJSON_Delete(root);
  if (value < 1 || value > 100) return sendJsonError(req, 400, "brightness must be 1-100");
  JsonWrapper change;
  change.AddItem("brightness", value);
  self->settings_.loadFromJson(change);
  self->settings_.save();
  JsonWrapper resp;
  resp.AddItem("brightness", value);
  return send_json(req, resp);
}

// The landmark set, as the page packed it. Read back so the editor opens with
// what the panel is actually drawing, masks included.
esp_err_t WebApi::glyphs_get_handler(httpd_req_t* req) {
  const uint8_t* blob = glyphs::blob();
  const size_t len = glyphs::blobLen();
  if (blob == nullptr || len == 0) return sendJsonError(req, 404, "no landmarks stored");
  httpd_resp_set_type(req, "application/octet-stream");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char*>(blob), len);
}

// Replaces the whole set. Validated and drawn before the reply, so the page can
// say whether the panel took it; `stored` is false when it is in RAM only.
esp_err_t WebApi::glyphs_post_handler(httpd_req_t* req) {
  constexpr int kMaxBody = 16 * 1024;
  if (req->content_len <= 0 || req->content_len > kMaxBody) {
    return sendJsonError(req, 413, "landmark set must be 1-16384 bytes");
  }
  auto* body = static_cast<uint8_t*>(heap_caps_malloc(static_cast<size_t>(req->content_len), MALLOC_CAP_SPIRAM));
  if (body == nullptr) return sendJsonError(req, 500, "no memory for the upload");
  int got = 0;
  while (got < req->content_len) {
    const int n = httpd_req_recv(req, reinterpret_cast<char*>(body) + got, req->content_len - got);
    if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (n <= 0) {
      heap_caps_free(body);
      return sendJsonError(req, 400, "upload aborted");
    }
    got += n;
  }
  const bool adopted = glyphs::adopt(body, static_cast<size_t>(got));
  const bool kept = adopted && glyphs::persist(body, static_cast<size_t>(got));
  heap_caps_free(body);
  if (!adopted) return sendJsonError(req, 400, "not a landmark set: check magic, length and crc");
  ui::refreshGlyphs();
  ESP_LOGW(TAG, "landmarks: %d from the page, %d bytes, %s", glyphs::count(), got,
           kept ? "stored" : "RAM only");
  JsonWrapper resp;
  resp.AddItem("count", glyphs::count());
  resp.AddItem("bytes", got);
  resp.AddItem("stored", kept);
  return send_json(req, resp);
}

// The coastline the scope is drawing, for the page to draw the landmarks over.
esp_err_t WebApi::coast_get_handler(httpd_req_t* req) {
  const uint8_t* blob = nullptr;
  size_t len = 0;
  if (!coast::blob(&blob, &len) || blob == nullptr || len == 0) {
    return sendJsonError(req, 404, "no coastline available");
  }
  httpd_resp_set_type(req, "application/octet-stream");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char*>(blob), len);
}

esp_err_t WebApi::log_get_handler(httpd_req_t* req) {
  httpd_resp_set_type(req, "text/plain");
  char query[16] = {};
  httpd_req_get_url_query_str(req, query, sizeof query);
  std::string log = std::string(query).starts_with("prev") ? LogBuffer::previousBoot() : LogBuffer::snapshot();
  return httpd_resp_send(req, log.data(), log.size());
}

esp_err_t WebApi::page_get_handler(httpd_req_t* req) {
  httpd_resp_set_type(req, "text/html");
  // A browser that keeps the page from an earlier firmware keeps its form too,
  // which is how a setting added since can look missing.
  httpd_resp_set_hdr(req, "Cache-Control", "no-store, must-revalidate");
  return httpd_resp_send(req, kSettingsPage, HTTPD_RESP_USE_STRLEN);
}

esp_err_t WebApi::config_get_handler(httpd_req_t* req) {
  auto* self = static_cast<WebApi*>(req->user_ctx);
  JsonWrapper resp = self->settings_.toJson();
  char map[128];
  snprintf(map, sizeof map, "%s, %d lines, %.5f,%.5f", coast::source(), coast::lines,
           coast::homeLat, coast::homeLon);
  resp.AddItem("map", map);
  resp.AddItem("hostname", currentHostname());
  const std::string url = settingsHostUrl().empty() ? settingsIpText() : settingsHostUrl();
  if (!url.empty()) resp.AddItem("url", url);
  return send_json(req, resp);
}

// Applies any subset of the settings keys and persists. Everything takes effect
// via onChange hooks in main.cpp, except a hostname change, which restarts (the
// hostname is only sent to DHCP when the lease is taken).
esp_err_t WebApi::config_post_handler(httpd_req_t* req) {
  auto* self = static_cast<WebApi*>(req->user_ctx);
  Settings& settings = self->settings_;
  if (req->content_len <= 0 || req->content_len > kMaxConfigBody) {
    return sendJsonError(req, 400, "body must be 1-4096 bytes of JSON");
  }
  std::string body(req->content_len, '\0');
  for (int got = 0; got < req->content_len;) {
    const int n = httpd_req_recv(req, body.data() + got, req->content_len - got);
    if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (n <= 0) return sendJsonError(req, 400, "upload aborted");
    got += n;
  }
  JsonWrapper json = JsonWrapper::Parse(body);
  if (json.Empty()) return sendJsonError(req, 400, "invalid JSON");

  std::string hostname;
  const bool hostnameChanged = json.GetField("hostname", hostname) && hostname != currentHostname();
  if (hostnameChanged && !validHostname(hostname)) {
    return sendJsonError(req, 400, "hostname: 1-32 letters, digits or '-', not starting/ending with '-'");
  }
  // Check the provider pair as it will be after this update, so a bad table or
  // unknown name is refused rather than leaving the radar without a feed.
  std::string provider = settings.provider, providers = settings.providers;
  const bool providerSent = json.GetField("provider", provider);
  const bool providersSent = json.GetField("providers", providers);
  if (providers.size() > kMaxProviders) {
    return sendJsonError(req, 400, "providers: at most 2500 bytes");
  }
  feed::Config probe;
  std::string error;
  if ((providerSent || providersSent) && !feed::parseProvider(providers, provider, probe, error)) {
    return sendJsonError(req, 400, error);
  }

  if (hostnameChanged) static_cast<WifiWebContext*>(self->webContext)->wifiManager->configSetHostName(hostname);

  settings.loadFromJson(json);
  settings.save();
  settings.log();

  JsonWrapper resp = settings.toJson();
  resp.AddItem("hostname", hostnameChanged ? hostname : currentHostname());
  resp.AddItem("rebooting", hostnameChanged);
  esp_err_t r = send_json(req, resp);
  if (hostnameChanged) {
    ESP_LOGW(TAG, "hostname changed, restarting");
    restartSoon();
  }
  return r;
}

// JsonWrapper has no arrays, so this one is built with cJSON directly.
esp_err_t WebApi::aircraft_get_handler(httpd_req_t* req) {
  auto snap = feed::latest();
  cJSON* root = cJSON_CreateObject();
  cJSON_AddNumberToObject(root, "age_s",
                          snap->fetchedUs ? (esp_timer_get_time() - snap->fetchedUs) / 1000000.0 : -1);
  cJSON* list = cJSON_AddArrayToObject(root, "aircraft");
  for (const Aircraft& a : snap->aircraft) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "hex", a.hex.c_str());
    cJSON_AddStringToObject(o, "flight", a.flight.c_str());
    cJSON_AddStringToObject(o, "reg", a.reg.c_str());
    cJSON_AddStringToObject(o, "type", a.type.c_str());
    if (a.onGround) {
      cJSON_AddStringToObject(o, "alt_ft", "ground");
    } else if (a.hasAlt) {
      cJSON_AddNumberToObject(o, "alt_ft", a.altFt);
    }
    if (a.gsKt >= 0) cJSON_AddNumberToObject(o, "gs_kt", a.gsKt);
    if (a.hasTrack) cJSON_AddNumberToObject(o, "track", a.track);
    cJSON_AddNumberToObject(o, "dist_nm", std::round(a.distNm * 10) / 10);
    cJSON_AddNumberToObject(o, "bearing", std::round(a.bearing));
    cJSON_AddItemToArray(list, o);
  }
  char* out = cJSON_PrintUnformatted(root);
  cJSON_Delete(root);
  if (!out) return sendJsonError(req, 500, "out of memory");
  httpd_resp_set_type(req, "application/json");
  esp_err_t r = httpd_resp_sendstr(req, out);
  cJSON_free(out);
  return r;
}

// The screen as a 24-bit BMP. LVGL's own heap is too small for a frame, so it
// renders into a PSRAM buffer.
esp_err_t WebApi::screenshot_get_handler(httpd_req_t* req) {
  const int32_t width = board::kWidth, height = board::kHeight;
  const uint32_t stride = lv_draw_buf_width_to_stride(width, LV_COLOR_FORMAT_RGB565);
  const uint32_t size = stride * height;
  auto* pixels = static_cast<uint8_t*>(heap_caps_aligned_alloc(LV_DRAW_BUF_ALIGN, size, MALLOC_CAP_SPIRAM));
  if (!pixels) return sendJsonError(req, 500, "no memory for a frame");
  lv_draw_buf_t buf;
  lv_draw_buf_init(&buf, width, height, LV_COLOR_FORMAT_RGB565, stride, pixels, size);
  if (!display::snapshot(&buf)) {
    heap_caps_free(pixels);
    return sendJsonError(req, 500, "snapshot failed");
  }

  const uint32_t rowBytes = (width * 3 + 3) & ~3u;
  uint8_t header[54] = {'B', 'M'};
  putLe(header + 2, sizeof header + rowBytes * height, 4);
  putLe(header + 10, sizeof header, 4);
  putLe(header + 14, 40, 4);
  putLe(header + 18, width, 4);
  putLe(header + 22, height, 4);  // positive: rows run bottom-up
  putLe(header + 26, 1, 2);
  putLe(header + 28, 24, 2);
  httpd_resp_set_type(req, "image/bmp");
  esp_err_t r = httpd_resp_send_chunk(req, reinterpret_cast<const char*>(header), sizeof header);
  std::string row(rowBytes, '\0');
  for (int32_t y = height - 1; y >= 0 && r == ESP_OK; --y) {
    const auto* src = reinterpret_cast<const uint16_t*>(pixels + y * buf.header.stride);
    for (int32_t x = 0; x < width; ++x) {
      const uint16_t p = src[x];
      row[x * 3] = static_cast<char>((p & 0x1f) * 255 / 31);
      row[x * 3 + 1] = static_cast<char>(((p >> 5) & 0x3f) * 255 / 63);
      row[x * 3 + 2] = static_cast<char>((p >> 11) * 255 / 31);
    }
    r = httpd_resp_send_chunk(req, row.data(), rowBytes);
  }
  heap_caps_free(pixels);
  if (r == ESP_OK) r = httpd_resp_send_chunk(req, nullptr, 0);
  return r;
}

esp_err_t WebApi::reboot_post_handler(httpd_req_t* req) {
  JsonWrapper resp;
  resp.AddItem("status", std::string("rebooting"));
  esp_err_t r = send_json(req, resp);
  ESP_LOGW(TAG, "restart requested over HTTP");
  restartSoon();
  return r;
}

// Interim blinds/lights control menu. Publishes the same commands the bedroom
// panel uses: the office light (Tasmota), the zigbridge desk light, and the
// zigbridge blinds (momentary up/stop/down). The client is built in app_main; if
// it is not up yet the command is refused rather than silently dropped.
esp_err_t WebApi::ctl_post_handler(httpd_req_t* req) {
  char query[48] = {};
  httpd_req_get_url_query_str(req, query, sizeof query);
  const std::string q(query);
  std::string cmd;
  const std::string key = "cmd=";
  const size_t pos = q.find(key);
  if (pos != std::string::npos) {
    cmd = q.substr(pos + key.size());
    const size_t amp = cmd.find('&');
    if (amp != std::string::npos) cmd = cmd.substr(0, amp);
  }

  // Command -> MQTT mapping lives in Ctl.cpp so the on-panel control menu and
  // this endpoint publish byte-identical payloads.
  switch (ctlPublish(cmd)) {
    case CtlStatus::kUnknownCmd: return sendJsonError(req, 400, "unknown cmd");
    case CtlStatus::kMqttNotReady: return sendJsonError(req, 503, "mqtt not ready");
    case CtlStatus::kOk: break;
  }

  JsonWrapper resp;
  resp.AddItem("ok", true);
  resp.AddItem("cmd", cmd);
  return send_json(req, resp);
}
