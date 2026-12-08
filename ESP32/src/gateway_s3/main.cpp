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
#include "flow_meter.h"
#include "gateway_control.h"
#include "timed_pump_meter.h"
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <cstring>
#include <cmath>
#include <time.h>
#include "cloud_ca.h"
#include "remote_ota.h"
constexpr bool DISCORD_VERIFY_TLS = false;
// Safe boot: remote request alone cannot arm a physical pump.
constexpr bool IRRIGATION_ENABLE_PUMP_DEFAULT = false;
// Phase 6: explicitly select mode. Never switch automatically on a flow fault.
constexpr irrigation::DosingMode DOSING_MODE =
    irrigation::DosingMode::FLOW_SENSOR;

constexpr float PUMP_RATE_ML_PER_SEC = 35.0f; // Replace 0 only with the actual calibrated conservative pump rate (ml/s).
constexpr bool USE_FLOW_SENSOR = DOSING_MODE == irrigation::DosingMode::FLOW_SENSOR;
static_assert(!IRRIGATION_ENABLE_PUMP_DEFAULT || USE_FLOW_SENSOR ||
              (PUMP_RATE_ML_PER_SEC > 0 && PUMP_RATE_ML_PER_SEC <= 1000.0f),
              "Calibrate pump rate before arming TIMED_PUMP");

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
#ifndef MQTT_HOST
#define MQTT_HOST ""
#endif
#ifndef MQTT_USERNAME
#define MQTT_USERNAME ""
#endif
#ifndef MQTT_PASSWORD
#define MQTT_PASSWORD ""
#endif
const char* MQTT_BROKER       = MQTT_HOST;
const int   MQTT_PORT         = 8883;
static bool cloudClockReady() { return time(nullptr) >= 1704067200; }
static bool mqttConfigured() {
  return MQTT_BROKER[0] && MQTT_USERNAME[0] && MQTT_PASSWORD[0] && MQTT_ROOT_CA[0];
}
const char* MQTT_TOPIC_DATA   = "smartpot/cedt/gateway/telemetry";
const char* MQTT_TOPIC_CMD    = "smartpot/cedt/gateway/cmd";
const char* MQTT_TOPIC_CONFIG = "smartpot/cedt/gateway/config";

// MAC Address ของ Sensor Node ทั้ง 2 ตัว
uint8_t node1MAC[] = {0x1C, 0x8F, 0x57, 0xA0, 0xC2, 0xEC}; // Node 1 (ESP32-WROVER-CAM)
uint8_t node2MAC[] = {0x80, 0xB5, 0x4E, 0xC1, 0xB3, 0xF4}; // Node 2 (ESP32-S3)

// ===== 2. พินอุปกรณ์ที่ต่ออยู่บน Gateway (ESP32-S3) =====
#define PIN_RELAY_PUMP    6
#define PIN_I2C_SDA       8
#define PIN_I2C_SCL       9
#define PIN_FLOW_PULSE    12
#define AH172_ADDR        0x29
#define RELAY_ACTIVE_LOW  false

// ===== 3. เกณฑ์ควบคุม Closed-Loop และความปลอดภัย =====
const float DIST_FULL_CM              = 16.0f;   // ระยะจากหัวเซนเซอร์ถึงผิวน้ำตอนเต็ม 100%
const float DIST_EMPTY_CM             = 40.5f;   // ระยะจากหัวเซนเซอร์ถึงระดับน้ำต่ำสุด 0%
const float FLOW_CALIB_FACTOR         = 98.0f;
const unsigned long NODE_STALE_MS     = 30000;   // ถือว่าข้อมูล Node เก่าเกินไปหากขาดการติดต่อเกิน 30 วิ

// ===== ออบเจกต์และตัวแปรสถานะ =====
Adafruit_VL53L0X lox = Adafruit_VL53L0X();
WiFiClientSecure wifiClient;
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
portMUX_TYPE node1Mux = portMUX_INITIALIZER_UNLOCKED;
struct Node1Snapshot {
  float lux;
  uint8_t plantStatus;
  float aiConf;
  int diseaseClass;
  float diseaseConf;
  uint16_t diseaseImageId;
  uint32_t seenMs;
};
Node1Snapshot readNode1() {
  portENTER_CRITICAL(&node1Mux);
  Node1Snapshot s = {node1Lux, node1PlantStatus, node1AiConf,
      node1DiseaseClass, node1DiseaseConf, node1DiseaseImageId, lastNode1Seen};
  portEXIT_CRITICAL(&node1Mux);
  return s;
}

const char *plantHealthName(uint8_t status) {
  static const char *const names[] = {
    "ใบปกติ",
    "ใบเหลืองขาดน้ำ",
    "ใบผิดปกติ"
  };
  return status < sizeof(names) / sizeof(names[0]) ? names[status] : "ไม่ทราบ";
}

const char *diseaseClassName(int classIndex) {
  static const char *const names[DISEASE_CLASS_COUNT] = {
    "โรคใบจุดแบคทีเรีย",
    "โรคใบจุดเซอร์โคสปอรา",
    "โรคใบหงิก",
    "ใบปกติ",
    "ภาวะขาดสารอาหาร",
    "โรคราแป้ง"
  };
  return classIndex >= 0 && classIndex < DISEASE_CLASS_COUNT
      ? names[classIndex] : "ไม่ทราบ";
}

// Node 2 callback, tank task and control task exchange coherent snapshots.
struct Node2Sample { int raw; int soil; float temp; uint32_t receivedMs; };
struct TankSample { float pct; uint32_t sampledMs; bool valid; };
struct ControlStatus {
  irrigation::GatewayDecision decision;
  bool pumpOn;
  float flowLpm;
  double sessionMl;
  double totalMl;
  uint64_t pumpRuntimeMs;
  float soil;
  int soilRaw;
  float tank;
  float temp;
  bool node2Online;
  uint32_t nowMs;
  float targetSoilPct;
  bool irrigationEnabled;
  uint32_t pumpActivationCount;
  bool otaInhibited;
};
struct RuntimeConfig {
  float targetSoilPct = irrigation::TARGET_SOIL;
  bool irrigationEnabled = IRRIGATION_ENABLE_PUMP_DEFAULT; // remote request
  bool locallyArmed = false;
  bool manualMode = false; // local one-shot only, never persisted
  bool otaInhibit = false;
};
RuntimeConfig runtimeConfig;
portMUX_TYPE configMux = portMUX_INITIALIZER_UNLOCKED;
RuntimeConfig readRuntimeConfig() {
  portENTER_CRITICAL(&configMux);
  const RuntimeConfig cfg = runtimeConfig;
  portEXIT_CRITICAL(&configMux);
  return cfg;
}
void writeRuntimeConfig(float targetSoilPct, bool irrigationEnabled) {
  portENTER_CRITICAL(&configMux);
  runtimeConfig.targetSoilPct = targetSoilPct;
  runtimeConfig.irrigationEnabled = irrigationEnabled;
  if (!irrigationEnabled) {
    runtimeConfig.locallyArmed = false;
    runtimeConfig.manualMode = false;
  }
  portEXIT_CRITICAL(&configMux);
}
// Only a local serial command can arm; a remote false always disarms.
void setLocalArming(bool armed) {
  portENTER_CRITICAL(&configMux);
  if (!armed) runtimeConfig.manualMode = false;
  runtimeConfig.locallyArmed = armed && runtimeConfig.irrigationEnabled && !runtimeConfig.otaInhibit && !runtimeConfig.manualMode;
  portEXIT_CRITICAL(&configMux);
}
// OTA maintenance is a separate inhibit; cloud enable cannot remove it.
void setOtaInhibit(bool inhibit) {
  portENTER_CRITICAL(&configMux);
  runtimeConfig.otaInhibit = inhibit;
  runtimeConfig.locallyArmed = false;
  runtimeConfig.manualMode = false;
  portEXIT_CRITICAL(&configMux);
}
enum class ControlEvent : uint8_t { CYCLE_STARTED, FAULT };
struct Event { ControlEvent type; const char* reason; };
QueueHandle_t node2Queue = nullptr, tankQueue = nullptr, statusQueue = nullptr, eventQueue = nullptr;
TaskHandle_t controlTaskHandle = nullptr;
QueueHandle_t otaRxQueue = nullptr;
irrigation::GatewayControl controller(DOSING_MODE, PUMP_RATE_ML_PER_SEC);

// บัฟเฟอร์ประกอบไฟล์ภาพ JPEG จาก Node 1 (สูงสุด 64 KB)
#define MAX_IMAGE_SIZE 65536
uint8_t *imgBuffer               = nullptr;
size_t   imgTotalBytes           = 0;
uint16_t currentImgId            = 0;
uint16_t receivedChunks          = 0;
bool imageReadyToUpload = false;
bool imageUploading = false;
bool imageStarted = false;
uint16_t expectedChunks = 0;
constexpr size_t MAX_CHUNKS = (MAX_IMAGE_SIZE + CHUNK_DATA_SIZE - 1) / CHUNK_DATA_SIZE;
bool chunkSeen[MAX_CHUNKS] = {};
portMUX_TYPE imageMux = portMUX_INITIALIZER_UNLOCKED;
String pendingDiscordReason      = "";
uint32_t snapshotRequestedMs = 0;                 // เวลาที่ขอรูปจาก Node1 (0 = ไม่มีคำขอค้าง)
uint32_t lastDiscordReportMs = 0;                 // เวลาที่ส่งรายงานล่าสุด
constexpr uint32_t SNAPSHOT_TIMEOUT_MS = 20000;   // รอรูปเกินนี้ถือว่า Node1 ไม่ตอบ
constexpr uint32_t FALLBACK_REPORT_MS  = 1860000; // 31 นาที (เผื่อจากรอบถ่ายภาพ 30 นาทีของ Node1)
constexpr uint32_t IMAGE_STALL_MS      = 10000;   // รูปค้างไม่ครบเกินนี้ถือว่าส่งไม่สำเร็จ
uint32_t lastChunkMs = 0;                         // เวลาที่ได้รับ chunk รูปล่าสุด
int32_t  stalledReportedId = -1;                  // image_id ที่แจ้ง "ส่งไม่ครบ" ไปแล้ว
// ===== Gateway เป็นผู้คุมการถ่ายภาพของ Node1 =====
constexpr uint32_t PHOTO_SCHEDULE_MS  = 1800000;  // สั่ง Node1 ถ่ายภาพทุก 30 นาที
constexpr uint32_t SNAPSHOT_RETRY_MS  = 8000;     // สั่งแล้วไม่มี chunk เข้ามา → ส่งคำสั่งซ้ำ
constexpr uint8_t  SNAPSHOT_MAX_TRIES = 3;        // ส่งคำสั่งสูงสุดกี่ครั้งต่อหนึ่งคำขอ
uint32_t lastScheduledSnapMs = 0;                 // เวลาที่สั่งถ่ายล่าสุด (ทุกสาเหตุ)
uint32_t snapshotCmdSentMs   = 0;                 // เวลาที่ส่งคำสั่งครั้งล่าสุด
uint8_t  snapshotAttempts    = 0;                 // จำนวนครั้งที่ส่งคำสั่งของคำขอปัจจุบัน
bool     scheduleStarted     = false;             // เคยสั่งถ่ายหลังบูตแล้วหรือยัง

// ตัวแปรคุมปั๊มและการไหล
volatile uint32_t flowPulseCount = 0;
// The ISR counter is free-running; never reset it between sessions.
irrigation::FlowMeter flowMeter(FLOW_CALIB_FACTOR * 60.0);
irrigation::TimedPumpMeter timedMeter(PUMP_RATE_ML_PER_SEC);
bool pumpRunning = false;

// นับจำนวนครั้งที่สั่งเปิดปั๊มตั้งแต่ Gateway เปิดเครื่อง
uint32_t pumpActivationCount = 0; // Return the counter for the selected mode. Never label estimates as measurements.
double dosingTotalMl() { return USE_FLOW_SENSOR ? flowMeter.totalMl() : timedMeter.totalMl(); }
double dosingSessionMl() { return USE_FLOW_SENSOR ? flowMeter.sessionMl() : timedMeter.sessionMl(); }
unsigned long lastPublishTime    = 0;

void IRAM_ATTR onFlowPulse() { flowPulseCount++; }

// Phase 3: snapshot the ISR counter without resetting it.
void updateFlowMeter(uint32_t now) {
  noInterrupts();
  const uint32_t rawCount = flowPulseCount;
  interrupts();
  flowMeter.update(rawCount, now);
}

void updateDosingMeter(uint32_t now) {
  if (USE_FLOW_SENSOR) updateFlowMeter(now);
  else timedMeter.update(now);
}

// Only the control task calls this after setup. GPIO and polarity are unchanged.
void setPump(bool on, bool irrigationEnabled) {
  if (on && !irrigationEnabled) on = false;
  if (on == pumpRunning) return;
  if (on) {
    if (USE_FLOW_SENSOR) {
      updateFlowMeter(millis());
      flowMeter.beginSession();
    }
  }
  digitalWrite(PIN_RELAY_PUMP, RELAY_ACTIVE_LOW ? (on ? LOW : HIGH) : (on ? HIGH : LOW));
pumpRunning = on;
// นับเฉพาะการเปลี่ยนสถานะจาก OFF เป็น ON
if (on) {
    ++pumpActivationCount;
}  const uint32_t switchedMs = millis();
  if (USE_FLOW_SENSOR) {
    if (!on) { updateFlowMeter(switchedMs); flowMeter.endSession(); }
  } else if (on) timedMeter.beginSession(switchedMs);
  else timedMeter.endSession(switchedMs);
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
        const float spanCm = DIST_EMPTY_CM - DIST_FULL_CM;
        if (spanCm > 0.0f) {
          sample.pct = (constrain(DIST_EMPTY_CM - distCm, 0.0f, spanCm) / spanCm) * 100.0f;
          sample.valid = true;
        }
      }
    }
    sample.sampledMs = millis();
    xQueueOverwrite(tankQueue, &sample);
    vTaskDelay(pdMS_TO_TICKS(500));
  }
}

void controlTask(void*) {
  const char* previousState = "WAIT_SENSOR";
  bool wasManual = false;
  TickType_t wake = xTaskGetTickCount();
  for (;;) {
    Node2Sample soil = {-1, -1, -1.0f, 0};
    TankSample tank = {-1.0f, 0, false};
    const bool received = xQueuePeek(node2Queue, &soil, 0) == pdTRUE;
    const bool tankReceived = xQueuePeek(tankQueue, &tank, 0) == pdTRUE;
    const uint32_t now = millis(); // take time after reading snapshots
    const bool node2Online = received && now - soil.receivedMs <= NODE_STALE_MS;
    updateDosingMeter(now);
    const auto cfg = readRuntimeConfig();
    // A manual-to-auto transition must pass through a disabled control tick.
    // Even a fast d/a sequence cannot inherit a running manual pulse.
    const bool leavingManual = wasManual && !cfg.manualMode;
    wasManual = cfg.manualMode;
    const bool enabled = cfg.irrigationEnabled && (cfg.locallyArmed || cfg.manualMode) && !cfg.otaInhibit && !leavingManual;
    const bool reset = ulTaskNotifyTake(pdTRUE, 0) != 0;
    const auto decision = controller.tick({now, float(soil.soil), tank.pct,
        dosingTotalMl(), soil.receivedMs, tank.sampledMs,
        received, tankReceived && tank.valid}, enabled, reset, cfg.targetSoilPct, cfg.manualMode);
    setPump(decision.pumpOn, enabled);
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
    const ControlStatus status = {decision, pumpRunning, USE_FLOW_SENSOR ? flowMeter.flowLpm() : 0.0f,
        dosingSessionMl(), dosingTotalMl(), timedMeter.totalOnMs(),
        node2Online ? float(soil.soil) : -1.0f,
        node2Online ? soil.raw : -1,
        tankReceived && tank.valid && now - tank.sampledMs <= irrigation::TANK_STALE_MS ? tank.pct : -1.0f,
        node2Online ? soil.temp : -1.0f, node2Online, now,
        cfg.targetSoilPct, cfg.irrigationEnabled, pumpActivationCount, cfg.otaInhibit};
    xQueueOverwrite(statusQueue, &status);
    vTaskDelayUntil(&wake, pdMS_TO_TICKS(50));
  }
}

// Remote OTA state belongs to the network loop, never the ESP-NOW callback.
enum class OtaStage { IDLE, STOPPING, REQUESTING, CONNECTING, READY, WAIT_LOCAL_RELEASE };
OtaStage otaStage = OtaStage::IDLE;
uint8_t otaRequest[16] = {}, otaChallenge[16] = {};
char otaToken[33] = {}, otaFirmware[24] = {}, otaIp[16] = {};
uint32_t otaStageAt = 0, otaLastSend = 0, otaLastActivity = 0, otaLastSeq = 0;
bool otaConfirmed = false, otaSent = false;
const char* otaStageName() {
  switch (otaStage) {
    case OtaStage::IDLE: return "IDLE";
    case OtaStage::STOPPING: return "STOPPING";
    case OtaStage::REQUESTING: return "REQUESTING";
    case OtaStage::CONNECTING: return "CONNECTING";
    case OtaStage::READY: return "READY";
    default: return "WAIT_LOCAL_RELEASE";
  }
}
void rotateOtaToken() {
  uint8_t random[16]; remoteota::nonce(random); remoteota::hex(random, otaToken);
}
void otaTransition(OtaStage stage, uint32_t now) {
  otaStage = stage; otaStageAt = now; otaSent = false;
  if (stage != OtaStage::READY) { otaIp[0] = 0; otaFirmware[0] = 0; }
  Serial.printf("[OTA] %s\n", otaStageName());
}
// Only the local serial console can request a bounded manual dose.
void requestManualWater() {
  ControlStatus status = {};
  const uint32_t now = millis();
  if (!controlTaskHandle || !statusQueue || !mqtt.connected() ||
      xQueuePeek(statusQueue, &status, 0) != pdTRUE || now - status.nowMs >= 1000 ||
      status.pumpOn || status.otaInhibited || !status.decision.fresh ||
      strcmp(status.decision.state, "DISARMED") != 0 ||
      !std::isfinite(status.tank) || status.tank < irrigation::MIN_TANK) {
    Serial.println("[MANUAL] refused: need disarmed, fresh sensors, sufficient water, MQTT and no OTA lock");
    return;
  }
  bool accepted = false;
  portENTER_CRITICAL(&configMux);
  if (runtimeConfig.irrigationEnabled && !runtimeConfig.locallyArmed &&
      !runtimeConfig.manualMode && !runtimeConfig.otaInhibit) {
    runtimeConfig.manualMode = true;
    accepted = true;
  }
  portEXIT_CRITICAL(&configMux);
  if (accepted) Serial.println("[MANUAL] one-shot requested: 30 ml, max 5 s; d stops/disarms");
  else Serial.println("[MANUAL] refused: enable irrigation and disarm first; no OTA");
}

void requestRemoteOta() {
  if (otaStage != OtaStage::IDLE || !remoteota::configured() || !otaRxQueue || !controlTaskHandle) {
    Serial.println("[OTA] request refused: busy, missing key or control task"); return;
  }
  // Do not transmit until the control task acknowledges inhibit + pump OFF.
  setOtaInhibit(true);
  remoteota::nonce(otaRequest); rotateOtaToken(); otaConfirmed = false; otaLastSeq = 0;
  otaLastActivity = millis(); otaTransition(OtaStage::STOPPING, otaLastActivity);
}
void sendOtaPacket(remoteota::Kind kind, uint32_t now) {
  auto p = remoteota::make(kind, otaRequest, kind == remoteota::START ? otaChallenge : nullptr);
  if (remoteota::sign(p)) esp_now_send(node2MAC, reinterpret_cast<const uint8_t*>(&p), sizeof(p));
  otaLastSend = now; otaSent = true;
}
void serviceRemoteOta() {
  if (!remoteota::configured() || !otaRxQueue) return;
  if (!otaToken[0]) rotateOtaToken();
  const uint32_t now = millis();
  remoteota::Packet p;
  while (xQueueReceive(otaRxQueue, &p, 0) == pdTRUE) {
    if (otaStage == OtaStage::IDLE || !remoteota::verify(p) || !remoteota::same(p.request, otaRequest)) continue;
    if (p.kind == remoteota::CHALLENGE && otaStage == OtaStage::REQUESTING) {
      memcpy(otaChallenge, p.challenge, sizeof(otaChallenge)); otaConfirmed = true;
      otaLastActivity = now; otaTransition(OtaStage::CONNECTING, now);
    } else if (p.kind == remoteota::READY && otaConfirmed &&
        (otaStage == OtaStage::CONNECTING || otaStage == OtaStage::READY || otaStage == OtaStage::WAIT_LOCAL_RELEASE) &&
        remoteota::same(p.challenge, otaChallenge) && p.sequence > otaLastSeq &&
        (p.ip[0] || p.ip[1] || p.ip[2] || p.ip[3]) && memchr(p.firmware, 0, sizeof(p.firmware))) {
      otaLastSeq = p.sequence; otaLastActivity = now;
      if (otaStage != OtaStage::READY) otaTransition(OtaStage::READY, now);
      snprintf(otaIp, sizeof(otaIp), "%u.%u.%u.%u", unsigned(p.ip[0]), unsigned(p.ip[1]), unsigned(p.ip[2]), unsigned(p.ip[3]));
      memcpy(otaFirmware, p.firmware, sizeof(otaFirmware));
    }
  }
  if (otaStage == OtaStage::STOPPING) {
    ControlStatus status = {};
    if (statusQueue && xQueuePeek(statusQueue, &status, 0) == pdTRUE && status.otaInhibited && !status.pumpOn && now - status.nowMs < 1000) {
      otaTransition(OtaStage::REQUESTING, now);
    } else if (now - otaStageAt >= 5000) otaTransition(OtaStage::WAIT_LOCAL_RELEASE, now);
  }
  if (otaStage == OtaStage::REQUESTING) {
    if (now - otaStageAt >= 15000) otaTransition(OtaStage::WAIT_LOCAL_RELEASE, now);
    else if (!otaSent || now - otaLastSend >= 1000) sendOtaPacket(remoteota::REQUEST, now);
  } else if (otaStage == OtaStage::CONNECTING) {
    if (now - otaStageAt >= 35000) otaTransition(OtaStage::WAIT_LOCAL_RELEASE, now);
    else if (!otaSent || (now - otaStageAt < 10000 && now - otaLastSend >= 1000)) sendOtaPacket(remoteota::START, now);
  } else if (otaStage == OtaStage::READY && now - otaLastActivity >= remoteota::READY_STALE_MS) {
    // An OTA transfer can block heartbeats. NEVER re-arm just because they stop.
    otaTransition(OtaStage::WAIT_LOCAL_RELEASE, now);
  }
}
void releaseRemoteOta() {
  Node2Sample soil = {}; ControlStatus status = {};
  const uint32_t now = millis();
  if (otaStage != OtaStage::WAIT_LOCAL_RELEASE || !node2Queue || !statusQueue ||
      xQueuePeek(node2Queue, &soil, 0) != pdTRUE || xQueuePeek(statusQueue, &status, 0) != pdTRUE ||
      !status.otaInhibited || status.pumpOn || !status.decision.fresh || now - status.nowMs >= 1000 ||
      now - soil.receivedMs >= 10000 || int32_t(soil.receivedMs - otaLastActivity) <= 0) {
    Serial.println("[OTA] release refused: wait for normal fresh Node 2 data and verify update ended"); return;
  }
  setOtaInhibit(false); otaConfirmed = false; rotateOtaToken();
  otaTransition(OtaStage::IDLE, now);
  Serial.println("[OTA] released; pump remains disarmed until normal local a command");
}

static void sendSnapCommand() {
  CommandPacket cmd = {HEADER_CMD_SNAP, 1};
  esp_now_send(node1MAC, (uint8_t*)&cmd, sizeof(cmd));
}

void requestNode1Snapshot(const String &reason) {
  const uint32_t t = millis();
  pendingDiscordReason = reason;
  snapshotRequestedMs = t | 1;   // | 1 กันค่าเป็น 0
  snapshotCmdSentMs   = t;
  snapshotAttempts    = 1;
  lastScheduledSnapMs = t;       // ทุกการสั่งถ่ายรีเซ็ตรอบ 30 นาที ไม่ให้ถ่ายซ้อนกัน
  scheduleStarted     = true;
  sendSnapCommand();
}

// ===== ESP-NOW: preserve packet layout and node addresses =====
#if defined(ESP_ARDUINO_VERSION) && ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 0, 0)
void onEspNowRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  const uint8_t* sender = info ? info->src_addr : nullptr;
#else
void onEspNowRecv(const uint8_t *mac, const uint8_t *data, int len) {
  const uint8_t* sender = mac;
#endif
  if (!sender || !data || len < 1) return;
  const bool fromNode1 = memcmp(sender, node1MAC, 6) == 0;
  const bool fromNode2 = memcmp(sender, node2MAC, 6) == 0;
  if (fromNode2 && data[0] == remoteota::HEADER && len == sizeof(remoteota::Packet)) {
    remoteota::Packet p; memcpy(&p, data, sizeof(p));
    if (otaRxQueue) xQueueSend(otaRxQueue, &p, 0);
    return;
  }
  if (fromNode1 && data[0] == HEADER_TELEMETRY && len == sizeof(TelemetryPacket)) {
    TelemetryPacket pkt;
    memcpy(&pkt, data, sizeof(pkt));
    if (pkt.node_id != NODE_ID_VISION) return;
    const uint32_t received = millis();
    portENTER_CRITICAL(&node1Mux);
    node1Lux = pkt.lux;
    node1PlantStatus = pkt.plant_status;
    node1AiConf = pkt.ai_confidence;
    lastNode1Seen = received;
    portEXIT_CRITICAL(&node1Mux);
  } else if (fromNode2 && data[0] == HEADER_NODE2_DATA && len == sizeof(Node2TelemetryPacket)) {
    Node2TelemetryPacket pkt;
    memcpy(&pkt, data, sizeof(pkt));
    if (pkt.node_id != NODE_ID_SOIL_TEMP) return;
    const Node2Sample sample = {pkt.soil_raw,
        irrigation::validateSoilPct(pkt.soil_raw, pkt.soil_pct), pkt.temp_c, millis()};
    if (node2Queue) xQueueOverwrite(node2Queue, &sample);
  } else if (fromNode1 && data[0] == HEADER_DISEASE_RESULT && len == sizeof(DiseaseResultPacket)) {
    DiseaseResultPacket pkt;
    memcpy(&pkt, data, sizeof(pkt));
    if (pkt.class_index >= DISEASE_CLASS_COUNT ||
        !(pkt.confidence >= 0.0f && pkt.confidence <= 1.0f)) return;
    if (pkt.class_index >= DISEASE_CLASS_COUNT ||
        !(pkt.confidence >= 0.0f && pkt.confidence <= 1.0f)) return;
    const uint32_t received = millis();
    portENTER_CRITICAL(&node1Mux);
    node1DiseaseImageId = pkt.image_id;
    node1DiseaseClass = pkt.class_index;
    node1DiseaseConf = pkt.confidence;
    lastNode1Seen = received;
    portEXIT_CRITICAL(&node1Mux);
  } else if (fromNode1 && data[0] == HEADER_IMG_CHUNK && len >= 10 && imgBuffer) {
    ImageChunkPacket pkt = {};
    memcpy(&pkt, data, (std::min)(len, (int)sizeof(pkt)));
    if (pkt.node_id != NODE_ID_VISION || pkt.payload_len == 0 ||
        pkt.payload_len > CHUNK_DATA_SIZE || pkt.payload_len > len - 10 ||
        pkt.total_chunks == 0 || pkt.total_chunks > MAX_CHUNKS ||
        pkt.chunk_index >= pkt.total_chunks ||
        (pkt.chunk_index + 1 < pkt.total_chunks && pkt.payload_len != CHUNK_DATA_SIZE)) return;
    const size_t offset = size_t(pkt.chunk_index) * CHUNK_DATA_SIZE;
    if (offset + pkt.payload_len > MAX_IMAGE_SIZE) return;
    // Hold the lock only during bookkeeping/copy, never during network upload.
    portENTER_CRITICAL(&imageMux);
    if (!imageUploading && !imageReadyToUpload) {
      if (!imageStarted || pkt.image_id != currentImgId) {
        imageStarted = true;
        currentImgId = pkt.image_id;
        expectedChunks = pkt.total_chunks;
        receivedChunks = 0;
        imgTotalBytes = 0;
        memset(chunkSeen, 0, sizeof(chunkSeen));
      }
      if (pkt.total_chunks == expectedChunks && !chunkSeen[pkt.chunk_index]) {
        memcpy(imgBuffer + offset, pkt.data, pkt.payload_len);
        chunkSeen[pkt.chunk_index] = true;
        ++receivedChunks;
        lastChunkMs = millis();
        if (offset + pkt.payload_len > imgTotalBytes) imgTotalBytes = offset + pkt.payload_len;
        if (receivedChunks == expectedChunks) imageReadyToUpload = true;
      }
    }
    portEXIT_CRITICAL(&imageMux);
  }
}

// ===== ส่งแจ้งเตือน + แนบรูปภาพเข้า Discord Webhook =====
bool sendDiscordWithImage(const String &message, const uint8_t *jpgData, size_t jpgLen) {
  const String url = String(DISCORD_WEBHOOK_URL);
  const String prefix = "https://discord.com";
  if (!url.startsWith(prefix + "/api/webhooks/")) {
    Serial.println("[DISCORD] Invalid webhook URL (must start with https://discord.com/api/webhooks/)");
    return false;
  }
  const String path = url.substring(prefix.length());

  WiFiClientSecure client;

  if (DISCORD_VERIFY_TLS) {
    // Secure Mode
    if (!DISCORD_ROOT_CA[0] || !cloudClockReady()) {
      Serial.println("[DISCORD] CA or clock unavailable");
      return false;
    }
    client.setCACert(DISCORD_ROOT_CA);
  } else {
    // Temporary Demo Mode: no server verification
    client.setInsecure();
    Serial.println("[DISCORD] WARNING: TLS verification disabled");
  }

  client.setHandshakeTimeout(8);

  if (!client.connect("discord.com", 443)) {
    Serial.println("[DISCORD] Connection failed");
    return false;
  }

  const String boundary = "----SmartPotBoundary7MA4YWxkTrZu0gW";
  JsonDocument discordDoc;
  discordDoc["content"] = message;
  String jsonPayload;
  serializeJson(discordDoc, jsonPayload);

  const String bodyHead = "--" + boundary + "\r\n"
                          "Content-Disposition: form-data; name=\"payload_json\"\r\n"
                          "Content-Type: application/json\r\n\r\n" + jsonPayload + "\r\n";

  String fileHead = "";
  const String bodyTail = "\r\n--" + boundary + "--\r\n";
  const bool hasImage = (jpgData != nullptr && jpgLen > 0);
  if (hasImage) {
    fileHead = "--" + boundary + "\r\n"
               "Content-Disposition: form-data; name=\"files[0]\"; filename=\"smartpot.jpg\"\r\n"
               "Content-Type: image/jpeg\r\n\r\n";
  }

  const size_t totalLen = bodyHead.length() + fileHead.length() + (hasImage ? jpgLen : 0) + bodyTail.length();
  client.println("POST " + path + " HTTP/1.1");
  client.println("Host: discord.com");
  client.println("Content-Type: multipart/form-data; boundary=" + boundary);
  client.println("Content-Length: " + String(totalLen));
  client.println("Connection: close");
  client.println();
  client.print(bodyHead);
  if (hasImage) {
    client.print(fileHead);
    size_t sent = 0;
    while (sent < jpgLen) {
      const size_t chunk = min((size_t)1024, jpgLen - sent);
      const size_t written = client.write(jpgData + sent, chunk);
      if (written == 0) {
        Serial.println("[DISCORD] Image upload stalled");
        client.stop();
        return false;
      }
      sent += written;
    }
  }
  client.print(bodyTail);

  // ===== อ่าน HTTP status line เพื่อยืนยันว่าส่งสำเร็จจริง =====
  const uint32_t t0 = millis();
  while (client.connected() && !client.available() && millis() - t0 < 5000) delay(10);
  const String statusLine = client.readStringUntil('\n');   // เช่น "HTTP/1.1 204 No Content"
  client.stop();

  int code = 0;
  const int sp = statusLine.indexOf(' ');
  if (sp > 0) code = statusLine.substring(sp + 1, sp + 4).toInt();

  Serial.println("[DISCORD] " + (statusLine.length() ? statusLine : String("no response")));
  return code >= 200 && code < 300;
}

// ===== สร้างข้อความรายงาน: ส่วนของ Node1 แสดง N/A เมื่อออฟไลน์ (ไม่โชว์ค่าเก่าค้าง) =====
const char *plantHealthName(uint8_t status) {
  static const char *const names[] = {
    "ใบปกติ",
    "ใบเหลืองขาดน้ำ",
    "ใบผิดปกติ"
  };
  return status < sizeof(names) / sizeof(names[0]) ? names[status] : "ไม่ทราบ";
}

const char *diseaseClassName(int classIndex) {
  static const char *const names[DISEASE_CLASS_COUNT] = {
    "โรคใบจุดแบคทีเรีย",
    "โรคใบจุดเซอร์โคสปอรา",
    "โรคใบหงิก",
    "ใบปกติ",
    "ภาวะขาดสารอาหาร",
    "โรคราแป้ง"
  };
  return classIndex >= 0 && classIndex < DISEASE_CLASS_COUNT
      ? names[classIndex] : "ไม่ทราบ";
}

String buildReport(const String &reason, bool haveStatus, const ControlStatus &status,
                   const Node1Snapshot &n1, bool node1Online, bool hasImage, uint16_t imageId) {
  String diseaseText = "N/A";
  if (node1Online && hasImage && n1.diseaseClass >= 0 &&
      n1.diseaseClass < DISEASE_CLASS_COUNT && n1.diseaseImageId == imageId)
    diseaseText = String(diseaseClassName(n1.diseaseClass)) + " (" +
        String(n1.diseaseConf * 100.0f, 1) + "%)";

  const bool n2 = haveStatus && status.node2Online;
  String msg = "🌿 **Smart Pot Report** (";
  msg += reason.length() ? reason : String("อัปเดตตามรอบเวลา");
  msg += ")";
  if (!node1Online) msg += "\n⚠️ Node1 (กล้อง) ออฟไลน์ — ไม่มีรูป/แสง/ผล AI";
  msg += "\n• ความชื้นดิน: ";
  msg += (n2 && status.soil >= 0) ? String(status.soil, 1) + "%" : String("N/A");
  msg += " | อุณหภูมิ: ";
  msg += n2 ? String(status.temp, 1) + "°C" : String("N/A");
  msg += "\n• แสง: ";
  msg += node1Online ? String(n1.lux, 1) + " lx" : String("N/A");
  msg += " | สถานะใบ: ";
  msg += node1Online ? String(plantHealthName(n1.plantStatus)) : String("N/A");
  msg += "\n• ผล AI โรคพริก: " + diseaseText;
  return msg;
}

// ===== รับคำสั่งและ Config ระยะไกลผ่าน MQTT =====
void onMqttMessage(char* topic, byte* payload, unsigned int length) {
  if (!topic || !payload) return;
  if (strcmp(topic, MQTT_TOPIC_CONFIG) == 0) {
    JsonDocument doc;
    if (deserializeJson(doc, payload, length) != DeserializationError::Ok) {
      Serial.println("[MQTT] Invalid config JSON");
      return;
    }
    const char* gw = doc["gateway_id"].as<const char*>();
    if (!gw || strcmp(gw, "GW_01") != 0) return;
    RuntimeConfig next = readRuntimeConfig();
    if (doc["target_soil_pct"].is<float>()) {
      const float target = doc["target_soil_pct"].as<float>();
      if (std::isfinite(target) && target >= 0.0f && target <= 100.0f) {
        next.targetSoilPct = target;
      }
    }
    if (doc["irrigation_enabled"].is<bool>()) {
      next.irrigationEnabled = doc["irrigation_enabled"].as<bool>();
    }
    writeRuntimeConfig(next.targetSoilPct, next.irrigationEnabled);
    Serial.printf("[MQTT] Config received: target=%.1f%% requested=%s; local arm required\n",
                  next.targetSoilPct, next.irrigationEnabled ? "true" : "false");
    return;
  }

  if (strcmp(topic, MQTT_TOPIC_CMD) == 0) {
    // Use an exact command object and a single-use boot/session token. An old
    // retained MQTT command cannot automatically start a new maintenance session.
    JsonDocument otaDoc;
    if (deserializeJson(otaDoc, payload, length) == DeserializationError::Ok && otaDoc.is<JsonObject>()) {
      const char* command = otaDoc["command"].as<const char*>();
      if (command && strcmp(command, "OTA_NODE2") == 0) {
        const char* gw = otaDoc["gateway_id"].as<const char*>();
        const char* token = otaDoc["request_token"].as<const char*>();
        if (mqtt.connected() && gw && strcmp(gw, "GW_01") == 0 && token && otaToken[0] &&
            strcmp(token, otaToken) == 0) requestRemoteOta();
        else Serial.println("[OTA] rejected: invalid gateway or request token");
        return;
      }
    }
    String msg;
    for (unsigned int i = 0; i < length; i++) msg += (char)payload[i];
    if (msg.indexOf("WATER_NOW") >= 0) {
      // Never bypass the local closed-loop safety logic.
      Serial.println("[MQTT] WATER_NOW rejected; automatic controller only");
    } else if (msg.indexOf("SNAP_NOW") >= 0) {
      requestNode1Snapshot("สั่งถ่ายภาพอัปเดตผ่าน Dashboard");
    }
  }
}

void ensureConnections() {
  static uint32_t lastWiFiAttempt = 0, lastMqttAttempt = 0;
  static bool wifiAttempted = false, mqttAttempted = false;
  static bool clockStarted = false;
  static bool psDisabled = false;   // WiFi modem sleep ปิดแล้วหรือยัง (รีเซ็ตเมื่อหลุด)
  static uint32_t lastClockLog = 0;
  const uint32_t now = millis();
  if (WiFi.status() != WL_CONNECTED) {
    if (!wifiAttempted || now - lastWiFiAttempt >= 10000) {
      wifiAttempted = true;
      lastWiFiAttempt = now;
      WiFi.begin(WIFI_SSID, WIFI_PASS);
    }
    psDisabled = false;
    return;
  }
  // ปิด WiFi modem sleep: ถ้าเปิดอยู่ วิทยุจะหลับระหว่าง beacon ทำให้ ESP-NOW รับ burst รูปจาก Node1 ไม่ครบ
  if (!psDisabled) {
    WiFi.setSleep(false);
    psDisabled = true;
    Serial.println("[WIFI] modem sleep disabled (reliable ESP-NOW RX)");
  }
  // Start SNTP asynchronously on network task; never block control task.
  if (!clockStarted) {
    configTime(0, 0, "pool.ntp.org", "time.google.com");
    clockStarted = true;
  }
  if (!mqttConfigured()) return;
  if (!cloudClockReady()) {
    if (now - lastClockLog >= 10000) {
      lastClockLog = now;
      Serial.println("[MQTT] Waiting for SNTP clock before TLS");
    }
    return;
  }
  if (!mqtt.connected() && (!mqttAttempted || now - lastMqttAttempt >= 5000)) {
    mqttAttempted = true;
    lastMqttAttempt = now;
    String clientId = "SmartPot-GW-" + String((uint32_t)ESP.getEfuseMac(), HEX);
    if (mqtt.connect(clientId.c_str(), MQTT_USERNAME, MQTT_PASSWORD)) {
      mqtt.subscribe(MQTT_TOPIC_CMD);
      mqtt.subscribe(MQTT_TOPIC_CONFIG);
      Serial.println("[MQTT] TLS + authentication connected");
    } else {
      Serial.printf("[MQTT] TLS/auth connection failed; state=%d\n", mqtt.state());
    }
  }
}

void setup() {
  // Relay OFF before any slow setup work; physical boot safety still required.
  pinMode(PIN_RELAY_PUMP, OUTPUT);
  digitalWrite(PIN_RELAY_PUMP, RELAY_ACTIVE_LOW ? HIGH : LOW);
  Serial.begin(115200);
  delay(2500); // รอพอร์ต USB-CDC ของ ESP32-S3 เชื่อมต่อกับคอมพิวเตอร์
  Serial.println("\n=== Smart Pot: Gateway (2 Sensor Nodes + TFLite RX) ===");

  // 1. แสดง MAC Address ทันที
  WiFi.mode(WIFI_STA);
  Serial.printf("[INFO] Gateway MAC: %s\n", WiFi.macAddress().c_str());

  // 2. ตั้งค่าขารีเลย์
  pinMode(PIN_RELAY_PUMP, OUTPUT);
  setPump(false, false);

  // 3. สแกนบัส I2C ทั้งหมดและเชื่อมต่อ AH172 (VL53L0X @ 0x29)
  // 3. เช็กการเชื่อมต่อ AH172 (0x29) และตั้งค่าความเสถียรของบัส I2C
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
  if (USE_FLOW_SENSOR) {
    pinMode(PIN_FLOW_PULSE, INPUT_PULLUP);
    attachInterrupt(digitalPinToInterrupt(PIN_FLOW_PULSE), onFlowPulse, FALLING);
  }
  Serial.printf("[DOSING] %s; rate=%.3f ml/s; armed=%d\n",
                USE_FLOW_SENSOR ? "FLOW_SENSOR" : "TIMED_PUMP", PUMP_RATE_ML_PER_SEC, int(IRRIGATION_ENABLE_PUMP_DEFAULT));

  imgBuffer = (uint8_t*)(psramFound() ? ps_malloc(MAX_IMAGE_SIZE) : malloc(MAX_IMAGE_SIZE));

  // Configure MQTT before the first connection attempt.
  if (mqttConfigured()) {
    wifiClient.setCACert(MQTT_ROOT_CA);
    wifiClient.setHandshakeTimeout(8);
    mqtt.setServer(MQTT_BROKER, MQTT_PORT);
    mqtt.setSocketTimeout(5);
  } else {
    Serial.println("[MQTT] Disabled: missing host, credentials or CA; no plaintext fallback");
  }
  Serial.println("[SAFE] Local serial a=arm after remote enable; d=disarm; use physical emergency stop");
  mqtt.setCallback(onMqttMessage);
  if (!mqtt.setBufferSize(1536)) {
    Serial.println("[MQTT] Buffer allocation failed");
  }

  // 5. เชื่อมต่อ Wi-Fi และตั้งค่า ESP-NOW สำหรับทั้ง Node 1 และ Node 2
  node2Queue = xQueueCreate(1, sizeof(Node2Sample));
  tankQueue = xQueueCreate(1, sizeof(TankSample));
  statusQueue = xQueueCreate(1, sizeof(ControlStatus));
  eventQueue = xQueueCreate(8, sizeof(Event));
  otaRxQueue = xQueueCreate(4, sizeof(remoteota::Packet));
  if (!otaRxQueue) Serial.println("[OTA] disabled: queue allocation failed");
  if (!node2Queue || !tankQueue || !statusQueue || !eventQueue) {
    Serial.println("[FAULT] Queue allocation failed; pump disabled");
    return;
  }
  // Preserve initial association/channel discovery before ESP-NOW init.
  WiFi.begin(WIFI_SSID, WIFI_PASS);
  const uint32_t wifiStart = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - wifiStart < 10000) delay(100);
  Serial.printf("[INFO] WiFi Channel: %ld\n", (long)WiFi.channel());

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
  // Network task never owns the pump or flow meter.
  ensureConnections();
  if (mqtt.connected()) mqtt.loop();
  serviceRemoteOta();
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
  bool upload = false;
  size_t uploadLen = 0;
  uint16_t uploadId = 0;
  portENTER_CRITICAL(&imageMux);
  if (imageReadyToUpload && !imageUploading) {
    imageReadyToUpload = false;
    imageUploading = true;
    upload = true;
    uploadLen = imgTotalBytes;
    uploadId = currentImgId;
  }
  portEXIT_CRITICAL(&imageMux);
  if (upload) {
    Serial.printf("[IMG] #%u complete, %u bytes — uploading to Discord\n", uploadId, (unsigned)uploadLen);
    const auto n1 = readNode1();
    const bool node1Online = n1.seenMs != 0 && millis() - n1.seenMs <= NODE_STALE_MS;
    const String msg = buildReport(pendingDiscordReason, haveStatus, status,
                                   n1, node1Online, true, uploadId);
    sendDiscordWithImage(msg, imgBuffer, uploadLen);
    portENTER_CRITICAL(&imageMux);
    imageUploading = false;
    portEXIT_CRITICAL(&imageMux);
    pendingDiscordReason = "";
    snapshotRequestedMs = 0;
    lastDiscordReportMs = millis();
  }

  // ===== Gateway คุมการถ่ายภาพ: ตั้งเวลา + ส่งคำสั่งซ้ำถ้า Node1 ไม่เริ่มส่งรูป =====
  {
    const uint32_t t = millis();
    portENTER_CRITICAL(&imageMux);
    const bool imageBusy = imageReadyToUpload || imageUploading;
    const bool receiving = imageStarted && receivedChunks < expectedChunks &&
                           t - lastChunkMs < IMAGE_STALL_MS;
    portEXIT_CRITICAL(&imageMux);
    const auto n1 = readNode1();
    const bool node1Online = n1.seenMs != 0 && t - n1.seenMs <= NODE_STALE_MS;

    if (snapshotRequestedMs != 0) {
      // มีคำขอค้างอยู่: ถ้ายังไม่มี chunk เข้ามาเลยหลังสั่ง ให้ส่งคำสั่งซ้ำ (Node1 ที่กำลังถ่ายอยู่จะไม่ถูกสั่งซ้ำ)
      const bool noChunkSinceRequest = (int32_t)(lastChunkMs - snapshotRequestedMs) < 0;
      if (noChunkSinceRequest && !receiving && snapshotAttempts < SNAPSHOT_MAX_TRIES &&
          t - snapshotCmdSentMs >= SNAPSHOT_RETRY_MS) {
        ++snapshotAttempts;
        snapshotCmdSentMs = t;
        Serial.printf("[SNAP] no image yet — resend command (%u/%u)\n",
                      (unsigned)snapshotAttempts, (unsigned)SNAPSHOT_MAX_TRIES);
        sendSnapCommand();
      }
    } else if (!imageBusy && node1Online && WiFi.status() == WL_CONNECTED &&
               (!scheduleStarted || t - lastScheduledSnapMs >= PHOTO_SCHEDULE_MS)) {
      Serial.println("[SNAP] scheduled snapshot");
      requestNode1Snapshot("อัปเดตตามรอบเวลา");
    }
  }

  // ===== Fallback: ถ้ารูปจาก Node1 ไม่มา/มาไม่ครบ → ส่งรายงานข้อความล้วนจากข้อมูล Node2 =====
  {
    const uint32_t t = millis();
    portENTER_CRITICAL(&imageMux);
    const bool imageBusy = imageReadyToUpload || imageUploading;
    const bool stalled = imageStarted && !imageBusy && receivedChunks < expectedChunks &&
                         t - lastChunkMs >= IMAGE_STALL_MS && (int32_t)currentImgId != stalledReportedId;
    const uint16_t gotChunks = receivedChunks, wantChunks = expectedChunks, stalledId = currentImgId;
    portEXIT_CRITICAL(&imageMux);

    const auto n1 = readNode1();
    const bool node1Online = n1.seenMs != 0 && t - n1.seenMs <= NODE_STALE_MS;
    const bool snapTimedOut = snapshotRequestedMs != 0 && t - snapshotRequestedMs >= SNAPSHOT_TIMEOUT_MS;
    const bool periodicDue  = t - lastDiscordReportMs >= FALLBACK_REPORT_MS;

    if (!imageBusy && (stalled || snapTimedOut || periodicDue)) {
      String reason = pendingDiscordReason.length() ? pendingDiscordReason : String("อัปเดตตามรอบเวลา");
      if (stalled) {
        stalledReportedId = stalledId;
        reason += " (รูปจาก Node1 ส่งไม่ครบ " + String(gotChunks) + "/" + String(wantChunks) + " ชิ้น)";
        Serial.printf("[IMG] #%u incomplete %u/%u chunks — sending text-only report\n",
                      stalledId, gotChunks, wantChunks);
      } else if (!node1Online) {
        reason += " (Node1 ออฟไลน์)";
      } else {
        reason += " (ไม่ได้รับรูปจาก Node1)";
        Serial.println("[IMG] no image received — sending text-only report");
      }
      sendDiscordWithImage(buildReport(reason, haveStatus, status, n1, node1Online, false, 0),
                           nullptr, 0);
      pendingDiscordReason = "";
      snapshotRequestedMs = 0;
      lastDiscordReportMs = t;
    }
  }
  const uint32_t now = millis();
  if (now - lastPublishTime >= 5000) {
    lastPublishTime = now;
    if (statusQueue && xQueuePeek(statusQueue, &status, 0) == pdTRUE) {
      const auto n1 = readNode1();
      const uint32_t publishNow = millis();
      JsonDocument doc;
      doc["gateway_id"] = "GW_01";
      doc["soil_pct"] = status.soil;
      doc["soil_raw"] = status.soilRaw;
      doc["temp_c"] = status.temp;
      doc["water_pct"] = status.tank;
      doc["pump_on"] = status.pumpOn;
      doc["pump_activation_count"] = status.pumpActivationCount;
      doc["node1_online"] = n1.seenMs != 0 && publishNow - n1.seenMs <= NODE_STALE_MS;
      doc["node1_lux"] = n1.lux;
      doc["ai_status"] = n1.plantStatus;
      doc["ai_conf"] = n1.aiConf;
      doc["disease_class"] = n1.diseaseClass;
      doc["disease_conf"] = n1.diseaseConf;
      doc["node2_online"] = status.node2Online;
      doc["dosing_mode"] = USE_FLOW_SENSOR ? "FLOW_SENSOR" : "TIMED_PUMP";
      // Configured availability, not a self-test of sensor health.
      doc["flow_sensor_available"] = USE_FLOW_SENSOR;
      const bool rateValid = irrigation::validPumpRate(PUMP_RATE_ML_PER_SEC);
      if (USE_FLOW_SENSOR) {
        doc["flow_lpm"] = status.flowLpm;
        doc["session_water_ml"] = status.sessionMl;
        doc["total_water_ml"] = status.totalMl;
        doc["estimated_session_water_ml"] = nullptr;
        doc["estimated_total_water_ml"] = nullptr;
        doc["pump_rate_ml_s"] = nullptr;
        doc["pump_runtime_ms"] = nullptr;
      } else {
        doc["flow_lpm"] = nullptr;
        doc["session_water_ml"] = nullptr;
        doc["total_water_ml"] = nullptr;
        if (rateValid) {
          doc["estimated_session_water_ml"] = status.sessionMl;
          doc["estimated_total_water_ml"] = status.totalMl;
          doc["pump_rate_ml_s"] = PUMP_RATE_ML_PER_SEC;
        } else {
          doc["estimated_session_water_ml"] = nullptr;
          doc["estimated_total_water_ml"] = nullptr;
          doc["pump_rate_ml_s"] = nullptr;
        }
        doc["pump_runtime_ms"] = status.pumpRuntimeMs;
      }
      doc["uptime_ms"] = status.nowMs;
      doc["controller_state"] = status.decision.state;
      doc["controller_reason"] = status.decision.reason;
      doc["target_soil_pct"] = status.targetSoilPct;
      doc["dose_ml"] = status.decision.doseMl;
      doc["preview_dose_ml"] = status.decision.previewMl;
      doc["moisture_error_pp"] = status.decision.error;
      doc["sensors_fresh"] = status.decision.fresh;
      doc["irrigation_enabled"] = status.irrigationEnabled;
      doc["node2_ota_status"] = !remoteota::configured() || !otaRxQueue ? "DISABLED" : otaStageName();
      doc["node2_ota_ip"] = nullptr;
      doc["node2_ota_port"] = nullptr;
      doc["node2_firmware_version"] = nullptr;
      if (otaStage == OtaStage::READY && millis() - otaLastActivity < remoteota::READY_STALE_MS) {
        doc["node2_ota_ip"] = otaIp;
        doc["node2_ota_port"] = 3232;
        doc["node2_firmware_version"] = otaFirmware;
      }
      doc["node2_ota_request_token"] = nullptr;
      if (remoteota::configured() && otaRxQueue && otaStage == OtaStage::IDLE && otaToken[0])
        doc["node2_ota_request_token"] = otaToken;
      doc["ota_pump_inhibit"] = status.otaInhibited;
      char jsonBuf[1280];
      if (measureJson(doc) < sizeof(jsonBuf)) {
        serializeJson(doc, jsonBuf, sizeof(jsonBuf));
        Serial.printf("[MQTT TX] %s\n", jsonBuf);
        if (mqtt.connected() && !mqtt.publish(MQTT_TOPIC_DATA, jsonBuf))
          Serial.println("[MQTT] Publish failed");
      } else Serial.println("[MQTT] JSON too large");
    }
  }
  if (Serial.available()) {
    const char cmd = Serial.read();
    static uint8_t manualIndex = 0;
    static bool manualInvalid = false;
    static const char manualWord[] = "WATER";
    if (cmd == 'd') {
      // Stop remains available even during an incomplete manual command.
      manualIndex = 0;
      manualInvalid = false;
      setLocalArming(false);
      Serial.println("[SAFE] Disarmed");
    } else if (manualIndex || manualInvalid || cmd == 'W') {
      if (cmd == '\r' || cmd == '\n') {
        if (!manualInvalid && manualIndex == sizeof(manualWord) - 1) requestManualWater();
        else Serial.println("[MANUAL] use exact WATER followed by Enter");
        manualIndex = 0;
        manualInvalid = false;
      } else if (!manualInvalid && manualIndex < sizeof(manualWord) - 1 && cmd == manualWord[manualIndex]) {
        ++manualIndex;
      } else {
        manualInvalid = true;
      }
    } else if (cmd == 'm') {
      Serial.printf("[INFO] Gateway MAC: %s | Channel: %ld\n", WiFi.macAddress().c_str(), (long)WiFi.channel());
    } else if (cmd == 's') {
      requestNode1Snapshot("ทดสอบถ่ายภาพผ่าน Serial");
    } else if (cmd == 'o') {
      requestRemoteOta(); // Local Gateway fallback: no USB access to Node 2.
    } else if (cmd == 'u') {
      releaseRemoteOta(); // Operator must verify Node 2 resumed normal mode.
    } else if (cmd == 'a' && controlTaskHandle) {
      if (!readRuntimeConfig().otaInhibit && !readRuntimeConfig().manualMode && mqtt.connected() && readRuntimeConfig().irrigationEnabled) {
        setLocalArming(true);
        Serial.println("[SAFE] Locally armed; watering may start immediately if soil is dry");
      } else Serial.println("[SAFE] Arm refused: manual/maintenance lock or missing authenticated MQTT/remote enable");
    } else if (cmd == 'r' && controlTaskHandle) {
      // Local reset only; inspect equipment before requesting a restart.
      xTaskNotifyGive(controlTaskHandle);
    }
  }
  delay(10);
}