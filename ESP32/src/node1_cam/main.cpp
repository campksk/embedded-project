// ===== ไฟล์: ESP32/src/node1_cam/main.cpp (Sensor Node 1: ESP32-WROVER-CAM) =====
#include <Arduino.h>
#include "esp_camera.h"
#include "img_converters.h"
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <TensorFlowLite_ESP32.h>
#include "protocol.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/micro_error_reporter.h"
#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/schema/schema_generated.h"
#include "model_data.h"

#ifndef WIFI_SSID
#define WIFI_SSID "YOUR_WIFI_SSID"
#endif

// ===== 1. ตั้งค่า MAC Address ของ Gateway และชื่อ Wi-Fi เพื่อล็อก Channel =====
uint8_t gatewayMAC[]          = {0x8C, 0x45, 0x98, 0x90, 0x62, 0xBC}; // MAC ของ ESP32-S3 Gateway
const char* targetSSID        = WIFI_SSID;
const uint8_t fallbackChannel = 1;

// ===== 2. พินกล้อง OV3660 =====
#define PWDN_GPIO_NUM    -1
#define RESET_GPIO_NUM   -1
#define XCLK_GPIO_NUM    21
#define SIOD_GPIO_NUM    26
#define SIOC_GPIO_NUM    27
#define Y9_GPIO_NUM      35
#define Y8_GPIO_NUM      34
#define Y7_GPIO_NUM      39
#define Y6_GPIO_NUM      36
#define Y5_GPIO_NUM      19
#define Y4_GPIO_NUM      18
#define Y3_GPIO_NUM       5
#define Y2_GPIO_NUM       4
#define VSYNC_GPIO_NUM   25
#define HREF_GPIO_NUM    23
#define PCLK_GPIO_NUM    22

// ===== 3. พินเซนเซอร์แสง BH1750FVI (Software Open-Drain I2C ไม่แย่ง Interrupt กล้อง) =====
#define I2C_SDA_PIN      14   // หากไม่พบอุปกรณ์ให้ลองสลับสาย 14 <-> 13 หรือย้ายไป 32 / 33
#define I2C_SCL_PIN      13
uint8_t bh1750Addr       = 0x23;

// ตั้งรอบเวลาส่งข้อมูล
const unsigned long TELEMETRY_INTERVAL_MS = 15000;   // ส่งค่าแสง + สถานะ AI ทุก 15 วินาที
// ถ่ายภาพเมื่อ Gateway สั่งเท่านั้น (Gateway เป็นผู้ตั้งเวลาและ retry)

unsigned long lastTelemetryTime = 0;
uint16_t currentImageId         = 0;
volatile bool triggerSnapNow    = false;
volatile bool sendDone          = false;
volatile bool sendSuccess       = false;

bool hasBH1750                 = false;
uint8_t lastPlantStatus         = PLANT_HEALTHY;
float lastAiConfidence          = 0.90f;
bool chiliClassifierReady       = false;

constexpr size_t CHILI_INPUT_WIDTH       = 96;
constexpr size_t CHILI_INPUT_HEIGHT      = 96;
constexpr size_t CHILI_TENSOR_ARENA_SIZE = 512 * 1024;

tflite::MicroInterpreter *chiliInterpreter = nullptr;
TfLiteTensor *chiliInput                   = nullptr;
TfLiteTensor *chiliOutput                  = nullptr;
uint8_t *chiliTensorArena                  = nullptr;

// ===== Software Open-Drain I2C สำหรับ BH1750FVI =====
void bbI2cDelay() { delayMicroseconds(5); } // ~100 kHz
void bbSdaHigh()  { pinMode(I2C_SDA_PIN, INPUT_PULLUP); }
void bbSdaLow()   { pinMode(I2C_SDA_PIN, OUTPUT); digitalWrite(I2C_SDA_PIN, LOW); }
void bbSclHigh()  { pinMode(I2C_SCL_PIN, INPUT_PULLUP); }
void bbSclLow()   { pinMode(I2C_SCL_PIN, OUTPUT); digitalWrite(I2C_SCL_PIN, LOW); }

void bbI2cStart() {
  bbSdaHigh(); bbSclHigh(); bbI2cDelay();
  bbSdaLow();  bbI2cDelay();
  bbSclLow();  bbI2cDelay();
}

void bbI2cStop() {
  bbSdaLow();  bbI2cDelay();
  bbSclHigh(); bbI2cDelay();
  bbSdaHigh(); bbI2cDelay();
}

bool bbI2cWriteByte(uint8_t data) {
  for (uint8_t mask = 0x80; mask != 0; mask >>= 1) {
    if (data & mask) bbSdaHigh();
    else bbSdaLow();
    bbI2cDelay();
    bbSclHigh(); bbI2cDelay();
    bbSclLow();  bbI2cDelay();
  }
  bbSdaHigh(); bbI2cDelay();
  bbSclHigh(); bbI2cDelay();
  bool ack = (digitalRead(I2C_SDA_PIN) == LOW);
  bbSclLow();  bbI2cDelay();
  return ack;
}

uint8_t bbI2cReadByte(bool ack) {
  uint8_t data = 0;
  bbSdaHigh();
  for (uint8_t i = 0; i < 8; i++) {
    data <<= 1;
    bbI2cDelay();
    bbSclHigh(); bbI2cDelay();
    if (digitalRead(I2C_SDA_PIN) == HIGH) data |= 1;
    bbSclLow();
  }
  if (ack) bbSdaLow();
  else bbSdaHigh();
  bbI2cDelay();
  bbSclHigh(); bbI2cDelay();
  bbSclLow();  bbI2cDelay();
  bbSdaHigh();
  return data;
}

bool bh1750WriteCmd(uint8_t addr, uint8_t cmd) {
  bbI2cStart();
  bool ok = bbI2cWriteByte((addr << 1) | 0) && bbI2cWriteByte(cmd);
  bbI2cStop();
  return ok;
}

bool initBH1750() {
  bbSdaHigh();
  bbSclHigh();
  delay(10);

  const uint8_t candidates[2] = {0x23, 0x5C};
  uint8_t foundAddr = 0;
  for (uint8_t addr : candidates) {
    bbI2cStart();
    bool ack = bbI2cWriteByte((addr << 1) | 0);
    bbI2cStop();
    if (ack) {
      Serial.printf("[I2C-SW] พบ BH1750 ที่ Address: 0x%02X\n", addr);
      foundAddr = addr;
      break;
    }
  }

  if (foundAddr == 0) return false;
  bh1750Addr = foundAddr;

  if (!bh1750WriteCmd(bh1750Addr, 0x01)) return false; // Power On
  delay(10);
  bh1750WriteCmd(bh1750Addr, 0x07);                    // Reset Data Register
  delay(10);
  if (!bh1750WriteCmd(bh1750Addr, 0x10)) return false; // Continuous High-Res Mode (1 lx)

  delay(180); // รอเซนเซอร์แปลงค่าแสงรอบแรก
  return true;
}

float readBH1750Lux() {
  if (!hasBH1750) {
    hasBH1750 = initBH1750();
    if (!hasBH1750) return -1.0f;
  }

  bbI2cStart();
  if (!bbI2cWriteByte((bh1750Addr << 1) | 1)) {
    bbI2cStop();
    hasBH1750 = false;
    return -1.0f;
  }
  uint8_t msb = bbI2cReadByte(true);
  uint8_t lsb = bbI2cReadByte(false);
  bbI2cStop();

  uint16_t raw = ((uint16_t)msb << 8) | lsb;
  return raw / 1.2f;
}

// ===== ESP-NOW Callbacks =====
#if defined(ESP_ARDUINO_VERSION) && ESP_ARDUINO_VERSION >= ESP_ARDUINO_VERSION_VAL(3, 1, 0)
void onDataSent(const wifi_tx_info_t *info, esp_now_send_status_t status) {
  sendSuccess = (status == ESP_NOW_SEND_SUCCESS);
  sendDone = true;
}
void onDataRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  if (len >= 1 && data[0] == HEADER_CMD_SNAP) triggerSnapNow = true;
}
#else
void onDataSent(const uint8_t *mac_addr, esp_now_send_status_t status) {
  sendSuccess = (status == ESP_NOW_SEND_SUCCESS);
  sendDone = true;
}
void onDataRecv(const uint8_t *mac_addr, const uint8_t *data, int len) {
  if (len >= 1 && data[0] == HEADER_CMD_SNAP) triggerSnapNow = true;
}
#endif

bool sendPacketReliable(const uint8_t *payload, size_t len, int retries = 3) {
  for (int i = 0; i < retries; i++) {
    sendDone = false;
    sendSuccess = false;
    if (esp_now_send(gatewayMAC, payload, len) == ESP_OK) {
      unsigned long t0 = millis();
      while (!sendDone && (millis() - t0 < 50)) delay(1);
      if (sendDone && sendSuccess) return true;
    }
    delay(4);
  }
  return false;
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

bool initCamera() {
  camera_config_t config = {};
  config.ledc_channel  = LEDC_CHANNEL_0;
  config.ledc_timer    = LEDC_TIMER_0;
  config.sccb_i2c_port = 0;

  config.pin_d0 = Y2_GPIO_NUM; config.pin_d1 = Y3_GPIO_NUM;
  config.pin_d2 = Y4_GPIO_NUM; config.pin_d3 = Y5_GPIO_NUM;
  config.pin_d4 = Y6_GPIO_NUM; config.pin_d5 = Y7_GPIO_NUM;
  config.pin_d6 = Y8_GPIO_NUM; config.pin_d7 = Y9_GPIO_NUM;
  config.pin_xclk  = XCLK_GPIO_NUM;  config.pin_pclk  = PCLK_GPIO_NUM;
  config.pin_vsync = VSYNC_GPIO_NUM; config.pin_href  = HREF_GPIO_NUM;
  config.pin_sccb_sda = SIOD_GPIO_NUM; config.pin_sccb_scl = SIOC_GPIO_NUM;
  config.pin_pwdn  = PWDN_GPIO_NUM;  config.pin_reset = RESET_GPIO_NUM;
  config.xclk_freq_hz = 20000000;
  config.pixel_format = PIXFORMAT_JPEG;
  config.grab_mode    = CAMERA_GRAB_LATEST;

  if (psramFound()) {
    config.frame_size   = FRAMESIZE_QVGA;
    config.jpeg_quality = 14;
    config.fb_count     = 2;
    config.fb_location  = CAMERA_FB_IN_PSRAM;
  } else {
    config.frame_size   = FRAMESIZE_QQVGA;
    config.jpeg_quality = 16;
    config.fb_count     = 1;
    config.fb_location  = CAMERA_FB_IN_DRAM;
  }

  if (esp_camera_init(&config) != ESP_OK) return false;
  sensor_t *s = esp_camera_sensor_get();
  if (s->id.PID == OV3660_PID) {
    s->set_vflip(s, 1);
    s->set_brightness(s, 1);
    s->set_saturation(s, -2);
  }
  return true;
}

bool initChiliClassifier() {
  const tflite::Model *model = tflite::GetModel(chili_disease_model);
  if (model->version() != TFLITE_SCHEMA_VERSION) {
    Serial.printf("[AI] Model schema %d is not supported (expected %d)\n",
                  model->version(), TFLITE_SCHEMA_VERSION);
    return false;
  }

  if (!psramFound()) {
    Serial.println("[AI] PSRAM is required for the TensorFlow Lite arena");
    return false;
  }

  chiliTensorArena = (uint8_t*)heap_caps_aligned_alloc(
    16, CHILI_TENSOR_ARENA_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!chiliTensorArena) {
    Serial.println("[AI] Tensor arena allocation failed");
    return false;
  }

  static tflite::MicroMutableOpResolver<12> resolver;
  if (resolver.AddConv2D() != kTfLiteOk ||
      resolver.AddDepthwiseConv2D() != kTfLiteOk ||
      resolver.AddAveragePool2D() != kTfLiteOk ||
      resolver.AddMaxPool2D() != kTfLiteOk ||
      resolver.AddMean() != kTfLiteOk ||
      resolver.AddReshape() != kTfLiteOk ||
      resolver.AddAdd() != kTfLiteOk ||
      resolver.AddLogistic() != kTfLiteOk ||
      resolver.AddFullyConnected() != kTfLiteOk ||
      resolver.AddSoftmax() != kTfLiteOk ||
      resolver.AddQuantize() != kTfLiteOk ||
      resolver.AddDequantize() != kTfLiteOk) {
    Serial.println("[AI] Failed to register model operators");
    free(chiliTensorArena);
    chiliTensorArena = nullptr;
    return false;
  }

  static tflite::MicroErrorReporter micro_error_reporter;
  static tflite::MicroInterpreter interpreter(
    model, resolver, chiliTensorArena, CHILI_TENSOR_ARENA_SIZE, &micro_error_reporter);
  chiliInterpreter = &interpreter;

  if (chiliInterpreter->AllocateTensors() != kTfLiteOk) {
    Serial.println("[AI] AllocateTensors failed; increase CHILI_TENSOR_ARENA_SIZE");
    return false;
  }

  chiliInput  = chiliInterpreter->input(0);
  chiliOutput = chiliInterpreter->output(0);
  if (!chiliInput || !chiliOutput ||
      chiliInput->type != kTfLiteInt8 || chiliInput->dims->size != 4 ||
      chiliInput->dims->data[1] != CHILI_INPUT_HEIGHT ||
      chiliInput->dims->data[2] != CHILI_INPUT_WIDTH ||
      chiliInput->dims->data[3] != 3 || chiliInput->params.scale <= 0.0f ||
      chiliOutput->type != kTfLiteInt8 || chiliOutput->dims->size != 2 ||
      chiliOutput->dims->data[1] < 2 ||
      chiliOutput->params.scale <= 0.0f) {
    Serial.println("[AI] Model tensor shape or quantization is incompatible");
    return false;
  }

  Serial.printf("[AI] TFLite model ready: %ux%u RGB, %d classes (zero_point=%d)\n",
                CHILI_INPUT_WIDTH, CHILI_INPUT_HEIGHT,
                chiliOutput->dims->data[1], chiliInput->params.zero_point);
  return true;
}

bool predictChiliDisease(const uint8_t *rgb, size_t sourceWidth, size_t sourceHeight,
                         uint8_t &classOut, float &confidenceOut) {
  if (!chiliInterpreter || !chiliInput || !chiliOutput || !rgb ||
      sourceWidth == 0 || sourceHeight == 0) {
    return false;
  }

  const bool zeroToOneRange = (chiliInput->params.zero_point <= -64);

  for (size_t y = 0; y < CHILI_INPUT_HEIGHT; y++) {
    const size_t sourceY = y * sourceHeight / CHILI_INPUT_HEIGHT;
    for (size_t x = 0; x < CHILI_INPUT_WIDTH; x++) {
      const size_t sourceX     = x * sourceWidth / CHILI_INPUT_WIDTH;
      const size_t sourceIndex = (sourceY * sourceWidth + sourceX) * 3;
      const size_t inputIndex  = (y * CHILI_INPUT_WIDTH + x) * 3;
      for (size_t channel = 0; channel < 3; channel++) {
        const float px = static_cast<float>(rgb[sourceIndex + channel]);
        const float normalized = zeroToOneRange ? (px / 255.0f) : ((px / 127.5f) - 1.0f);
        int32_t quantized = lroundf(normalized / chiliInput->params.scale) +
                            chiliInput->params.zero_point;
        quantized = constrain(quantized, -128, 127);
        chiliInput->data.int8[inputIndex + channel] = static_cast<int8_t>(quantized);
      }
    }
  }

  if (chiliInterpreter->Invoke() != kTfLiteOk) {
    Serial.println("[AI] Model inference failed");
    return false;
  }

  const uint8_t numClasses = static_cast<uint8_t>(chiliOutput->dims->data[1]);
  uint8_t bestClass        = 0;
  float bestConfidence     = -1.0f;
  for (uint8_t i = 0; i < numClasses; i++) {
    const float confidence =
      (chiliOutput->data.int8[i] - chiliOutput->params.zero_point) *
      chiliOutput->params.scale;
    if (confidence > bestConfidence) {
      bestConfidence = confidence;
      bestClass      = i;
    }
  }
  if (bestConfidence < 0.0f || bestConfidence > 1.0f) {
    Serial.println("[AI] Model returned an invalid confidence");
    return false;
  }

  classOut      = bestClass;
  confidenceOut = bestConfidence;
  return true;
}

void analyzeLeafHealth(const uint8_t *rgbBuf, size_t width, size_t height,
                       uint8_t &statusOut, float &confOut) {
  const size_t rgbLen = width * height * 3;
  uint32_t greenPixels = 0;
  uint32_t yellowBrownPixels = 0;

  for (size_t i = 0; i < rgbLen; i += 12) {
    uint8_t r = rgbBuf[i];
    uint8_t g = rgbBuf[i + 1];
    uint8_t b = rgbBuf[i + 2];

    if (g > r + 15 && g > b + 15 && g > 45) {
      greenPixels++;
    } else if (r > 90 && g > 70 && b < 65 && abs((int)r - (int)g) < 45) {
      yellowBrownPixels++;
    }
  }

  uint32_t leafTotal = greenPixels + yellowBrownPixels;
  if (leafTotal > 50) {
    float stressRatio = (float)yellowBrownPixels / (float)leafTotal;
    if (stressRatio > 0.45f) {
      statusOut = PLANT_ABNORMAL;
      confOut   = min(0.98f, 0.65f + stressRatio * 0.5f);
    } else if (stressRatio > 0.25f) {
      statusOut = PLANT_DRY_STRESS;
      confOut   = min(0.95f, 0.60f + stressRatio * 0.6f);
    } else {
      statusOut = PLANT_HEALTHY;
      confOut   = min(0.99f, 0.75f + (1.0f - stressRatio) * 0.2f);
    }
  } else {
    statusOut = PLANT_HEALTHY;
    confOut   = 0.75f;
  }
}

void sendTelemetry() {
  TelemetryPacket pkt;
  pkt.header        = HEADER_TELEMETRY;
  pkt.node_id       = NODE_ID_VISION;
  pkt.lux           = readBH1750Lux();
  pkt.plant_status  = lastPlantStatus;
  pkt.ai_confidence = lastAiConfidence;
  pkt.uptime_sec    = millis() / 1000;

  bool ok = sendPacketReliable((uint8_t*)&pkt, sizeof(pkt));
  Serial.printf("[NODE 1] Lux: %.1f lx | AI Status: %u (%.0f%%) | TX: %s\n",
                pkt.lux, pkt.plant_status, pkt.ai_confidence * 100.0f, ok ? "OK" : "FAIL");
}

void captureAndSendImage() {
  camera_fb_t *stale = esp_camera_fb_get();
  if (stale) esp_camera_fb_return(stale);

  camera_fb_t *fb = esp_camera_fb_get();
  if (!fb) return;

  currentImageId++;
  uint8_t predictedClass     = 0;
  float predictionConfidence = 0.0f;
  bool hasPrediction         = false;
  const size_t rgbLen        = (size_t)fb->width * fb->height * 3;
  uint8_t *rgbBuf            = (uint8_t*)ps_malloc(rgbLen);

  if (!rgbBuf) {
    Serial.println("[AI] RGB image allocation failed");
    lastPlantStatus  = PLANT_HEALTHY;
    lastAiConfidence = 0.80f;
  } else if (!fmt2rgb888(fb->buf, fb->len, PIXFORMAT_JPEG, rgbBuf)) {
    Serial.println("[AI] JPEG-to-RGB conversion failed");
    lastPlantStatus  = PLANT_HEALTHY;
    lastAiConfidence = 0.75f;
  } else {
    analyzeLeafHealth(rgbBuf, fb->width, fb->height, lastPlantStatus, lastAiConfidence);
    if (chiliClassifierReady) {
      hasPrediction = predictChiliDisease(
        rgbBuf, fb->width, fb->height, predictedClass, predictionConfidence);
    }
    if (chiliClassifierReady && !hasPrediction) {
      Serial.println("[AI] Classification unavailable for this image");
    }
  }
  free(rgbBuf);

  if (hasPrediction) {
    DiseaseResultPacket result;
    result.header      = HEADER_DISEASE_RESULT;
    result.image_id    = currentImageId;
    result.class_index = predictedClass;
    result.confidence  = predictionConfidence;
    if (sendPacketReliable((uint8_t*)&result, sizeof(result))) {
      Serial.printf("[AI] Image #%u class %u (%.1f%%)\n", currentImageId,
                    predictedClass, predictionConfidence * 100.0f);
    } else {
      Serial.println("[AI] Failed to send classification result");
    }
  }

  uint16_t totalChunks = (fb->len + CHUNK_DATA_SIZE - 1) / CHUNK_DATA_SIZE;
  Serial.printf("[NODE 1] Sending Image #%u (%u bytes, %u chunks)...\n",
                currentImageId, fb->len, totalChunks);

  ImageChunkPacket chunkPkt;
  chunkPkt.header       = HEADER_IMG_CHUNK;
  chunkPkt.node_id      = NODE_ID_VISION;
  chunkPkt.image_id     = currentImageId;
  chunkPkt.total_chunks = totalChunks;

  for (uint16_t i = 0; i < totalChunks; i++) {
    size_t offset    = (size_t)i * CHUNK_DATA_SIZE;
    uint16_t copyLen = min((size_t)CHUNK_DATA_SIZE, fb->len - offset);
    chunkPkt.chunk_index = i;
    chunkPkt.payload_len = copyLen;
    memcpy(chunkPkt.data, fb->buf + offset, copyLen);

    if (!sendPacketReliable((uint8_t*)&chunkPkt, sizeof(ImageChunkPacket) - CHUNK_DATA_SIZE + copyLen)) {
      Serial.printf("[NODE 1] Chunk %u failed, aborting image\n", i);
      break;
    }
  }
  esp_camera_fb_return(fb);
  sendTelemetry();
}

void setup() {
  Serial.begin(115200);
  Serial.println("\n=== Smart Pot: Node 1 (Production) ===");

  if (!initCamera()) {
    Serial.println("[ERR]  Camera init failed, restarting...");
    delay(2000);
    ESP.restart();
  }
  chiliClassifierReady = initChiliClassifier();
  if (!chiliClassifierReady) {
    Serial.println("[AI] Classifier disabled; camera image transfer remains enabled");
  }

  hasBH1750 = initBH1750();
  Serial.println(hasBH1750 ? "[OK]   BH1750FVI ready (SDA=14, SCL=13)"
                           : "[WARN] BH1750FVI not found (SDA=14, SCL=13)");

  WiFi.mode(WIFI_STA);
  WiFi.disconnect();
  uint8_t ch = detectRouterChannel(targetSSID);
  esp_wifi_set_promiscuous(true);
  esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
  esp_wifi_set_promiscuous(false);
  Serial.printf("[WIFI] Node 1 MAC: %s | Channel: %u\n", WiFi.macAddress().c_str(), ch);

  if (esp_now_init() != ESP_OK) {
    Serial.println("[ERR]  ESP-NOW init failed");
    return;
  }
  esp_now_register_send_cb(onDataSent);
  esp_now_register_recv_cb(onDataRecv);

  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, gatewayMAC, 6);
  peer.channel = 0;
  peer.encrypt = false;
  esp_now_add_peer(&peer);

  // ไม่ถ่ายภาพตอนบูต: ส่ง telemetry ให้ Gateway เห็นว่าออนไลน์ แล้วรอคำสั่งถ่ายภาพ
  sendTelemetry();
  lastTelemetryTime = millis();
}

void loop() {
  unsigned long now = millis();
  if (triggerSnapNow) {
    triggerSnapNow    = false;
    lastTelemetryTime = now;
    captureAndSendImage();
    triggerSnapNow    = false;   // ทิ้งคำสั่งซ้ำที่เข้ามาระหว่างถ่าย (retry จาก Gateway) กันถ่ายซ้ำ
    lastTelemetryTime = millis();
  } else if (now - lastTelemetryTime >= TELEMETRY_INTERVAL_MS) {
    lastTelemetryTime = now;
    sendTelemetry();
  }
  delay(20);
}