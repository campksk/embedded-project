# Smart Chili Dashboard

Web dashboard for the ESP32 smart irrigation and plant disease monitoring system, served by the Node.js Backend and backed by MongoDB.

## Run locally

1. Configure `backend/.env` from `backend/.env.example` (set `MONGO_URI` and MQTT settings).
2. Install dependencies and start the backend server:

```powershell
cd backend
npm install
npm start
```

3. Open <http://localhost:3000>.

## Data flow

- The backend ingests live telemetry from `smartpot/cedt/gateway/telemetry` (ignoring retained messages) and stores readings in MongoDB (`telemetry_history` time-series collection and `device_latest_state`).
- The dashboard polls `GET /api/devices/:gatewayId/latest` every 5 seconds and `GET /api/devices/:gatewayId/history` every 60 seconds.
- Updating `target_soil_pct` or `irrigation_enabled` calls `PUT /api/devices/:gatewayId/config`, which persists settings in MongoDB (`device_config`) and publishes to `smartpot/cedt/gateway/config` with `qos: 1, retain: true` so the ESP32 syncs upon reboot.
