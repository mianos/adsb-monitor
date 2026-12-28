#pragma once
#include "Settings.h"
#include "WifiWebServer.h"

// mianesp's WebServer (GET /healthz, POST /reset, POST /set_hostname) plus
//   POST /firmware   OTA: curl --data-binary @build/adsb-monitor.bin http://adsb.mianos.com/firmware
//   GET  /log        recent ESP_LOG output; ?prev for the previous boot's tail
//   GET  /           settings page
//   GET/POST /config settings as JSON (plus "hostname"); POST applies any subset
//   GET  /aircraft   the aircraft currently shown, nearest first
//   GET/POST /glyphs.bin  the landmark set the page edits; POST replaces it
//   GET  /coast.bin  the coastline blob, for the landmark editor's map
//   POST /reboot     plain restart (mianesp's /reset also clears Wi-Fi)
// Where the settings page answers once the station has a lease: "http://<name>.local"
// (empty when there is no hostname) and the IPv4 address (empty before DHCP).
// main.cpp puts them on the panel; /config hands them to scripts.
std::string settingsHostUrl();
std::string settingsIpText();

class WebApi : public WifiWebServer {
 public:
  WebApi(WifiWebContext* ctx, Settings& settings) : WifiWebServer(ctx), settings_(settings) {}

  esp_err_t start() override;

 protected:
  void populate_healthz_fields(WebContext* ctx, JsonWrapper& json) override;

 private:
  static esp_err_t firmware_post_handler(httpd_req_t* req);
  static esp_err_t log_get_handler(httpd_req_t* req);
  static esp_err_t page_get_handler(httpd_req_t* req);
  static esp_err_t config_get_handler(httpd_req_t* req);
  static esp_err_t config_post_handler(httpd_req_t* req);
  static esp_err_t aircraft_get_handler(httpd_req_t* req);
  static esp_err_t glyphs_get_handler(httpd_req_t* req);
  static esp_err_t glyphs_post_handler(httpd_req_t* req);
  static esp_err_t coast_get_handler(httpd_req_t* req);
  static esp_err_t reboot_post_handler(httpd_req_t* req);
  static esp_err_t screenshot_get_handler(httpd_req_t* req);
  static esp_err_t brightness_post_handler(httpd_req_t* req);
  static esp_err_t ctl_post_handler(httpd_req_t* req);

  Settings& settings_;
};
