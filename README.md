# Smart Chili 🌶️

An ESP32-based smart irrigation and plant-disease monitoring system for chili plants. Three ESP32 nodes sense soil, light, temperature and water level, classify leaf images on-device, and run a closed-loop watering controller. Telemetry flows over authenticated TLS MQTT to a Node.js backend (MongoDB) and a web dashboard.

## Features

- **Closed-loop irrigation** – the gateway doses water from soil moisture, tank level and a flow meter, using a state machine with safety limits (dose cap, timeout, tank minimum).
- **On-device plant-disease detection** – Node 1 runs a quantized MobileNet (TensorFlow Lite) on camera images (96×96 input).
- **Multi-node sensing over ESP-NOW** – vision/light node and soil/temperature node report to the gateway.
- **Secure cloud link** – MQTT over TLS with username/password and per-topic ACLs; dashboard behind HTTP Basic auth.
- **Dashboard** – live readings, history, target-moisture and enable controls.
- **Remote OTA** – Node 2 can be updated over the air via a gateway-triggered maintenance window.
- **Discord alerts** – optional notifications via webhook.
- **Phase 5 tooling** – MQTT logger, offline analysis and calibration templates.

## Architecture

```
 Node 1 (ESP32 + OV2640 + BH1750)  ──┐
   camera, lux, TFLite disease AI    │  ESP-NOW
                                     ├──────────►  Gateway (ESP32-S3)
 Node 2 (ESP32-S3)                   │               relay + pump, flow meter,
   soil moisture + temperature     ──┘               tank sensor (VL53L0X)
                                                          │
                                                          │ MQTT over TLS (EMQX Cloud)
                                                          ▼
                                          Backend (Node.js / Express) ──► MongoDB
                                                          │
                                                          ▼
                                                Web dashboard (browser)
```

## Repository layout

```
.
├── ESP32/                     PlatformIO project (firmware)
│   ├── src/
│   │   ├── gateway_s3/        Gateway: controller, MQTT, Discord, OTA
│   │   ├── node1_cam/         Node 1: camera, BH1750, TFLite classifier
│   │   └── node2_s3/          Node 2: soil moisture, temperature, OTA
│   ├── include/               Shared headers (protocol, controller, state machine, flow meter…)
│   ├── models/node1_cam/      Quantized chili-disease MobileNet (.tflite)
│   ├── scripts/               Build helpers, host-side C++ tests, simulator
│   │   └── phase5/            Logging, analysis and calibration tools
│   └── platformio.ini
├── backend/                   Node.js API + MQTT ingest + MongoDB
├── dashboard/                 Static web dashboard (served by the backend)
└── README_E5.md               Authenticated cloud MQTT setup and handover notes
```

## Hardware

| Node | Board | Peripherals |
|------|-------|-------------|
| Gateway | ESP32-S3 DevKitC-1 | Pump relay (GPIO 6), flow meter pulse (GPIO 12), AH172/VL53L0X tank-level sensor on I²C (SDA 8, SCL 9, addr `0x29`) |
| Node 1 | ESP32 (PSRAM, camera module) | OV2640 camera, BH1750FVI light sensor (SDA 14, SCL 13) |
| Node 2 | ESP32-S3 DevKitC-1 | Capacitive soil sensor (ADC, GPIO 4), KY-001 temperature sensor (1-Wire, GPIO 5) |

> ⚠️ **Safety:** always disconnect pump power before building, uploading or running negative tests, and keep a physical power cutoff. A serial command is not an emergency stop.

## Getting started

### Prerequisites

- [PlatformIO](https://platformio.org/) (CLI or VS Code extension)
- Node.js 18+ and npm
- A MongoDB instance (local or hosted)
- An MQTT broker with TLS and authentication (the project uses [EMQX Cloud Serverless](https://www.emqx.com/en/cloud))

### 1. Firmware

```bash
cd ESP32
cp .env.example .env     # fill in WIFI_SSID, WIFI_PASS, DISCORD_WEBHOOK_URL, MQTT_HOST, MQTT_USERNAME, MQTT_PASSWORD
python scripts/prepare_cloud_ca.py --mqtt <emqx-ca.pem> [--discord <discord-root.pem>]
```

`.env` is loaded automatically at build time by `scripts/load_env.py`. **Never commit `.env`** and don't share firmware binaries publicly, as they may contain secrets. Omitting `--discord` disables Discord alerts rather than sending them insecurely.

Build and upload each environment:

| Environment | Target | Command |
|-------------|--------|---------|
| `gateway_s3` (default) | Gateway | `pio run -e gateway_s3 -t upload` |
| `node1_cam` | Node 1 | `pio run -e node1_cam -t upload` |
| `node2_s3` | Node 2 (USB) | `pio run -e node2_s3 -t upload` |
| `node2_s3_ota` | Node 2 (OTA) | `pio run -e node2_s3_ota -t upload` |

For OTA, set `OTA_PASSWORD` (12+ characters) in `ESP32/.env` and supply the upload password locally via `PLATFORMIO_UPLOAD_FLAGS`.

### 2. Backend

```bash
cd backend
cp .env.example .env
mkdir -p certs && cp <emqx-ca.pem> certs/emqx-ca.pem
npm ci
npm test
npm start
```

Key settings in `backend/.env`:

| Variable | Description |
|----------|-------------|
| `MONGO_URI`, `MONGO_DB_NAME` | MongoDB connection and database name |
| `MQTT_BROKER_URL` | e.g. `mqtts://your-host:8883` |
| `MQTT_CA_FILE` | Path to the broker's CA certificate |
| `MQTT_USERNAME`, `MQTT_PASSWORD` | Backend broker credentials |
| `DASHBOARD_USERNAME`, `DASHBOARD_PASSWORD` | HTTP Basic auth for the dashboard (separate from MQTT) |
| `HTTP_BIND_HOST` | Defaults to `127.0.0.1`; use an HTTPS reverse proxy for remote access |
| `MQTT_TELEMETRY_TOPIC`, `MQTT_CONFIG_TOPIC`, `MQTT_CMD_TOPIC` | Topics under `smartpot/cedt/gateway/` |
| `DEFAULT_GATEWAY_ID` | Defaults to `GW_01` |
| `SENSOR_STALE_MS` | Age after which a sensor reading is considered stale |

### 3. Dashboard

Open <http://localhost:3000> on the backend machine and sign in with the dashboard credentials. Never send Basic auth over plain HTTP on an untrusted network.

## MQTT topics

All topics use the prefix `smartpot/cedt/gateway/`.

| Topic | Direction | Purpose |
|-------|-----------|---------|
| `telemetry` | Gateway → Backend | Sensor readings and controller state |
| `config` | Backend → Gateway | `target_soil_pct`, `irrigation_enabled` (QoS 1, retained) |
| `cmd` | Backend → Gateway | Commands |

Recommended EMQX ACL: gateway publishes `telemetry` and subscribes `config`/`cmd`; backend does the reverse; deny everything else. Full steps are in [`README_E5.md`](README_E5.md).

## REST API

Served by the backend and protected by Basic auth.

| Method | Endpoint | Description |
|--------|----------|-------------|
| `GET` | `/api/health` | Service health |
| `GET` | `/api/devices/:gatewayId/latest` | Latest device state |
| `GET` | `/api/devices/:gatewayId/history` | Telemetry history |
| `GET` | `/api/devices/:gatewayId/config` | Desired configuration |
| `PUT` | `/api/devices/:gatewayId/config` | Set `target_soil_pct` (0–100) and `irrigation_enabled` (boolean) |

## Irrigation control and safety

The gateway doses water proportionally to the soil-moisture error. Defaults in `irrigation_controller.h` (provisional, calibrate for your pot):

| Parameter | Default |
|-----------|---------|
| Start watering below | 35 % soil moisture |
| Target | 60 % |
| Minimum tank level | 10 |
| Gain `KP` | 10 ml per % error |
| Max dose per cycle | 50 ml |

**Two-step arming.** Enabling irrigation from the dashboard is only a *request*. The pump stays off until an operator arms it locally on the gateway Serial Monitor (115200 baud):

| Key | Action |
|-----|--------|
| `a` | Arm locally (requires MQTT connected and remote enable = true; the pump may start at once if soil is dry) |
| `d` | Disarm |
| `r` | Reset a fault (inspect equipment first) |
| `s` | Request a Node 1 snapshot |
| `m` | Print gateway MAC address and Wi-Fi channel |
| `o` / `u` | Start / release Node 2 OTA maintenance |
| `WATER` + Enter | Manual watering request |

Arming is cleared on reboot or when remote enable is set to false. The controller keeps running locally if the network drops.

## Testing

```bash
# Backend (from backend/)
npm test

# Security checks only (from repository root)
node --test backend/test/security.test.js
```

Host-side C++ suites for the controller, state machine, flow meter and gateway logic are in `ESP32/scripts/test_*.cpp`.

## Phase 5: logging and calibration

`ESP32/scripts/phase5/` contains an MQTT telemetry logger, an offline analyzer (water-use and quality reports), a synthetic demo and CSV templates for flow and soil calibration. See [`ESP32/scripts/phase5/README.md`](ESP32/scripts/phase5/README.md).

## Known limitations

- ESP-NOW traffic between nodes is not encrypted.
- No signed firmware or secure storage.
- Controller thresholds, gain and flow calibration are provisional and need validation on real hardware.
- This is a course project, not a production-hardened irrigation system.

## Further documentation

- [`README_E5.md`](README_E5.md) – authenticated cloud MQTT setup, safety and handover
- [`dashboard/README.md`](dashboard/README.md) – dashboard data flow
- [`ESP32/scripts/phase5/README.md`](ESP32/scripts/phase5/README.md) – logging and calibration
