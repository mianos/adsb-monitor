#pragma once

#include <string>

// Blinds/lights commands shared by the web /ctl endpoint and the on-panel
// control menu, so both send byte-identical MQTT payloads.
enum class CtlStatus {
  kOk,
  kUnknownCmd,
  kMqttNotReady,
};

// Publishes the command on the control MQTT client (g_mqttCtl, built in
// app_main). Fire-and-forget: MqttClient::publish queues the message and a
// dedicated task does the blocking publish, so this is safe to call from the
// LVGL task. Returns kMqttNotReady when the client is not up yet.
CtlStatus ctlPublish(const std::string& cmd);