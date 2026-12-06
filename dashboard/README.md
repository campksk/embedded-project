# Smart Chili Dashboard

A standalone, read-only browser dashboard for the ESP32 gateway. It does not modify or require changes to the firmware.

## Run locally

From the repository root, start a static web server:

```powershell
py -m http.server 8000 --directory dashboard
```

Open <http://localhost:8000>. The page loads MQTT.js from unpkg and connects to the HiveMQ public broker over secure WebSockets, so the browser needs internet access.

## Data source

The dashboard subscribes to `smartpot/cedt/gateway/telemetry` on `broker.hivemq.com:8884` (WebSocket path `/mqtt`). The gateway publishes to this topic about every five seconds. Soil history is saved in this browser and retained for up to 12 hours; its timestamps are when this page received each reading.

The gateway publishes total measured water since its current boot, not a daily total, so the dashboard labels it accordingly. Plant health confidence and disease class are displayed only when available. Camera images are sent to Discord by the firmware and are not present in the MQTT telemetry feed.

The dashboard subscribes only; it does not publish pump or snapshot commands. This is important because the MQTT broker and topic are public and unauthenticated.
