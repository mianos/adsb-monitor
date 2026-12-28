#include "Ctl.h"

#include <string>

#include "MqttClient.h"
#include "esp_log.h"

// Defined in main.cpp; the control client is built in app_main and may still
// be null early in boot.
extern MqttClient* g_mqttCtl;

CtlStatus ctlPublish(const std::string& cmd) {
  const char* topic = nullptr;
  std::string payload;
  if (cmd == "light_on") {
    topic = "cmnd/officelight/POWER";
    payload = "ON";
  } else if (cmd == "light_off") {
    topic = "cmnd/officelight/POWER";
    payload = "OFF";
  } else if (cmd == "desk_on") {
    topic = "cmnd/zigbridge/ZbSend";
    payload = R"({"Device":"0xB6FC","Send":{"Power":"On"}})";
  } else if (cmd == "desk_off") {
    topic = "cmnd/zigbridge/ZbSend";
    payload = R"({"Device":"0xB6FC","Send":{"Power":"Off"}})";
  } else if (cmd == "blind_up") {
    topic = "cmnd/zigbridge/ZbSend";
    payload = R"({"Device":"0x5149","Write":{"EF00/0401":0}})";
  } else if (cmd == "blind_stop") {
    topic = "cmnd/zigbridge/ZbSend";
    payload = R"({"Device":"0x5149","Write":{"EF00/0401":1}})";
  } else if (cmd == "blind_down") {
    topic = "cmnd/zigbridge/ZbSend";
    payload = R"({"Device":"0x5149","Write":{"EF00/0401":2}})";
  } else {
    return CtlStatus::kUnknownCmd;
  }

  if (g_mqttCtl == nullptr) return CtlStatus::kMqttNotReady;
  g_mqttCtl->publish(topic, payload);
  ESP_LOGI("ctl", "%s -> %s", cmd.c_str(), topic);
  return CtlStatus::kOk;
}