// ===== ไฟล์: ESP32/src/gateway_s3/main.cpp (Gateway: ESP32-S3) =====
#include <Arduino.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_now.h>
#include <Wire.h>
#include <Adafruit_VL53L0X.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "protocol.h"
#include "flow_meter.h"  // Phase 3: cumulative water and flow rate

#ifndef WIFI_SSID
#define WIFI_SSID "YOUR_WIFI_SSID"
#endif

#ifndef WIFI_PASS
#define WIFI_PASS "YOUR_WIFI_PASSWORD"
#endif

#ifndef DISCORD_WEBHOOK_URL
#define DISCORD_WEBHOOK_URL "YOUR_DISCORD_WEBHOOK_URL"
#endif

// ===== 1. ตั้งค่า MQTT และ Discord Webhook =====
const char* MQTT_BROKER     = "broker.hivemq.com";
const int   MQTT_PORT       = 1883;
const char* MQTT_TOPIC_DATA = "smartpot/cedt/gateway/telemetry";
const char* MQTT_TOPIC_CMD  = "smartpot/cedt/gateway/cmd";

// MAC Address ของ Sensor Node ทั้ง 2 ตัว
uint8_t node1MAC[] = {0x1C, 0x8F, 0x57, 0xA0, 0xC2, 0xEC}; // Node 1 (ESP32-WROVER-CAM)
uint8_t node2MAC[] = {0x80, 0xB5, 0x4E, 0xC1, 0xB3, 0xF4}; // Node 2 (ESP32-S3)

// ===== 2. พินอุปกรณ์ที่ต่ออยู่บน Gateway (ESP32-S3) =====
#define PIN_RELAY_PUMP    6
#define PIN_I2C_SDA       8
#define PIN_I2C_SCL       9
#define PIN_FLOW_PULSE    12
#define AH172_ADDR        0x29
#define RELAY_ACTIVE_LOW  true

// ===== 3. เกณฑ์ควบคุม Closed-Loop และความปลอดภัย =====
const float TANK_HEIGHT_CM            = 70.0f;
const float FLOW_CALIB_FACTOR         = 98.0f;
const int   SOIL_TRIGGER_PCT          = 35;      // รดน้ำเมื่อความชื้นดินต่ำกว่า 35%
const float MIN_WATER_LEVEL_PCT       = 10.0f;   // ห้ามเปิดปั๊มถ้าน้ำในถังเหลือต่ำกว่า 10% (กันปั๊มไหม้)
const float TARGET_WATER_ML           = 150.0f;  // ปริมาณน้ำที่จ่ายต่อรอบ (150 mL)
const unsigned long MAX_PUMP_MS       = 15000;   // ตัดปั๊มอัตโนมัติหากเกิน 15 วินาที (Safety Timeout)
const unsigned long WATER_COOLDOWN_MS = 600000;  // เว้นระยะ 10 นาทีหลังรดน้ำ
const unsigned long NODE_STALE_MS     = 30000;   // ถือว่าข้อมูล Node เก่าเกินไปหากขาดการติดต่อเกิน 30 วิ

// ===== ออบเจกต์และตัวแปรสถานะ =====
Adafruit_VL53L0X lox = Adafruit_VL53L0X();
WiFiClient wifiClient;
PubSubClient mqtt(wifiClient);

bool hasAH172 = false;

// ข้อมูลล่าสุดจาก Node 1 (ESP-NOW: กล้อง + แสง + AI)
float node1Lux                = -1.0f;
uint8_t node1PlantStatus      = PLANT_HEALTHY;
float node1AiConf             = 0.0f;
int   node1DiseaseClass       = -1;
float node1DiseaseConf        = 0.0f;
uint16_t node1DiseaseImageId  = 0;
unsigned long lastNode1Seen   = 0;

// ข้อมูลล่าสุดจาก Node 2 (ESP-NOW: ความชื้นดิน + อุณหภูมิ)
int   node2SoilRaw            = -1;
int   node2SoilPct            = -1;
float node2TempC              = -1.0f;
unsigned long lastNode2Seen   = 0;

// บัฟเฟอร์ประกอบไฟล์ภาพ JPEG จาก Node 1 (สูงสุด 64 KB)
#define MAX_IMAGE_SIZE 65536
uint8_t *imgBuffer               = nullptr;
size_t   imgTotalBytes           = 0;
uint16_t currentImgId            = 0;
uint16_t receivedChunks          = 0;
volatile bool imageReadyToUpload = false;
String pendingDiscordReason      = "";

// ตัวแปรคุมปั๊มและการไหล
volatile uint32_t flowPulseCount = 0;
irrigation::FlowMeter flowMeter(FLOW_CALIB_FACTOR * 60.0);
bool pumpRunning                 = false;
unsigned long pumpStartTime      = 0;
unsigned long lastWateredTime    = 0;
unsigned long lastPublishTime    = 0;

void IRAM_ATTR onFlowPulse() { flowPulseCount++; }

bool isNode1Fresh(unsigned long now) {
  return (lastNode1Seen > 0) && (now - lastNode1Seen <= NODE_STALE_MS);
}

bool isNode2Fresh(unsigned long now) {
  return (lastNode2Seen > 0) && (now - lastNode2Seen <= NODE_STALE_MS);
}

// Phase 3: snapshot the ISR counter without resetting it.
void updateFlowMeter(uint32_t now) {
  noInterrupts();
  const uint32_t rawCount = flowPulseCount;
  interrupts();
  flowMeter.update(rawCount, now);
}

void setPump(bool on) {
  if (on && !pumpRunning) {
    updateFlowMeter(millis());
    flowMeter.beginSession();
  }

  const bool wasRunning = pumpRunning;
  pumpRunning = on;
  digitalWrite(PIN_RELAY_PUMP, RELAY_ACTIVE_LOW ? (on ? LOW : HIGH) : (on ? HIGH : LOW));
  if (on) {
    if (!wasRunning) {
      pumpStartTime = millis();
      Serial.println("[PUMP] >>> STARTED <<<");
    }
  } else {
    updateFlowMeter(millis());
    flowMeter.endSession();
    lastWateredTime = millis();
    Serial.println("[PUMP] >>> STOPPED <<<");
  }
}

void requestNode1Snapshot(const String &reason) {
  pendingDiscordReason = reason;
  CommandPacket cmd = {HEADER_CMD_SNAP, 1};
  esp_now_send(node1MAC, (uint8_t*)&cmd, sizeof(cmd));
}

// ===== รับข้อมูล ESP-NOW จาก Node 1 และ Node 2 =====
#if defined(ESP_ARDUINO_VERSION) && ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 1, 0)
void onEspNowRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
#else
void onEspNowRecv(const uint8_t *mac, const uint8_t *data, int len) {
#endif
  if (len < 1) return;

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
    node2SoilRaw  = pkt.soil_raw;
    node2SoilPct  = pkt.soil_pct;
    node2TempC    = pkt.temp_c;
    lastNode2Seen = millis();
  }
  else if (data[0] == HEADER_DISEASE_RESULT && len == sizeof(DiseaseResultPacket)) {
    DiseaseResultPacket pkt;
    memcpy(&pkt, data, sizeof(pkt));
    node1DiseaseImageId = pkt.image_id;
    node1DiseaseClass   = pkt.class_index;
    node1DiseaseConf    = pkt.confidence;
    lastNode1Seen       = millis();
  }
  else if (data[0] == HEADER_IMG_CHUNK && len >= 10 && imgBuffer != nullptr) {
    ImageChunkPacket pkt;
    memcpy(&pkt, data, min(len, (int)sizeof(ImageChunkPacket)));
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
  String jsonPayload = "{\"content\":\"" + message + "\"}";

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
      client.write(jpgData + sent, chunk);
      sent += chunk;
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
  if (msg.indexOf("WATER_NOW") >= 0 && !pumpRunning) {
    setPump(true);
    requestNode1Snapshot("สั่งรดน้ำผ่าน Cloud Dashboard");
  } else if (msg.indexOf("SNAP_NOW") >= 0) {
    requestNode1Snapshot("สั่งถ่ายภาพอัปเดตผ่าน Dashboard");
  }
}

void ensureConnections() {
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.begin(WIFI_SSID, WIFI_PASS);
    while (WiFi.status() != WL_CONNECTED) { delay(300); Serial.print("."); }
    Serial.printf("\n[WIFI] Gateway IP: %s | MAC: %s | Channel: %d\n",
                  WiFi.localIP().toString().c_str(), WiFi.macAddress().c_str(), WiFi.channel());
  }
  if (!mqtt.connected()) {
    String clientId = "SmartPot-GW-" + String((uint32_t)ESP.getEfuseMac(), HEX);
    if (mqtt.connect(clientId.c_str())) {
      mqtt.subscribe(MQTT_TOPIC_CMD);
      Serial.println("[MQTT] Connected to broker");
    }
  }
}

void setup() {
  Serial.begin(115200);
  delay(2500); // รอพอร์ต USB-CDC ของ ESP32-S3 เชื่อมต่อกับคอมพิวเตอร์
  Serial.println("\n=== Smart Pot: Gateway (2 Sensor Nodes + TFLite RX) ===");

  // 1. แสดง MAC Address ทันที
  WiFi.mode(WIFI_STA);
  Serial.printf("[INFO] Gateway MAC: %s\n", WiFi.macAddress().c_str());

  // 2. ตั้งค่าขารีเลย์
  pinMode(PIN_RELAY_PUMP, OUTPUT);
  setPump(false);

  // 3. สแกนบัส I2C ทั้งหมดและเชื่อมต่อ AH172 (VL53L0X @ 0x29)
  Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
  Wire.setClock(25000);
  Wire.setTimeOut(100);
  delay(50);

  Serial.printf("[I2C] Scanning bus on SDA=%d, SCL=%d...\n", PIN_I2C_SDA, PIN_I2C_SCL);
  bool found0x29 = false;
  for (uint8_t addr = 1; addr < 127; addr++) {
    Wire.beginTransmission(addr);
    if (Wire.endTransmission(true) == 0) {
      Serial.printf("[I2C] Found device at 0x%02X\n", addr);
      if (addr == AH172_ADDR) found0x29 = true;
    }
  }

  if (found0x29) {
    // ทดสอบอ่าน Model ID (0xC0) แบบส่ง STOP ปกติ เทียบกับ Repeated Start
    Wire.beginTransmission(AH172_ADDR);
    Wire.write(0xC0);
    uint8_t errStop = Wire.endTransmission(true);
    size_t nStop = Wire.requestFrom((uint8_t)AH172_ADDR, (size_t)1, true);
    uint8_t idStop = (nStop == 1) ? Wire.read() : 0x00;

    Wire.beginTransmission(AH172_ADDR);
    Wire.write(0xC0);
    uint8_t errRep = Wire.endTransmission(false);
    size_t nRep = Wire.requestFrom((uint8_t)AH172_ADDR, (size_t)1, true);
    uint8_t idRep = (nRep == 1) ? Wire.read() : 0x00;

    Serial.printf("[I2C] Test 0xC0 -> STOP(err=%u, n=%u, id=0x%02X) | REP(err=%u, n=%u, id=0x%02X)\n",
                  errStop, (unsigned)nStop, idStop, errRep, (unsigned)nRep, idRep);

    hasAH172 = lox.begin(AH172_ADDR, false, &Wire);
    if (hasAH172) {
      lox.configSensor(Adafruit_VL53L0X::VL53L0X_SENSE_HIGH_ACCURACY);
      Serial.printf("[OK]   AH172 (VL53L0X) ready on SDA=%d, SCL=%d\n", PIN_I2C_SDA, PIN_I2C_SCL);
    } else {
      Serial.println("[ERR]  Found 0x29, but lox.begin() failed");
    }
  } else {
    hasAH172 = false;
    Serial.printf("[WARN] No I2C device found on SDA=%d, SCL=%d\n", PIN_I2C_SDA, PIN_I2C_SCL);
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
  ensureConnections();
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
}

void loop() {
  ensureConnections();
  mqtt.loop();
  unsigned long now = millis();
  updateFlowMeter(now);

  // 1. ตรวจสอบการทำงานของปั๊มน้ำแบบ Real-time (Closed-loop Volume + Safety)
  if (pumpRunning) {
    const float dispensedMl = static_cast<float>(flowMeter.sessionMl());
    unsigned long elapsed = now - pumpStartTime;
    if (dispensedMl >= TARGET_WATER_ML) {
      Serial.printf("[PUMP] Target reached: %.1f mL\n", dispensedMl);
      setPump(false);
    } else if (elapsed > 4000 && dispensedMl < 5.0f) {
      Serial.println("[SAFETY] No water flow detected! Stopping pump.");
      setPump(false);
      sendDiscordWithImage("⚠️ **แจ้งเตือน:** เปิดปั๊มแล้วไม่พบการไหลของน้ำ กรุณาเช็กสายยางหรือปั๊มน้ำ", nullptr, 0);
    } else if (elapsed >= MAX_PUMP_MS) {
      Serial.println("[SAFETY] Max pump duration reached.");
      setPump(false);
    }
  }

  // 2. อัปโหลดภาพขึ้น Discord ทันทีเมื่อรับชิ้นส่วนภาพจาก Node 1 ครบ
  if (imageReadyToUpload) {
    imageReadyToUpload = false;
    String diseaseText = (node1DiseaseClass >= 0)
                         ? ("Class " + String(node1DiseaseClass) + " (" + String(node1DiseaseConf * 100.0f, 1) + "%)")
                         : "N/A";
    String msg = "🌿 **Smart Pot Report** (" + (pendingDiscordReason.length() ? pendingDiscordReason : "อัปเดตตามรอบเวลา") + ")" +
                 "\\n• ความชื้นดิน: " + (isNode2Fresh(now) ? String(node2SoilPct) + "%" : "N/A") +
                 " | อุณหภูมิ: " + (isNode2Fresh(now) ? String(node2TempC, 1) + "°C" : "N/A") +
                 "\\n• แสง: " + String(node1Lux, 1) + " lx | สถานะใบ: " + String(node1PlantStatus) +
                 "\\n• ผล AI โรคพริก: " + diseaseText;
    sendDiscordWithImage(msg, imgBuffer, imgTotalBytes);
    pendingDiscordReason = "";
  }

  // 3. อ่านเซนเซอร์บน Gateway, รวมข้อมูลจาก Node 1 & 2 และส่ง MQTT ทุก 5 วินาที
  if (now - lastPublishTime >= 5000) {
    lastPublishTime = now;

    const bool node1Fresh = isNode1Fresh(now);
    const bool node2Fresh = isNode2Fresh(now);
    const int   soilPct   = node2Fresh ? node2SoilPct : -1;
    const float tempC     = node2Fresh ? node2TempC   : -1.0f;

    float waterPct = -1.0f;
    if (hasAH172) {
      VL53L0X_RangingMeasurementData_t m;
      lox.rangingTest(&m, false);
      if (m.RangeStatus != 4) {
        float distCm = m.RangeMilliMeter / 10.0f;
        waterPct = (constrain(TANK_HEIGHT_CM - distCm, 0.0f, TANK_HEIGHT_CM) / TANK_HEIGHT_CM) * 100.0f;
      }
    }

    // Closed-loop Decision: ดินแห้ง (ต้องเป็นค่าล่าสุดจาก Node 2 เท่านั้น) หรือ AI พบว่าใบเหี่ยวขาดน้ำ
    bool soilDry    = node2Fresh && (soilPct >= 0) && (soilPct < SOIL_TRIGGER_PCT);
    bool needWater  = soilDry || (node1Fresh && node1PlantStatus == PLANT_DRY_STRESS);
    bool cooldownOk = (lastWateredTime == 0) || (now - lastWateredTime >= WATER_COOLDOWN_MS);
    bool tankOk     = (waterPct < 0) || (waterPct >= MIN_WATER_LEVEL_PCT);

    if (!pumpRunning && needWater && cooldownOk && tankOk) {
      Serial.println("[AUTO] Triggering closed-loop watering...");
      setPump(true);
      requestNode1Snapshot("ระบบรดน้ำอัตโนมัติทำงาน (ความชื้นดิน " + String(soilPct) + "%)");
    } else if (!pumpRunning && needWater && !tankOk) {
      Serial.println("[WARN] Need water but tank level is too low!");
    }

    // แพ็ก JSON ส่งเข้า MQTT Broker (รักษา Key เดิมทั้งหมด + เพิ่มสถานะ Node 2 และผล TFLite)
    JsonDocument doc;
    doc["gateway_id"]    = "GW_01";
    doc["soil_pct"]      = soilPct;
    doc["temp_c"]        = tempC;
    doc["water_pct"]     = waterPct;
    doc["pump_on"]       = pumpRunning;
    doc["node1_online"]  = node1Fresh;
    doc["node1_lux"]     = node1Lux;
    doc["ai_status"]     = node1PlantStatus;
    doc["ai_conf"]       = node1AiConf;
    doc["disease_class"] = node1DiseaseClass;
    doc["disease_conf"]  = node1DiseaseConf;
    doc["node2_online"]  = node2Fresh;

    const uint32_t sampleNow = millis();
    updateFlowMeter(sampleNow);
    doc["flow_lpm"]         = flowMeter.flowLpm();
    doc["session_water_ml"] = flowMeter.sessionMl();
    doc["total_water_ml"]   = flowMeter.totalMl();
    doc["uptime_ms"]        = sampleNow;

    char jsonBuf[640];
    if (measureJson(doc) < sizeof(jsonBuf)) {
      serializeJson(doc, jsonBuf, sizeof(jsonBuf));
      if (mqtt.publish(MQTT_TOPIC_DATA, jsonBuf)) {
        Serial.printf("[MQTT TX] %s\n", jsonBuf);
      } else {
        Serial.println("[MQTT] Publish failed");
      }
    } else {
      Serial.println("[MQTT] JSON too large");
    }
  }

  if (Serial.available()) {
    char cmd = Serial.read();
    if (cmd == 'm') {
      Serial.printf("[INFO] Gateway MAC: %s | Channel: %d\n",
                    WiFi.macAddress().c_str(), WiFi.channel());
    } else if (cmd == 's') {
      requestNode1Snapshot("ทดสอบถ่ายภาพผ่าน Serial");
    }
  }
}