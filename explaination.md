# Smart Chili — สรุปสิ่งที่ทำทั้งหมด (Backend, Database & E5 Security)

เอกสารนี้สรุปภาพรวมงานที่ดำเนินการในฝั่ง **Backend + MongoDB + Dashboard + MQTT Security (E5)** รวมถึงผลทดสอบ ข้อควรระวังเวลาทดสอบพร้อมกันหลายคน และแนวทาง deploy ขึ้น Cloud แทน Raspberry Pi

---

## 1. สิ่งที่ดำเนินการเสร็จแล้ว

### Phase 1: ย้าย Dashboard จาก Direct MQTT → Backend + MongoDB (`feat/backend-mongodb`, PR #11)
- สร้าง **Node.js Backend (`backend/`)** ด้วย `express`, `mongodb`, `mqtt`, `dotenv`:
  - เก็บประวัติย้อนหลังใน MongoDB Time-Series collection (`telemetry_history`)
  - เก็บสถานะล่าสุดใน `device_latest_state` (unique index `gateway_id`)
  - แยก Desired Config ใน `device_config` (unique index `gateway_id`) เพื่อไม่ให้ telemetry เขียนทับค่า config ที่ผู้ใช้สั่ง
  - คำนวณ `lifetime_water_ml` ข้ามการ reboot ของ ESP32 (ทั้งโหมด `FLOW_SENSOR` และ `TIMED_PUMP` ผ่าน `estimated_total_water_ml`) พร้อม guard ค่าติดลบ `< 0`
  - กรองค่า sentinel `< 0` ช่วง sensor offline ใน `GET /api/devices/:gatewayId/history` ด้วย `$dateTrunc` + `$cond` → `"$$REMOVE"`
  - Publish Config ผ่าน `smartpot/cedt/gateway/config` ด้วย `qos: 1, retain: true` และคง `smartpot/cedt/gateway/cmd` (`retain: false`) สำหรับคำสั่งชั่วคราว
- ย้าย **`dashboard/`** มา poll REST API (`/latest` ทุก 5 วินาที, `/history` ทุก 60 วินาที), ลบ CDN MQTT.js และ `localStorage` ออก, เพิ่มฟอร์ม `Irrigation Config` + badge `Synced` / `Pending ESP32 sync`
- อัปเดต **`ESP32/`** ให้รับ runtime config (`target_soil_pct`, `irrigation_enabled`) หลัง reboot แบบ thread-safe (`configMux`) และ boot เป็น `DISARMED` (`false`)

### Phase 2: E5 MQTT TLS Security & Dashboard Auth (`feature/mqtt-security`, PR #14)
- **สลับเข้า branch `feature/mqtt-security`** และ sync กับ `origin/main` (`f99cb58`) เรียบร้อยแล้ว
- **ติดตั้ง CA Certificate**: คัดลอก `emqxsl-ca.crt` (DigiCert Global Root G2) ไปที่ `backend/certs/emqx-ca.pem` (gitignored) และตรวจสอบผ่าน `secureMqttOptions()` แล้ว (`TLSv1.2`, `rejectUnauthorized: true`, `servername: f1af2b00.ala.asia-southeast1.emqxsl.com`)
- **อัปเดต `backend/.env` (ฝั่ง non-secret)**:
  - `MQTT_BROKER_URL=mqtts://f1af2b00.ala.asia-southeast1.emqxsl.com:8883`
  - `MQTT_CA_FILE=certs/emqx-ca.pem`
  - `HTTP_BIND_HOST=127.0.0.1`
  - `MQTT_USERNAME=smartchili_backend`
  - คง `MONGO_URI` และ `MONGO_DB_NAME` เดิมไว้ครบ
  - *(เหลือเฉพาะรหัสผ่าน 3 ช่องที่ต้องใส่เองก่อนสตาร์ท: `MQTT_PASSWORD`, `DASHBOARD_USERNAME`, `DASHBOARD_PASSWORD`)*

---

## 2. ผลการทดสอบล่าสุด

- **Automated Unit Tests (`npm test` ใน `backend/`)**: **ผ่าน 12/12**
  - `api.test.js` (3 tests): `PUT /config`, validation `400`, MQTT offline `503`, `GET /history`
  - `security.test.js` (2 tests): `secureMqttOptions` ปฏิเสธ `mqtt://` plaintext / credential ใน URL / CA ผิดรูป และ `dashboardAuth` ปฏิเสธเมื่อไม่มี/ผิด Basic Auth
  - `telemetry.test.js` (7 tests): normalize 31 fields, `computeLifetimeWater` (`FLOW_SENSOR` + `TIMED_PUMP` + reboot + guard `< 0`), ingestor queue, และ `$$REMOVE` pipeline
- **TLS CA Verification**: ตรวจสอบ `backend/certs/emqx-ca.pem` ผ่าน `secureMqttOptions` แล้ว
- **E2E บน MongoDB Atlas (ทดสอบไว้แล้วก่อนหน้าใน Phase 1)**: ผ่านทั้ง 4 สถานการณ์ (`smartpot_test` + topic ทดสอบ) — ingestion 5s, reboot reset (`15 ml` + `lifetime 65 ml`), sentinel `-1` exclusion, และ retained config sync

---

## 3. ถ้ารัน Backend/Dashboard พร้อมกันกับเพื่อนหลายคน มีปัญหาไหม?

มี **2 จุดที่ชนกันได้** ถ้ารันพร้อมกันโดยไม่แยก environment:

1. **ข้อมูลซ้ำและ `lifetime_water_ml` นับเบิ้ลใน MongoDB**
   - ถ้า 2 เครื่องต่อ **MongoDB database เดียวกัน (`MONGO_DB_NAME=smart_chili`)** และ subscribe `smartpot/cedt/gateway/telemetry` พร้อมกัน → ทั้ง 2 backend จะได้รับ packet เดียวกันและเขียนลง `telemetry_history` ซ้ำ 2 รอบ รวมถึงอาจเกิด race condition ตอนอ่าน-เขียน `device_latest_state` ทำให้ค่าน้ำสะสมเพี้ยน
2. **การกด Save Config (`retain: true`) ชนกัน**
   - ถ้ากด `Save & Sync` บน dashboard ของเครื่องตัวเอง while เพื่อนกำลังเทสต์บอร์ดจริง → backend จะ publish `retain: true` เข้า broker จริง (`smartpot/cedt/gateway/config`) ซึ่งบอร์ดจริงจะรับค่านั้นทันที

### วิธีรันเทสต์พร้อมเพื่อนอย่างปลอดภัย
- **Database Production**: ควรมี **Backend ตัวเดียว** (เช่น บน Cloud) ที่เขียนลง `MONGO_DB_NAME=smart_chili` จริง
- **ถ้ารันเทสต์บนเครื่องตัวเองระหว่างเพื่อนกำลังเทสต์บอร์ด**:
  1. เปลี่ยน `MONGO_DB_NAME` ใน `backend/.env` เป็นชื่อเทสต์ส่วนตัว เช่น `MONGO_DB_NAME=smart_chili_test_local` (ไม่ชน DB หลัก)
  2. ดูข้อมูล Telemetry + กราฟได้ตามปกติ (ระบบสร้าง `clientId` แบบสุ่มใน `mqtt.js` จึงไม่เตะเพื่อนหลุดจาก EMQX)
  3. **ห้ามกดปุ่ม `Save & Sync`** บน Dashboard ระหว่างเพื่อนกำลังเทสต์บอร์ดจริง (เพราะจะส่ง retained config ไปที่บอร์ดจริง)

---

## 4. แนวทาง Deploy Backend ขึ้น Cloud (แทน Raspberry Pi)

1. **ตั้งค่า Network & Env บน Cloud**:
   - บน Cloud Platform (เช่น Render, Railway, Fly.io, DigitalOcean App Platform, หรือ VPS + Nginx/Caddy) ต้อง set `HTTP_BIND_HOST=0.0.0.0` (เฉพาะเมื่ออยู่หลัง HTTPS proxy ของ platform — ไม่เปิด HTTP เปล่าสู่สาธารณะโดยไม่มี TLS เพราะ Basic Auth ส่งรหัสผ่านแบบ base64)
   - ถ้าใช้ VPS เอง: รัน Node bind `127.0.0.1:3000` แล้วให้ **Caddy / Nginx + Let's Encrypt** ทำ HTTPS Reverse Proxy ด้านหน้า
2. **จัดการ CA Certificate (`backend/certs/emqx-ca.pem`)**:
   - เนื่องจาก `certs/` ถูก ignore ใน `.gitignore` จึงไม่อยู่ใน Git ต้องอัปโหลด `emqx-ca.pem` ผ่าน Secret File ของ platform (เช่น Render Secret Files `/etc/secrets/emqx-ca.pem` แล้วตั้ง `MQTT_CA_FILE=/etc/secrets/emqx-ca.pem`) หรือใช้ Volume mount บน VPS
3. **MongoDB Atlas Network Access**:
   - เพิ่ม IP outbound ของ Cloud server (หรือใช้ VPC peering / allowlist ตาม policy) ใน MongoDB Atlas เพื่อให้ Cloud backend ต่อ `MONGO_URI` ได้
4. **ปิดเครื่องซ้ำ**:
   - เมื่อ Cloud backend ทำงานแล้ว ให้ **ปิด backend บนเครื่องส่วนตัว** (หรือชี้เครื่องส่วนตัวไป DB อื่น) เพื่อไม่ให้เขียนซ้ำเข้า `smart_chili`
