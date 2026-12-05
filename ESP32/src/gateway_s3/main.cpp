#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_now.h>
#include <Wire.h>
#include <Adafruit_VL53L0X.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "protocol.h"
#include "flow_meter.h"
#include "gateway_control.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>

// Phase 4 Revised: calculation and control only; Node 2 supplies soil data.
// Keep the physical pump disconnected for initial build and dry-run testing.
constexpr bool IRRIGATION_ENABLE_PUMP = false;

// ===== 1. ตั้งค่า WiFi, MQTT และ Discord Webhook =====
const char* WIFI_SSID       = "YOUR_WIFI_SSID";
const char* WIFI_PASS       = "YOUR_WIFI_PASSWORD";
const char* MQTT_BROKER     = "broker.hivemq.com"; // หรือ Broker ของคุณ (เช่น EMQX / HiveMQ Cloud)
const int   MQTT_PORT       = 1883;
const char* MQTT_TOPIC_DATA = "smartpot/cedt/gateway/telemetry";
const char* MQTT_TOPIC_CMD  = "smartpot/cedt/gateway/cmd";

// ใส่ URL ของ Discord Webhook (รูปแบบ https://discord.com/api/webhooks/...)
const char* DISCORD_WEBHOOK_URL = "YOUR_DISCORD_WEBHOOK_URL";

// MAC Address ของ Sensor Node ทั้ง 2 ตัว
uint8_t node1MAC[] = {0x1C, 0x8F, 0x57, 0xA0, 0xC2, 0xEC}; // Node 1 (ESP32-WROVER-CAM)
uint8_t node2MAC[] = {0x80, 0xB5, 0x4E, 0xC1, 0xB3, 0xF4}; // <-- แก้เป็น MAC ของ Node 2 (ESP32-S3)

// ===== 2. พินอุปกรณ์ที่เหลืออยู่บน Gateway (ESP32-S3) =====
#define PIN_RELAY_PUMP    6
#define PIN_I2C_SDA       8
#define PIN_I2C_SCL       9
#define PIN_FLOW_PULSE    12
#define AH172_ADDR        0x29
#define RELAY_ACTIVE_LOW  true

// ===== 3. เกณฑ์ควบคุม Closed-Loop และความปลอดภัย =====
const float TANK_HEIGHT_CM          = 70.0;
const float FLOW_CALIB_FACTOR       = 98.0;
const unsigned long NODE_STALE_MS   = 30000;  // ถือว่าข้อมูล Node เก่าเกินไปหากขาดการติดต่อเกิน 30 วิ

// ===== ออบเจกต์และตัวแปรสถานะ =====
Adafruit_VL53L0X lox = Adafruit_VL53L0X();
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

bool hasAH172 = false;

// ข้อมูลล่าสุดจาก Node 1 (ESP-NOW)
float node1Lux           = -1.0f;
uint8_t node1PlantStatus = PLANT_HEALTHY;
float node1AiConf        = 0.0f;
uint16_t node1DiseaseImageId = 0;
uint8_t node1DiseaseClass = 0;
float node1DiseaseConfidence = 0.0f;
unsigned long lastNode1Seen = 0;

// Node 2 callback, tank task and control task exchange coherent snapshots.
struct Node2Sample { int raw; int soil; float temp; uint32_t receivedMs; };
struct TankSample { float pct; uint32_t sampledMs; bool valid; };
struct ControlStatus {
  irrigation::GatewayDecision decision;
  bool pumpOn;
  float flowLpm;
  double sessionMl;
  double totalMl;
  float soil;
  float tank;
  float temp;
  bool node2Online;
  uint32_t nowMs;
};
enum class ControlEvent : uint8_t { CYCLE_STARTED, FAULT };
struct Event { ControlEvent type; const char* reason; };
QueueHandle_t node2Queue = nullptr, tankQueue = nullptr, statusQueue = nullptr, eventQueue = nullptr;
TaskHandle_t controlTaskHandle = nullptr;
irrigation::GatewayControl controller;

// บัฟเฟอร์ประกอบไฟล์ภาพ JPEG จาก Node 1 (สูงสุด 64 KB)
#define MAX_IMAGE_SIZE 65536
uint8_t *imgBuffer       = nullptr;
size_t   imgTotalBytes   = 0;
uint16_t currentImgId    = 0;
uint16_t receivedChunks  = 0;
volatile bool imageReadyToUpload = false;
String pendingDiscordReason = "";

// ตัวแปรคุมปั๊มและการไหล
volatile uint32_t flowPulseCount = 0;
// The ISR counter is free-running; never reset it between sessions.
irrigation::FlowMeter flowMeter(FLOW_CALIB_FACTOR * 60.0);
bool pumpRunning                 = false;
unsigned long lastPublishTime    = 0;

void IRAM_ATTR onFlowPulse() { flowPulseCount++; }

const char *diseaseClassName(uint8_t classIndex) {
  static const char *const names[DISEASE_CLASS_COUNT] = {
    "Nutrition_Deficiency",
    "Powdery_Mildew",
    "Bacterial_Spot",
    "Cercospora_Leaf_Spot",
    "Curl_Virus",
    "Healthy_Leaf"
  };
  return classIndex < DISEASE_CLASS_COUNT ? names[classIndex] : "Unknown";
}

// Phase 3: snapshot the ISR counter without resetting it.
void updateFlowMeter(uint32_t now) {
  noInterrupts();
  const uint32_t rawCount = flowPulseCount;
  interrupts();
  flowMeter.update(rawCount, now);
}

// Only the control task calls this after setup. GPIO and polarity are unchanged.
void setPump(bool on) {
  if (on && !IRRIGATION_ENABLE_PUMP) on = false;
  if (on == pumpRunning) return;
  if (on) {
    updateFlowMeter(millis());
    flowMeter.beginSession();
  }
  digitalWrite(PIN_RELAY_PUMP, RELAY_ACTIVE_LOW ? (on ? LOW : HIGH) : (on ? HIGH : LOW));
  pumpRunning = on;
  if (!on) {
    updateFlowMeter(millis());
    flowMeter.endSession();
  }
}

// Keep the original I2C driver and tank geometry; only valid range results
// are allowed to influence control. No Wi-Fi/MQTT work in this task.
void tankTask(void*) {
  for (;;) {
    TankSample sample = {-1.0f, 0, false};
    if (hasAH172) {
      VL53L0X_RangingMeasurementData_t m = {};
      m.RangeStatus = 255;
      const auto rangeError = lox.rangingTest(&m, false);
      if (rangeError == VL53L0X_ERROR_NONE && m.RangeStatus == 0) {
        const float distCm = m.RangeMilliMeter / 10.0f;
        sample.pct = (constrain(TANK_HEIGHT_CM - distCm, 0.0f, TANK_HEIGHT_CM) / TANK_HEIGHT_CM) * 100.0f;
        sample.valid = true;
      }
    }
    sample.sampledMs = millis();
    xQueueOverwrite(tankQueue, &sample);
    vTaskDelay(pdMS_TO_TICKS(500));
  }
}

void controlTask(void*) {
  const char* previousState = "WAIT_SENSOR";
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    Node2Sample soil = {-1, -1, -1.0f, 0};
    TankSample tank = {-1.0f, 0, false};
    const bool received = xQueuePeek(node2Queue, &soil, 0) == pdTRUE;
    const bool tankReceived = xQueuePeek(tankQueue, &tank, 0) == pdTRUE;
    const uint32_t now = millis(); // take time after reading snapshots
    const bool node2Online = received && now - soil.receivedMs <= NODE_STALE_MS;
    updateFlowMeter(now);
    const bool reset = ulTaskNotifyTake(pdTRUE, 0) != 0;
    const auto decision = controller.tick({now, float(soil.soil), tank.pct,
        flowMeter.totalMl(), soil.receivedMs, tank.sampledMs,
        received, tankReceived && tank.valid}, IRRIGATION_ENABLE_PUMP, reset);
    setPump(decision.pumpOn);
    if (strcmp(previousState, decision.state) != 0) {
      if (strcmp(decision.state, "FAULT") == 0) {
        const Event event = {ControlEvent::FAULT, decision.reason};
        xQueueSend(eventQueue, &event, 0);
      } else if (strcmp(decision.state, "WATERING") == 0 &&
                 strcmp(previousState, "SOAKING") != 0) {
        const Event event = {ControlEvent::CYCLE_STARTED, decision.reason};
        xQueueSend(eventQueue, &event, 0);
      }
      previousState = decision.state;
    }
    const ControlStatus status = {decision, pumpRunning, flowMeter.flowLpm(),
        flowMeter.sessionMl(), flowMeter.totalMl(),
        node2Online ? float(soil.soil) : -1.0f,
        tankReceived && tank.valid && now - tank.sampledMs <= irrigation::TANK_STALE_MS ? tank.pct : -1.0f,
        node2Online ? soil.temp : -1.0f, node2Online, now};
    xQueueOverwrite(statusQueue, &status);
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(50));
  }
}

void requestNode1Snapshot(const String &reason) {
  pendingDiscordReason = reason;
  CommandPacket cmd = {HEADER_CMD_SNAP, 1};
  esp_now_send(node1MAC, (uint8_t*)&cmd, sizeof(cmd));
}

// ===== รับข้อมูล ESP-NOW จาก Node 1 และ Node 2 =====
#if defined(ESP_ARDUINO_VERSION) && ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
void onEspNowRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
#else
void onEspNowRecv(const uint8_t *mac, const uint8_t *data, int len) {
#endif
  if (!data || len < 1) return;

  if (data[0] == HEADER_TELEMETRY && len == sizeof(TelemetryPacket)) {
    TelemetryPacket pkt;
    memcpy(&pkt, data, sizeof(pkt));
    node1Lux         = pkt.lux;
    node1PlantStatus = pkt.plant_status;
    node1AiConf      = pkt.ai_confidence;
    lastNode1Seen    = millis();
  }
  else if (data[0] == HEADER_NODE2_DATA && len == sizeof(Node2TelemetryPacket)) {
    Node2TelemetryPacket pkt;
    memcpy(&pkt, data, sizeof(pkt));
    // ESP-NOW callback runs in a Wi-Fi task, not an ISR.
    // Reject unrelated nodes and impossible values before making a snapshot.
#if defined(ESP_ARDUINO_VERSION) && ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
    if (!info) return;
    const uint8_t* sender = info->src_addr;
#else
    const uint8_t* sender = mac;
#endif
    if (!sender || memcmp(sender, node2MAC, 6) != 0 || pkt.node_id != NODE_ID_SOIL_TEMP) return;
    const Node2Sample sample = {pkt.soil_raw, pkt.soil_pct <= 100 ? int(pkt.soil_pct) : -1,
                                pkt.temp_c, millis()};
    if (node2Queue) xQueueOverwrite(node2Queue, &sample);
  }
  else if (data[0] == HEADER_IMG_CHUNK && len >= 10 && imgBuffer != nullptr) {
    ImageChunkPacket pkt = {};
    memcpy(&pkt, data, min(len, (int)sizeof(ImageChunkPacket)));
    if (pkt.payload_len > CHUNK_DATA_SIZE || pkt.payload_len > len - 10 ||
        pkt.total_chunks == 0 || pkt.chunk_index >= pkt.total_chunks) return;
    if (pkt.image_id != currentImgId) {
      currentImgId   = pkt.image_id;
      receivedChunks = 0;
      imgTotalBytes  = 0;
    }
    size_t offset = (size_t)pkt.chunk_index * CHUNK_DATA_SIZE;
    if (offset + pkt.payload_len <= MAX_IMAGE_SIZE) {
      memcpy(imgBuffer + offset, pkt.data, pkt.payload_len);
      receivedChunks++;
      if (offset + pkt.payload_len > imgTotalBytes) {
        imgTotalBytes = offset + pkt.payload_len;
      }
      if (receivedChunks >= pkt.total_chunks) {
        imageReadyToUpload = true;
      }
    }
  }
}

// ===== ส่งแจ้งเตือน + แนบรูปภาพเข้า Discord Webhook =====
void sendDiscordWithImage(const String &message, const uint8_t *jpgData, size_t jpgLen) {
  String url = String(DISCORD_WEBHOOK_URL);
  if (!url.startsWith("https://discord.com")) return;

  String path = url.substring(String("https://discord.com").length());
  WiFiClientSecure client;
  client.setInsecure();

  if (!client.connect("discord.com", 443)) {
    Serial.println("[DISCORD] Connection failed");
    return;
  }

  String boundary = "----SmartPotBoundary7MA4YWxkTrZu0gW";
  JsonDocument discordDoc;
  discordDoc["content"] = message;
  String jsonPayload;
  serializeJson(discordDoc, jsonPayload);

  String bodyHead = "--" + boundary + "\r\n"
                    "Content-Disposition: form-data; name=\"payload_json\"\r\n"
                    "Content-Type: application/json\r\n\r\n" + jsonPayload + "\r\n";

  String fileHead = "";
  String bodyTail = "\r\n--" + boundary + "--\r\n";
  if (jpgData != nullptr && jpgLen > 0) {
    fileHead = "--" + boundary + "\r\n"
               "Content-Disposition: form-data; name=\"files[0]\"; filename=\"smartpot.jpg\"\r\n"
               "Content-Type: image/jpeg\r\n\r\n";
  }

  size_t totalLen = bodyHead.length() + fileHead.length() + jpgLen + bodyTail.length();
  client.println("POST " + path + " HTTP/1.1");
  client.println("Host: discord.com");
  client.println("Content-Type: multipart/form-data; boundary=" + boundary);
  client.println("Content-Length: " + String(totalLen));
  client.println("Connection: close");
  client.println();
  client.print(bodyHead);
  if (jpgData != nullptr && jpgLen > 0) {
    client.print(fileHead);
    size_t sent = 0;
    while (sent < jpgLen) {
      size_t chunk = min((size_t)1024, jpgLen - sent);
      const size_t written = client.write(jpgData + sent, chunk);
      if (written == 0) { client.stop(); return; }
      sent += written;
    }
  }
  client.print(bodyTail);
  client.stop();
  Serial.println("[DISCORD] Notification sent!");
}

// ===== รับคำสั่งควบคุมระยะไกลจาก Dashboard ผ่าน MQTT =====
void onMqttMessage(char* topic, byte* payload, unsigned int length) {
  String msg;
  for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];
  if (msg.indexOf("WATER_NOW") >= 0) {
    // Public MQTT is not an authenticated actuator command channel.
    Serial.println("[MQTT] WATER_NOW rejected; automatic controller only");
  } else if (msg.indexOf("SNAP_NOW") >= 0) {
    requestNode1Snapshot("สั่งถ่ายภาพอัปเดตผ่าน Dashboard");
  }
}

void ensureConnections() {
  static uint32_t lastWiFiAttempt = 0, lastMqttAttempt = 0;
  static bool wifiAttempted = false, mqttAttempted = false;
  const uint32_t now = millis();
  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiAttempted || now - lastWiFiAttempt >= 10000) {
      wifiAttempted = true;
      lastWiFiAttempt = now;
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    }
    return;
  }
  if (!mqtt.connected() && (!mqttAttempted || now - lastMqttAttempt >= 5000)) {
    mqttAttempted = true;
    lastMqttAttempt = now;
    String clientId = "SmartPot-GW-" + String((uint32_t)ESP.getEfuseMac(), HEX);
    if (mqtt.connect(clientId.c_str())) {
      mqtt.subscribe(MQTT_TOPIC_CMD);
      Serial.println("[MQTT] Connected to broker");
    }
  }
}

void setup() {
  // Force the relay OFF before slow setup operations. Hardware must also
  // have a safe boot/reset state independent of this firmware.
  pinMode(PIN_RELAY_PUMP, OUTPUT);
  digitalWrite(PIN_RELAY_PUMP, RELAY_ACTIVE_LOW ? HIGH : LOW);
  Serial.begin(115200);
  delay(2500); // รอพอร์ต USB-CDC ของ ESP32-S3 เชื่อมต่อกับคอมพิวเตอร์
  Serial.println("\n=== Smart Pot: Gateway (2 Sensor Nodes) ===");

  // 1. แสดง MAC Address ทันที
  WiFi.mode(WIFI_STA);
  Serial.printf("[INFO] Gateway MAC: %s\n", WiFi.macAddress().c_str());

  // 3. เช็กก่อนว่าต่อสาย AH172 (0x29) แล้วหรือยัง เพื่อไม่ให้ขึ้น Error -1 รัวๆ
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.beginTransmission(AH172_ADDR);
  if (Wire.endTransmission() == 0) {
    hasAH172 = lox.begin(AH172_ADDR, false, &Wire);
    if (hasAH172) lox.configSensor(Adafruit_VL53L0X::VL53L0X_SENSE_HIGH_ACCURACY);
  } else {
    hasAH172 = false;
    Serial.println("[INFO] AH172 not connected yet (skipping I2C init)");
  }

  // 4. ตั้งค่าโฟลว์เซนเซอร์
  pinMode(PIN_FLOW_PULSE, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(PIN_FLOW_PULSE), onFlowPulse, FALLING);

  imgBuffer = (uint8_t*)(psramFound() ? ps_malloc(MAX_IMAGE_SIZE) : malloc(MAX_IMAGE_SIZE));

  // Configure MQTT before the first connection attempt.
  mqtt.setServer(MQTT_BROKER, MQTT_PORT);
  mqtt.setCallback(onMqttMessage);
  if (!mqtt.setBufferSize(1024)) {
    Serial.println("[MQTT] Buffer allocation failed");
  }

  // 5. เชื่อมต่อ Wi-Fi และตั้งค่า ESP-NOW สำหรับทั้ง Node 1 และ Node 2
  node2Queue = xQueueCreate(1, sizeof(Node2Sample));
  tankQueue = xQueueCreate(1, sizeof(TankSample));
  statusQueue = xQueueCreate(1, sizeof(ControlStatus));
  eventQueue = xQueueCreate(8, sizeof(Event));
  if (!node2Queue || !tankQueue || !statusQueue || !eventQueue) {
    Serial.println("[FAULT] Queue allocation failed; pump disabled");
    return;
  }
  // Preserve initial association/channel discovery before ESP-NOW init.
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  const uint32_t wifiStart = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 10000) delay(100);
  Serial.printf("[INFO] WiFi Channel: %d\n", WiFi.channel());

  if (esp_now_init() == ESP_OK) {
    esp_now_register_recv_cb(onEspNowRecv);

    esp_now_peer_info_t peer1 = {};
    memcpy(peer1.peer_addr, node1MAC, 6);
    peer1.channel = 0;
    peer1.encrypt = false;
    esp_now_add_peer(&peer1);

    esp_now_peer_info_t peer2 = {};
    memcpy(peer2.peer_addr, node2MAC, 6);
    peer2.channel = 0;
    peer2.encrypt = false;
    esp_now_add_peer(&peer2);
  }
  // Same core as attachInterrupt() so the existing counter snapshot remains
  // a single-core ISR/read pair; no reset of the raw counter.
  const BaseType_t controlCore = xPortGetCoreID();
  if (xTaskCreatePinnedToCore(tankTask, "Tank", 4096, nullptr, 2, nullptr, controlCore) != pdPASS) {
    Serial.println("[FAULT] Tank task creation failed; pump disabled");
    return;
  }
  if (xTaskCreatePinnedToCore(controlTask, "Control", 4096, nullptr, 3, &controlTaskHandle, controlCore) != pdPASS) {
    Serial.println("[FAULT] Control task creation failed; pump disabled");
  }
}

void loop() {
  // Network activity may block, but does not own or drive the relay.
  ensureConnections();
  if (mqtt.connected()) mqtt.loop();
  ControlStatus status = {};
  const bool haveStatus = statusQueue && xQueuePeek(statusQueue, &status, 0) == pdTRUE;
  Event event;
  if (eventQueue && xQueueReceive(eventQueue, &event, 0) == pdTRUE) {
    if (event.type == ControlEvent::CYCLE_STARTED) {
      requestNode1Snapshot("ระบบรดน้ำอัตโนมัติเริ่มทำงาน");
    } else {
      Serial.printf("[FAULT] %s\n", event.reason);
      sendDiscordWithImage("Irrigation fault: " + String(event.reason), nullptr, 0);
    }
  }
  // Existing camera-to-Discord path, independent of irrigation.
  if (imageReadyToUpload) {
    imageReadyToUpload = false;
    String msg = "Smart Pot Report: " + (pendingDiscordReason.length() ? pendingDiscordReason : "อัปเดตตามรอบเวลา");
    msg += "\nSoil: " + (haveStatus && status.node2Online ? String(status.soil, 1) + "%" : "N/A");
    msg += " | Temp: " + (haveStatus && status.node2Online ? String(status.temp, 1) + " C" : "N/A");
    msg += "\nLight: " + String(node1Lux, 1) + " lx | Plant status: " + String(node1PlantStatus);
    // Supplied protocol.h has no disease-class packet. Do not invent a result.
    msg += "\nAI disease: unavailable (class not in current protocol)";
    sendDiscordWithImage(msg, imgBuffer, imgTotalBytes);
    pendingDiscordReason = "";
  }
  const uint32_t now = millis();
  if (now - lastPublishTime >= 5000) {
    lastPublishTime = now;
    if (statusQueue && xQueuePeek(statusQueue, &status, 0) == pdTRUE) {
      JsonDocument doc;
      doc["gateway_id"] = "GW_01";
      doc["soil_pct"] = status.soil;
      doc["temp_c"] = status.temp;
      doc["water_pct"] = status.tank;
      doc["pump_on"] = status.pumpOn;
      doc["node1_lux"] = node1Lux;
      doc["ai_status"] = node1PlantStatus;
      doc["ai_conf"] = node1AiConf;
      doc["node2_online"] = status.node2Online;
      doc["flow_lpm"] = status.flowLpm;
      doc["session_water_ml"] = status.sessionMl;
      doc["total_water_ml"] = status.totalMl;
      doc["uptime_ms"] = status.nowMs;
      doc["controller_state"] = status.decision.state;
      doc["controller_reason"] = status.decision.reason;
      doc["target_soil_pct"] = irrigation::TARGET_SOIL;
      doc["dose_ml"] = status.decision.doseMl;
      doc["preview_dose_ml"] = status.decision.previewMl;
      doc["moisture_error_pp"] = status.decision.error;
      doc["sensors_fresh"] = status.decision.fresh;
      doc["irrigation_enabled"] = IRRIGATION_ENABLE_PUMP;
      char jsonBuf[768];
      if (measureJson(doc) < sizeof(jsonBuf)) {
        serializeJson(doc, jsonBuf, sizeof(jsonBuf));
        Serial.printf("[TELEMETRY] %s\n", jsonBuf);
        if (mqtt.connected() && !mqtt.publish(MQTT_TOPIC_DATA, jsonBuf))
          Serial.println("[MQTT] Publish failed");
      } else Serial.println("[MQTT] JSON too large");
    }
  }
  if (Serial.available()) {
    const char cmd = Serial.read();
    if (cmd == 'm') {
      Serial.printf("[INFO] Gateway MAC: %s | Channel: %d\n", WiFi.macAddress().c_str(), WiFi.channel());
    } else if (cmd == 'r' && controlTaskHandle) {
      // Physical/local serial only: inspect equipment before requesting reset.
      xTaskNotifyGive(controlTaskHandle);
    }
  }
  delay(10);
}
