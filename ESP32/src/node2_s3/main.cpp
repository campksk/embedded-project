#include <Arduino.h>
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <ArduinoOTA.h>
#include <esp_ota_ops.h>
#include <esp_partition.h>
#include <cstring>
#include <OneWire.h>
#include <DallasTemperature.h>
#include "protocol.h"
#include "remote_ota.h"
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

extern uint8_t gatewayMAC[];
QueueHandle_t otaNodeQueue = nullptr;
remoteota::Pending otaPending;

#ifndef WIFI_SSID
#define WIFI_SSID "YOUR_WIFI_SSID"
#endif

#ifndef WIFI_PASS
#define WIFI_PASS "YOUR_WIFI_PASSWORD"
#endif
#ifndef OTA_PASSWORD
#define OTA_PASSWORD ""
#endif

// Change to E6-v2 for the OTA demonstration, then build again.
constexpr const char* NODE2_FW_VERSION = "E6-v1";

// Serial fallback still requires physically disconnecting pump power.
// Remote session is accepted only after a signed fresh challenge response.
void enterOtaMaintenance(const remoteota::Packet* session = nullptr) {
  if (std::strlen(OTA_PASSWORD) < 12) {
    Serial.println("[OTA] Set OTA_PASSWORD (at least 12 characters) in ESP32/.env first");
    return;
  }
  const esp_partition_t* slot0 = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_0, nullptr);
  const esp_partition_t* slot1 = esp_partition_find_first(
      ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_APP_OTA_1, nullptr);
  const esp_partition_t* otaData = esp_partition_find_first(
      ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, nullptr);
  if (!slot0 || !slot1 || !otaData || !esp_ota_get_next_update_partition(nullptr)) {
    Serial.println("[OTA] No compatible OTA partition table; USB flash required");
    return;
  }
  Serial.println("[OTA] Maintenance: sensor telemetry paused");
  esp_now_deinit();
  WiFi.mode(WIFI_STA);
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  const uint32_t start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000UL) delay(100);
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[OTA] Wi-Fi failed; restarting normal mode");
    ESP.restart();
    return;
  }
  // ESP-NOW was deinitialized before associating. Re-create the peer on
  // the connected AP channel so READY messages can return to the Gateway.
  bool reportReady = false;
  if (session && esp_now_init() == ESP_OK) {
    esp_now_peer_info_t peer = {};
    memcpy(peer.peer_addr, gatewayMAC, 6); peer.channel = 0; peer.encrypt = false;
    reportReady = esp_now_add_peer(&peer) == ESP_OK;
    if (!reportReady) Serial.println("[OTA] READY reporting unavailable; use mDNS or Serial IP");
  }
  ArduinoOTA.setHostname("smartchili-node2");
  ArduinoOTA.setPort(3232);
  ArduinoOTA.setPassword(OTA_PASSWORD);
  ArduinoOTA.setRebootOnSuccess(true);
  ArduinoOTA.onStart([]() { Serial.println("[OTA] START"); });
  ArduinoOTA.onEnd([]() { Serial.println("[OTA] SUCCESS; rebooting"); });
  ArduinoOTA.onError([](ota_error_t error) {
    Serial.printf("[OTA] ERROR %u\n", static_cast<unsigned>(error));
  });
  ArduinoOTA.begin();
  Serial.printf("[OTA] READY IP: %s | Firmware: %s\n",
                WiFi.localIP().toString().c_str(), NODE2_FW_VERSION);
  Serial.println("[OTA] 5-minute maintenance window; press r to cancel");
  const uint32_t readyAt = millis();
  uint32_t readySeq = 0, lastReady = 0;
  // handle() may block during the transfer; never interrupt it mid-flash.
  while (millis() - readyAt < 300000UL && WiFi.status() == WL_CONNECTED) {
    if (Serial.available() && Serial.read() == 'r') break;
    const uint32_t now = millis();
    if (reportReady && (!readySeq || now - lastReady >= 1000)) {
      auto p = remoteota::make(remoteota::READY, session->request, session->challenge);
      const IPAddress ip = WiFi.localIP();
      for (size_t i = 0; i < 4; ++i) p.ip[i] = ip[i];
      p.sequence = ++readySeq;
      snprintf(p.firmware, sizeof(p.firmware), "%s", NODE2_FW_VERSION);
      if (remoteota::sign(p)) esp_now_send(gatewayMAC, reinterpret_cast<const uint8_t*>(&p), sizeof(p));
      lastReady = now;
    }
    ArduinoOTA.handle();
    delay(10);
  }
  ArduinoOTA.end();
  Serial.println("[OTA] Maintenance ended; restarting normal mode");
  ESP.restart();
}

// ===== 1. ตั้งค่า MAC Address ของ Gateway และชื่อ Wi-Fi เพื่อล็อก Channel =====
uint8_t gatewayMAC[]          = {0x8C, 0x45, 0x98, 0x90, 0x62, 0xBC}; // <-- แก้เป็น MAC ของ Gateway
const char* targetSSID        = WIFI_SSID;                            // <-- ชื่อ Wi-Fi / Hotspot เดียวกับ Gateway
const uint8_t fallbackChannel = 1;

// ===== 2. ขาเซนเซอร์บน Node 2 =====
#define PIN_SOIL_ADC    4
#define PIN_TEMP_1WIRE  5

const int SOIL_DRY_RAW = 3200; // ค่าดิบตอนดินแห้งสนิท
const int SOIL_WET_RAW = 1300; // ค่าดิบตอนจุ่มน้ำ
const unsigned long SEND_INTERVAL_MS = 5000;

OneWire oneWire(PIN_TEMP_1WIRE);
DallasTemperature tempSensor(&oneWire);

bool hasDS18B20           = false;
uint8_t activeChannel     = 1;
unsigned long lastSendMs  = 0;
volatile bool sendDone    = false;
volatile bool sendSuccess = false;

#if defined(ESP_ARDUINO_VERSION) && ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 1, 0)
void onDataSent(const wifi_tx_info_t *info, esp_now_send_status_t status) {
  sendSuccess = (status == ESP_NOW_SEND_SUCCESS);
  sendDone = true;
}
#else
void onDataSent(const uint8_t *mac_addr, esp_now_send_status_t status) {
  sendSuccess = (status == ESP_NOW_SEND_SUCCESS);
  sendDone = true;
}
#endif

// Copy only in the Wi-Fi callback. Verify HMAC and run OTA in loop().
#if defined(ESP_ARDUINO_VERSION) && ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
void onOtaRecv(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  const uint8_t* sender = info ? info->src_addr : nullptr;
#else
void onOtaRecv(const uint8_t* sender, const uint8_t* data, int len) {
#endif
  if (!otaNodeQueue || !sender || !data || memcmp(sender, gatewayMAC, 6) != 0 ||
      len != sizeof(remoteota::Packet) || data[0] != remoteota::HEADER) return;
  remoteota::Packet p; memcpy(&p, data, sizeof(p));
  xQueueSend(otaNodeQueue, &p, 0);
}
bool sendPacketReliable(const uint8_t* payload, size_t len, int retries);
void serviceOtaRequests() {
  if (!otaNodeQueue || !remoteota::configured() || strlen(OTA_PASSWORD) < 12) return;
  remoteota::Packet p;
  while (xQueueReceive(otaNodeQueue, &p, 0) == pdTRUE) {
    if (!remoteota::verify(p)) continue;
    const uint32_t now = millis();
    if (p.kind == remoteota::REQUEST) {
      otaPending.issue(p, now);
      auto reply = remoteota::make(remoteota::CHALLENGE, otaPending.request, otaPending.challenge);
      if (remoteota::sign(reply)) sendPacketReliable(reinterpret_cast<const uint8_t*>(&reply), sizeof(reply), 1);
    } else if (otaPending.consume(p, now)) {
      enterOtaMaintenance(&p); // blocks here, not in the ESP-NOW callback
    }
  }
}
uint8_t detectRouterChannel(const char* ssid) {
  int n = WiFi.scanNetworks();
  for (int i = 0; i < n; i++) {
    if (WiFi.SSID(i) == ssid) {
      uint8_t ch = WiFi.channel(i);
      WiFi.scanDelete();
      return ch;
    }
  }
  WiFi.scanDelete();
  return fallbackChannel;
}

bool sendPacketReliable(const uint8_t *payload, size_t len, int retries = 3) {
  for (int i = 0; i < retries; i++) {
    sendDone = false;
    sendSuccess = false;
    if (esp_now_send(gatewayMAC, payload, len) == ESP_OK) {
      unsigned long t0 = millis();
      while (!sendDone && (millis() - t0 < 50)) delay(1);
      if (sendDone && sendSuccess) return true;
    }
    delay(5);
  }
  return false;
}

void sendNode2Telemetry() {
  int soilRaw = analogRead(PIN_SOIL_ADC);
  uint8_t soilPct = (uint8_t)constrain(map(soilRaw, SOIL_DRY_RAW, SOIL_WET_RAW, 0, 100), 0, 100);

  float tempC = -1.0f;
  if (hasDS18B20) {
    tempSensor.requestTemperatures();
    float t = tempSensor.getTempCByIndex(0);
    if (t > -50.0f && t < 125.0f) tempC = t;
  }

  Node2TelemetryPacket pkt;
  pkt.header     = HEADER_NODE2_DATA;
  pkt.node_id    = NODE_ID_SOIL_TEMP;
  pkt.soil_raw   = (int16_t)soilRaw;
  pkt.soil_pct   = soilPct;
  pkt.temp_c     = tempC;
  pkt.uptime_sec = millis() / 1000;

  bool ok = sendPacketReliable((uint8_t*)&pkt, sizeof(pkt));
  Serial.printf("[NODE 2] Soil: %4d (%3u%%) | Temp: %5.1f C | TX: %s\n",
                pkt.soil_raw, pkt.soil_pct, pkt.temp_c, ok ? "OK" : "FAIL");
}

void setup() {
  Serial.begin(115200);
  delay(2500);
  Serial.println("\n=== Smart Pot: Node 2 (Soil + Temp) ===");
  Serial.printf("[FW] %s\n", NODE2_FW_VERSION);
  Serial.println("[INFO] Serial o = OTA maintenance (pump power must be disconnected)");

  analogReadResolution(12);
  pinMode(PIN_SOIL_ADC, INPUT);

  tempSensor.begin();
  hasDS18B20 = (tempSensor.getDeviceCount() > 0);
  Serial.println(hasDS18B20 ? "[OK]   KY-001 (DS18B20) ready (GPIO 5)"
                            : "[WARN] KY-001 not detected (GPIO 5)");

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  activeChannel = detectRouterChannel(targetSSID);
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(activeChannel, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);

  Serial.printf("[INFO] Node 2 MAC: %s | Channel: %u\n",
                WiFi.macAddress().c_str(), activeChannel);

  if (esp_now_init() != ESP_OK) {
    Serial.println("[ERR]  ESP-NOW init failed");
    return;
  }
  esp_now_register_send_cb(onDataSent);
  otaNodeQueue = xQueueCreate(4, sizeof(remoteota::Packet));
  if (otaNodeQueue && remoteota::configured()) esp_now_register_recv_cb(onOtaRecv);
  else Serial.println("[OTA] remote trigger disabled; check OTA_LINK_KEY and queue");

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, gatewayMAC, 6);
  peer.channel = 0;
  peer.encrypt = false;
  esp_now_add_peer(&peer);

  sendNode2Telemetry();
  lastSendMs = millis();
}

void loop() {
  serviceOtaRequests();
  if (Serial.available()) {
    char cmd = Serial.read();
    if (cmd == 'm') {
      Serial.printf("[INFO] Node 2 MAC: %s | Channel: %u\n",
                    WiFi.macAddress().c_str(), activeChannel);
    } else if (cmd == 's') {
      sendNode2Telemetry();
    } else if (cmd == 'o') {
      enterOtaMaintenance();
    }
  }

  unsigned long now = millis();
  if (now - lastSendMs >= SEND_INTERVAL_MS) {
    lastSendMs = now;
    sendNode2Telemetry();
  }
  delay(10);
}