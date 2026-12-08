#pragma once
#include <Arduino.h>

#define NODE_ID_VISION        1
#define NODE_ID_SOIL_TEMP     2

#define HEADER_TELEMETRY      0x01
#define HEADER_IMG_CHUNK      0x02
#define HEADER_CMD_SNAP       0x03
#define HEADER_NODE2_DATA     0x04
#define HEADER_DISEASE_RESULT 0x05
#define CHUNK_DATA_SIZE       230
#define DISEASE_CLASS_COUNT   5

// สถานะสุขภาพพืชจากการวิเคราะห์ภาพบน Node 1
enum PlantHealthCode : uint8_t {
  PLANT_HEALTHY    = 0,  // ใบเขียวปกติ
  PLANT_DRY_STRESS = 1,  // ใบเริ่มเหลือง/ขาดน้ำ
  PLANT_ABNORMAL   = 2   // ผิดปกติ/โรคพืช
};

#pragma pack(push, 1)
typedef struct {
  uint8_t  header;        // 0x01
  uint8_t  node_id;       // 1
  float    lux;           // ความเข้มแสง (lx)
  uint8_t  plant_status;  // PlantHealthCode
  float    ai_confidence; // ความมั่นใจ (0.0 - 1.0)
  uint32_t uptime_sec;
} TelemetryPacket;

typedef struct {
  uint8_t  header;        // 0x02
  uint8_t  node_id;       // 1
  uint16_t image_id;      // ลำดับภาพ
  uint16_t chunk_index;   // ชิ้นส่วนที่ 0 .. total_chunks - 1
  uint16_t total_chunks;  // จำนวนชิ้นทั้งหมด
  uint16_t payload_len;   // ขนาดไบต์จริง
  uint8_t  data[CHUNK_DATA_SIZE];
} ImageChunkPacket;

typedef struct {
  uint8_t  header;        // 0x03 (Gateway สั่งถ่ายภาพทันที)
  uint8_t  command;       // 1 = Capture Now
} CommandPacket;

typedef struct {
  uint8_t  header;        // 0x04 (ข้อมูลความชื้นดิน + อุณหภูมิ จาก Node 2)
  uint8_t  node_id;       // 2
  int16_t  soil_raw;      // ค่า ADC ดิบ (0 - 4095)
  uint8_t  soil_pct;      // ความชื้นในดิน (0 - 100%)
  float    temp_c;        // อุณหภูมิจาก KY-001 (°C)
  uint32_t uptime_sec;
} Node2TelemetryPacket;

typedef struct {
  uint8_t  header;        // 0x05 (ผลจำแนกโรคพืชจาก TFLite MobileNet บน Node 1)
  uint16_t image_id;      // ลำดับภาพที่วิเคราะห์
  uint8_t  class_index;   // ดัชนีคลาสโรคพืชที่ทำนายได้
  float    confidence;    // ความมั่นใจ (0.0 - 1.0)
} DiseaseResultPacket;
#pragma pack(pop)