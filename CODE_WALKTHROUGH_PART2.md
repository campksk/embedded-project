# Smart Chili — Code Walkthrough Part 2 (E5 Security, TLS, Auth & Diagnostics)

เอกสาร Part 2 นี้ต่อจาก `CODE_WALKTHROUGH.md` (Part 1) โดยอธิบายโค้ดทั้งหมดที่เพิ่มเข้ามาบน branch **`feature/mqtt-security`** (รวมถึง PR #13 `fix/pump-activation-counter` และ PR #14 `E5 MQTT TLS security`) แบบเจาะทีละไฟล์และช่วงบรรทัด

---

## สารบัญ
1. [ภาพรวมการเปลี่ยนแปลงใน Part 2 (Before E5 vs After E5)](#1-ภาพรวมการเปลี่ยนแปลงใน-part-2-before-e5-vs-after-e5)
2. [Backend Security Changes (`backend/`)](#2-backend-security-changes-backend)
3. [Backend Tests (`backend/test/security.test.js`)](#3-backend-tests-backendtestsecuritytestjs)
4. [ESP32 TLS, CA Generator & Local Arming (`ESP32/`)](#4-esp32-tls-ca-generator--local-arming-esp32)
5. [คู่มือและเกณฑ์ความปลอดภัย (`README_E5.md`)](#5-คู่มือและเกณฑ์ความปลอดภัย-readme_e5md)
6. [Q&A Cheat Sheet สำหรับ Part 2](#6-qa-cheat-sheet-สำหรับ-part-2)

---

## 1. ภาพรวมการเปลี่ยนแปลงใน Part 2 (Before E5 vs After E5)

### ช่องโหว่ก่อนทำ E5
1. ทั้ง `ESP32-S3` และ `Backend` ต่อเข้า **public MQTT broker (`broker.hivemq.com:1883`)** แบบ plaintext (ไม่เข้ารหัส TLS, ไม่มี username/password, ไม่มี ACL) ทำให้ใครบนเน็ตก็ดักอ่านหรือปลอมข้อมูล/config เข้ามาได้
2. หน้า **Web Dashboard** และ **REST API (`/api/*`)** เปิดให้ใครเข้าก็ได้โดยไม่มีระบบ Authentication
3. การส่ง config `irrigation_enabled: true` จากระยะไกลสามารถ arm ปั๊มได้ทันทีโดยไม่ต้องมีคนยืนยันที่หน้าเครื่อง
4. การส่งแจ้งเตือนภาพเข้า **Discord Webhook** ใน `main.cpp` เดิมใช้ `client.setInsecure()` (ข้ามการตรวจ SSL certificate)

### สิ่งที่เพิ่มเข้ามาใน Part 2 (`feature/mqtt-security`)
- **Private Encrypted MQTT (`mqtts://...:8883`)**: บังคับ TLSv1.2+ พร้อมตรวจ Certificate Chain ด้วย CA (`emqx-ca.pem` / `MQTT_ROOT_CA`) + Username/Password + EMQX ACL แยกสิทธิ์ gateway กับ backend
- **Dashboard Authentication**: บังคับ HTTP Basic Auth (`timingSafeEqual`) และ bind HTTP server ไว้ที่ `127.0.0.1` เป็นค่า default
- **Local Arming Interlock**: ต้องกด Enable จาก Dashboard **และ** พิมพ์ `a` ที่ Serial Monitor ของ ESP32 ปั๊มจึงจะ armed (reboot/remote disable/พิมพ์ `d` จะปลด arm ทันที)
- **Discord Trusted CA Verification**: ยกเลิก `setInsecure()` และใช้ `client.setCACert(DISCORD_ROOT_CA)` แทน (ถ้าไม่มี CA จะข้ามการส่งอย่างปลอดภัย)
- **Pump Activation Counter (PR #13)**: เพิ่มตัวนับ `pump_activation_count` ใน telemetry เพื่อใช้ตรวจวินิจฉัย hardware

---

## 2. Backend Security Changes (`backend/`)

### 2.1 `backend/.gitignore` (5 บรรทัด)
```gitignore
node_modules/
.env
certs/
.env.*
!.env.example
```
- **เพิ่ม 3 บรรทัดท้าย**: กันไม่ให้โฟลเดอร์ `certs/` (ที่เก็บ `emqx-ca.pem`) และไฟล์ `.env.*` (เช่น `.env.production`, `.env.local`) ถูก commit ขึ้น Git โดยยกเว้นเฉพาะ `!.env.example`

### 2.2 `backend/.env.example` (16 บรรทัด)
- **L4–L9**: เพิ่มและปรับตัวแปรด้านความปลอดภัย:
  - `MQTT_BROKER_URL=mqtts://YOUR_EMQX_HOST:8883` (บังคับ `mqtts://` พอร์ต `8883`)
  - `MQTT_CA_FILE=certs/emqx-ca.pem` (path ไปยัง EMQX CA PEM)
  - `HTTP_BIND_HOST=127.0.0.1` (default รับเฉพาะเครื่องตัวเอง เพื่อป้องกัน Basic Auth วิ่งบน HTTP เปล่าผ่าน network)
  - `DASHBOARD_USERNAME=` และ `DASHBOARD_PASSWORD=` (ต้องตั้งก่อนรัน ไม่งั้น server จะ fail-closed ไม่ยอมเปิด)

---

### 2.3 `backend/src/config.js` (29 บรรทัด)
- **L17 (`mqttBrokerUrl`)**: เปลี่ยน fallback จาก `"mqtt://broker.hivemq.com:1883"` เป็น **`""` (ค่าว่าง)** → เพื่อไม่ให้ fallback กลับไปใช้ public plaintext broker โดยไม่ได้ตั้งใจ
- **L18 (`mqttCaFile`)**:
  ```js
  mqttCaFile: process.env.MQTT_CA_FILE ? path.resolve(__dirname, "..", process.env.MQTT_CA_FILE) : "",
  ```
  - แปลง relative path (เช่น `certs/emqx-ca.pem`) ให้เป็น absolute path อ้างอิงจากโฟลเดอร์ `backend/` เสมอ (รองรับทั้ง relative path และ absolute path อย่าง `/etc/secrets/emqx-ca.pem` บน Cloud)
- **L19–L21**: เพิ่ม `httpBindHost` (default `"127.0.0.1"`), `dashboardUsername` (`""`), `dashboardPassword` (`""`)

---

### 2.4 `backend/src/services/mqttSecurity.js` (29 บรรทัด — ไฟล์ใหม่)
โมดูล Fail-Closed Validation สำหรับ MQTT TLS ก่อนเชื่อมต่อ broker:

- **L5–L11 (ตรวจ URL)**:
  - Parse `config.mqttBrokerUrl` ด้วย `new URL(...)` ถ้า parse ไม่ได้ให้ throw error
  - บังคับ `url.protocol === "mqtts:"`, `url.port === "8883"`, มี `url.hostname`, และ **ห้ามฝัง credentials ใน URL** (`!url.username && !url.password` เพื่อไม่ให้รหัสผ่านหลุดใน URL/log)
- **L12–L14 (ตรวจ Credentials และ CA File)**:
  - บังคับต้องมี `mqttUsername`, `mqttPassword` และ `mqttCaFile` ครบทั้ง 3 ค่า
- **L15–L20 (ตรวจความถูกต้องของ CA Certificate)**:
  - อ่านไฟล์ `config.mqttCaFile` ด้วย `readFileSync`
  - ใช้ regex หา block `-----BEGIN CERTIFICATE----- ... -----END CERTIFICATE-----`
  - ตรวจทุก block ด้วย `new X509Certificate(pem).ca` → ยืนยันว่าเป็น **CA certificate จริง** (ไม่ใช่ leaf cert, private key, หรือไฟล์มั่ว)
  - ทดสอบสร้าง TLS context จริงด้วย `createSecureContext({ ca })` ถ้า PEM เสียจะ throw ทันทีตั้งแต่ boot
- **L21–L28 (คืนค่า TLS options ให้ `mqtt.connect`)**:
  - `username`, `password`, `ca`
  - `servername: url.hostname` (สำหรับ SNI + hostname verification)
  - `rejectUnauthorized: true` (ห้ามข้ามการตรวจ cert เด็ดขาด)
  - `minVersion: "TLSv1.2"` (บล็อก TLS 1.0/1.1 ที่ล้าสมัย)

---

### 2.5 `backend/src/services/httpSecurity.js` (18 บรรทัด — ไฟล์ใหม่)
Middleware ป้องกันทั้ง Dashboard และ REST API `/api/*` ด้วย HTTP Basic Auth:

- **L3–L8**:
  - ตรวจว่าตั้งค่า `DASHBOARD_USERNAME` และ `DASHBOARD_PASSWORD` แล้ว และ `user` ไม่มีเครื่องหมาย `:` (เพราะ Basic Auth คั่น `user:pass` ด้วย `:`) ถ้าไม่ผ่านให้ **throw ตั้งแต่ตอน start server** (fail-closed)
- **L9**: เตรียม `expected = Buffer.from("${user}:${pass}", "utf8")` ไว้เปรียบเทียบ
- **L10–L17 (Express Middleware)**:
  - ดึง header `Authorization`, ถ้าขึ้นต้นด้วย `"Basic "` ให้ decode Base64 เป็น `supplied` Buffer
  - **L13 (`timingSafeEqual`)**: เช็ก `supplied.length === expected.length && timingSafeEqual(supplied, expected)` เพื่อป้องกัน **Timing Attack** (เวลาเปรียบเทียบรหัสผ่านไม่แปรผันตามจำนวนตัวอักษรที่ถูก)
  - **L14–L16**: ถ้าไม่ผ่าน ให้ตั้ง header `WWW-Authenticate: Basic realm="Smart Chili", charset="UTF-8"` (ทำให้ browser เด้งกล่อง Sign in อัตโนมัติ), ตั้ง `Cache-Control: no-store` และตอบ `401` JSON

---

### 2.6 `backend/src/services/mqtt.js` (83 บรรทัด)
- **L2, L10**: Import `secureMqttOptions` แล้ว spread `...secureMqttOptions(config)` เข้าใน `options` ของ `mqtt.connect(config.mqttBrokerUrl, options)`
- ลบ `if (config.mqttUsername) ...` แบบ optional เดิมออก เพราะ `secureMqttOptions` บังคับให้มีทั้ง TLS, CA และ credentials เสมอแล้ว

---

### 2.7 `backend/src/server.js` (69 บรรทัด)
- **L9–L10**: Import `dashboardAuth` และ `secureMqttOptions`
- **L16–L17 (Pre-flight Fail-Closed Check)**:
  ```js
  const auth = dashboardAuth(config);
  secureMqttOptions(config); // validate before opening DB/HTTP
  ```
  - ตรวจความปลอดภัยให้ผ่านก่อนเปิด connection MongoDB หรือ HTTP port (ถ้าลืมตั้งรหัสผ่าน/CA server จะหยุดทันทีพร้อมข้อความแจ้งชัด)
- **L26 (`app.use(auth)`)**: วาง `auth` middleware ไว้ก่อน `/api` และ `express.static(dashboardDir)` เพื่อบังคับ login ทั้งหน้าเว็บและทุก API endpoint
- **L47–L49**: เปลี่ยน `app.listen(config.port, ...)` เป็น `app.listen(config.port, config.httpBindHost, ...)` เพื่อ bind เฉพาะ `127.0.0.1` เป็นค่าเริ่มต้น (ป้องกันเปิดพอร์ต HTTP เปล่าออก LAN/WAN)

---

## 3. Backend Tests (`backend/test/security.test.js`)

ไฟล์ทดสอบใหม่ (41 บรรทัด) มี 2 test suites:

1. **L10–L26 (`MQTT TLS validation rejects plaintext and missing credentials/CA`)**:
   - สร้าง temp directory และเขียน `rootCertificates[0]` จาก `node:tls` เป็น CA จำลอง
   - ยืนยันว่า config ถูกต้องคืน `rejectUnauthorized: true`, `minVersion: 'TLSv1.2'`, `servername: 'example.invalid'`
   - ทดสอบว่า throw error เมื่อ: ใช้ `mqtt://...:1883` (plaintext), ใส่ `u:p@` ใน URL, `mqttPassword` ว่าง, หรือไฟล์ CA เป็นข้อความมั่ว (`'not a certificate'`)
2. **L28–L41 (`Dashboard access rejects missing or wrong credentials`)**:
   - ทดสอบ `dashboardAuth` throw เมื่อ user/pass ว่าง
   - ทดสอบ middleware ด้วย mock req/res: ไม่มี header → `401`, รหัสผิด (`test:wrong`) → `401`, รหัสถูกรวมถึง `Basic` header ถูกต้อง → `passed: true`

---

## 4. ESP32 TLS, CA Generator & Local Arming (`ESP32/`)

### 4.1 `ESP32/.env.example` & `ESP32/.gitignore`
- **`.env.example`**: เพิ่ม `MQTT_HOST`, `MQTT_USERNAME`, `MQTT_PASSWORD` ต่อจาก `WIFI_SSID`, `WIFI_PASS`, `DISCORD_WEBHOOK_URL` (โหลดอัตโนมัติผ่าน `load_env.py` ใน PlatformIO)
- **`.gitignore`**: เพิ่ม `include/cloud_ca_local.h`, `.env.*`, `!.env.example`

### 4.2 `ESP32/include/cloud_ca.h` (8 บรรทัด) และ `ESP32/scripts/prepare_cloud_ca.py` (35 บรรทัด)
- **`cloud_ca.h`**:
  - ใช้ `#if __has_include("cloud_ca_local.h")` ดึงไฟล์ CA ที่สร้างไว้ในเครื่องตอน build; ถ้าไม่มีไฟล์จะตั้ง `MQTT_ROOT_CA[] = ""` และ `DISCORD_ROOT_CA[] = ""` (fail-closed)
- **`prepare_cloud_ca.py`**:
  - **L8–L17 (`read_ca`)**: อ่านไฟล์ `.pem`/`.crt`, ตรวจด้วย regex ว่ามีเฉพาะ block `BEGIN CERTIFICATE ... END CERTIFICATE` (ห้ามมี private key หรือ binary DER ปน), และตรวจโครงสร้างผ่าน `ssl.SSLContext(...).load_verify_locations(cadata=pem)`
  - **L20–L32 (`main`)**: รับ `--mqtt` (บังคับ) และ `--discord` (optional) แล้วเขียน `ESP32/include/cloud_ca_local.h` เป็น C++ raw string literal `R"PEM(...)PEM"` (หากไม่ใส่ `--discord` จะปล่อย `DISCORD_ROOT_CA` เป็น `""` เพื่อปิด Discord alert แทนการส่งแบบไม่ตรวจ cert)

---

### 4.3 `ESP32/src/gateway_s3/main.cpp` (769 บรรทัด)

#### 1) TLS & SNTP Clock สำหรับ EMQX (`L19–L20, L47–L61, L85, L471–L510, L585–L592`)
- **L47–L61**: อ่าน `MQTT_HOST`, `MQTT_USERNAME`, `MQTT_PASSWORD` จาก preprocessor macros (`ESP32/.env`) และ fix พอร์ตเป็น `MQTT_PORT = 8883`
- **L58 (`cloudClockReady`)**: เช็ก `time(nullptr) >= 1704067200` (ปี 2024+) — **จำเป็นมากสำหรับ TLS** เพราะ ESP32 ไม่มีแบต RTC นาฬิกาเริ่มที่ปี 1970 ทำให้ตรวจวันหมดอายุของใบรับรอง TLS ไม่ผ่านจนกว่าจะได้เวลาจาก SNTP (`pool.ntp.org`, `time.google.com` ใน **L487**)
- **L59–L61 (`mqttConfigured`)**: ต้องมีครบทั้ง host, username, password และ `MQTT_ROOT_CA` ไม่เช่นนั้นปิด MQTT ทันที (`no plaintext fallback`)
- **L85**: เปลี่ยน `WiFiClient` เป็น **`WiFiClientSecure wifiClient;`**
- **L586–L589**: ตั้ง `wifiClient.setCACert(MQTT_ROOT_CA)`, `setHandshakeTimeout(8)`, `mqtt.setSocketTimeout(5)`
- **L502**: เปลี่ยนเป็น `mqtt.connect(clientId.c_str(), MQTT_USERNAME, MQTT_PASSWORD)` เพื่อส่ง username/password ให้ EMQX

#### 2) Discord CA Verification (`L373–L389`)
- **L376–L379**: เช็ก `if (!DISCORD_ROOT_CA[0] || !cloudClockReady())` ถ้าไม่มี CA หรือยังไม่ได้เวลา SNTP จะข้ามการส่ง Discord
- **L383–L384**: เปลี่ยนจาก `client.setInsecure()` เดิม เป็น `client.setCACert(DISCORD_ROOT_CA)` + `client.setHandshakeTimeout(8)`

#### 3) Local Arming Interlock (`L136–L161, L265–L271, L453–L455, L755–L762`)
- **L136–L140 (`RuntimeConfig`)**: เพิ่ม `bool locallyArmed = false;` คู่กับ `irrigationEnabled` (remote request)
- **L149–L161 (`writeRuntimeConfig` & `setLocalArming`)**:
  - เมื่อ remote ส่ง `irrigation_enabled: false` มา → บังคับ `locallyArmed = false` ทันที
  - `setLocalArming(true)` จะตั้ง `locallyArmed = true` ได้ **เฉพาะเมื่อ `runtimeConfig.irrigationEnabled == true` อยู่แล้วเท่านั้น**
- **L265–L271 (`controlTask`)**:
  ```cpp
  const bool enabled = cfg.irrigationEnabled && cfg.locallyArmed;
  const auto decision = controller.tick(..., enabled, reset, cfg.targetSoilPct);
  setPump(decision.pumpOn, enabled);
  ```
  - แปลว่าต้อง **เปิด Enable จาก Dashboard** + **พิมพ์ `a` ที่ Serial Monitor** ปั๊มถึงจะ armed จริง (ถ้า reboot หรือพิมพ์ `d` ที่ Serial หรือปิดจาก Dashboard จะปลด arm ทันที)
- **L755–L762 (`Serial` commands)**:
  - พิมพ์ `a`: ตรวจว่า `mqtt.connected() && readRuntimeConfig().irrigationEnabled` ถึงจะเรียก `setLocalArming(true)`
  - พิมพ์ `d`: เรียก `setLocalArming(false)` เพื่อ disarm ทันที
- *ข้อสังเกตเชิงโค้ด (`L289` & `L739`)*: ใน `ControlStatus` บรรทัด 289 ส่ง `cfg.irrigationEnabled` (remote request) ไม่ใช่ `enabled` (`cfg.irrigationEnabled && cfg.locallyArmed`) ไปใน `doc["irrigation_enabled"]` ใน while `README_E5.md` ระบุเจตนาให้รายงาน effective enable — หากต้องการให้ telemetry สะท้อนสถานะ armed จริงในอนาคตสามารถเปลี่ยน parameter ช่องนี้ใน `L289` จาก `cfg.irrigationEnabled` เป็น `enabled` ได้ครับ

#### 4) Pump Activation Counter — PR #13 (`L134, L191, L221–L226, L289, L696`)
- เพิ่มตัวนับ `uint32_t pumpActivationCount = 0;` นับเฉพาะตอน `setPump()` เปลี่ยนสถานะจาก OFF → ON (`if (on) ++pumpActivationCount;`) และส่งออกใน JSON telemetry เป็น `doc["pump_activation_count"]`
- **L76 (`RELAY_ACTIVE_LOW`)**: ปรับเป็น `false` ตาม commit `8caeabe` บน hardware จริง

---

## 5. คู่มือและเกณฑ์ความปลอดภัย (`README_E5.md`)

`README_E5.md` (20 บรรทัด) สรุปขั้นตอน setup ทั้งหมดฝั่ง EMQX Cloud, ESP32, Backend และข้อกำหนดความปลอดภัย:
- **EMQX ACL**: แยก 2 accounts — `gateway` (publish `telemetry`, subscribe `config` & `cmd`) และ `backend` (`smartchili_backend`: subscribe `telemetry`, publish `config` & `cmd`) พร้อมกฎ `All Users deny #` ปิดท้าย
- **HTTP Reverse Proxy**: หากเปิดให้เข้าจากภายนอก ต้อง bind Express ที่ `127.0.0.1` แล้วใช้ HTTPS reverse proxy (หรือ HTTPS termination ของ Cloud platform) เพราะ HTTP Basic Auth ไม่ปลอดภัยบน HTTP เปล่า
- **Evidence Checklist**: ทดสอบต่อผิด password / ผิด CA ต้องถูกปฏิเสธ (negative test), ทดสอบ ACL, และยืนยันว่าหลัง reboot ปั๊มไม่เปิดเองแม้มี retained `irrigation_enabled: true` ค้างอยู่

---

## 6. Q&A Cheat Sheet สำหรับ Part 2

1. **ทำไมฝั่ง Backend ถึงต้องเช็ก `X509Certificate(pem).ca` ใน `mqttSecurity.js` ด้วย?**
   - เพื่อยืนยันตั้งแต่ก่อนเปิดโปรแกรมว่าไฟล์ใน `MQTT_CA_FILE` เป็น **CA certificate ที่ออกลายเซ็นได้จริง** ไม่ใช่ leaf certificate หรือไฟล์ format ผิด และบังคับ TLSv1.2+ + `rejectUnauthorized: true` แบบ fail-closed
2. **ทำไม ESP32 ต้องรอ SNTP (`cloudClockReady`) ก่อนต่อ MQTT TLS?**
   - เพราะใบรับรอง TLS มีวันเริ่มต้น-หมดอายุ (NotBefore / NotAfter) ถ้า ESP32 เพิ่งบูตเวลาจะเป็นปี 1970 ซึ่งเก่ากว่าวันออก cert ทำให้ TLS handshake ปฏิเสธการเชื่อมต่อทันที
3. **ทำไมต้องใช้ `timingSafeEqual` ใน `httpSecurity.js`?**
   - การใช้ `===` เปรียบเทียบ string ปกติจะหยุดทันทีที่เจอตัวอักษรผิดตัวแรก ทำให้ผู้โจมตีวัดเวลาตอบกลับเพื่อเดาทีละตัวอักษรได้ (Timing Attack) ส่วน `timingSafeEqual` ใช้เวลาคงที่ตลอดทั้ง Buffer
4. **Local Arming (`a` / `d`) ช่วยเรื่องความปลอดภัยยังไง?**
   - ถึงแม้จะมี retained message `irrigation_enabled: true` ค้างอยู่บน EMQX หรือมีคนกด Enable บนเว็บตอนไม่มีคนเฝ้า บอร์ดก็จะยังไม่เปิดปั๊มเองหลังไฟดับ/รีบูต ต้องมีการยืนยันหน้างานด้วยการพิมพ์ `a` ที่ Serial Monitor พร้อมมี MQTT connection และ remote enable จริง
5. **ทำไม default `HTTP_BIND_HOST` ถึงเป็น `127.0.0.1`?**
   - HTTP Basic Auth แค่ encode `username:password` เป็น Base64 (ไม่ได้เข้ารหัส) จึงต้องรับการเชื่อมต่อเฉพาะ localhost หรือผ่าน HTTPS Reverse Proxy เพื่อไม่ให้รหัสผ่านหลุดเป็น plaintext บนเครือข่าย
