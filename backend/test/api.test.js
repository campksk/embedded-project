import test from "node:test";
import assert from "node:assert/strict";
import { Readable } from "node:stream";
import express from "express";
import { createApiRouter } from "../src/routes/api.js";

function createTestApp(overrides = {}) {
  const latestMap = new Map(overrides.latest || []);
  const configMap = new Map(overrides.config || []);
  const publishedConfigs = [];
  let capturedPipeline = null;

  const app = express();
  app.use(express.json());
  app.use(
    "/api",
    createApiRouter({
      db: {
        async command() {
          return { ok: 1 };
        }
      },
      deviceLatestState: {
        async findOne({ gateway_id }) {
          return latestMap.get(gateway_id) || null;
        }
      },
      telemetryHistory: {
        aggregate(pipeline) {
          capturedPipeline = pipeline;
          return {
            async toArray() {
              return overrides.historyPoints || [];
            }
          };
        }
      },
      deviceConfig: {
        async findOne({ gateway_id }) {
          return configMap.get(gateway_id) || null;
        },
        async updateOne({ gateway_id }, { $set }) {
          configMap.set(gateway_id, { ...$set });
        }
      },
      mqttService: {
        isConnected: () => overrides.mqttConnected ?? true,
        async publishConfig(gatewayId, cfg) {
          if (overrides.mqttConnected === false) {
            throw new Error("MQTT broker is not connected");
          }
          publishedConfigs.push({ gatewayId, cfg });
        }
      },
      sensorStaleMs: 30000
    })
  );

  return {
    app,
    configMap,
    publishedConfigs,
    getCapturedPipeline: () => capturedPipeline
  };
}

function invoke(app, method, url, body) {
  return new Promise((resolve, reject) => {
    const raw = body !== undefined ? Buffer.from(JSON.stringify(body), "utf8") : null;
    const req = raw ? Readable.from([raw]) : Readable.from([]);
    req.url = url;
    req.method = method;
    req.headers = raw
      ? { "content-type": "application/json", "content-length": String(raw.length) }
      : {};
    req.connection = {};
    req.socket = {};

    const headers = {};
    const chunks = [];
    const res = {
      statusCode: 200,
      locals: {},
      setHeader(name, value) {
        headers[name.toLowerCase()] = value;
      },
      getHeader(name) {
        return headers[name.toLowerCase()];
      },
      removeHeader(name) {
        delete headers[name.toLowerCase()];
      },
      writeHead(code) {
        this.statusCode = code;
        return this;
      },
      write(chunk) {
        if (chunk) chunks.push(Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk));
        return true;
      },
      end(chunk) {
        if (chunk) chunks.push(Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk));
        const text = Buffer.concat(chunks).toString("utf8");
        resolve({ status: this.statusCode, json: text ? JSON.parse(text) : null });
      }
    };

    app(req, res, (err) => {
      if (err) reject(err);
      else resolve({ status: 404, json: null });
    });
  });
}

test("PUT /api/devices/:gatewayId/config persists to MongoDB and publishes retained MQTT config", async () => {
  const ctx = createTestApp({
    latest: [
      [
        "GW_01",
        {
          gateway_id: "GW_01",
          target_soil_pct: 60,
          irrigation_enabled: false,
          timestamp: new Date()
        }
      ]
    ]
  });

  const bad = await invoke(ctx.app, "PUT", "/api/devices/GW_01/config", {
    target_soil_pct: 120,
    irrigation_enabled: true
  });
  assert.equal(bad.status, 400);

  const ok = await invoke(ctx.app, "PUT", "/api/devices/GW_01/config", {
    target_soil_pct: 55,
    irrigation_enabled: true
  });
  assert.equal(ok.status, 200);
  assert.equal(ok.json.saved, true);
  assert.equal(ok.json.mqtt_published, true);
  assert.equal(ctx.configMap.get("GW_01").target_soil_pct, 55);
  assert.equal(ctx.configMap.get("GW_01").irrigation_enabled, true);
  assert.deepEqual(ctx.publishedConfigs, [
    { gatewayId: "GW_01", cfg: { target_soil_pct: 55, irrigation_enabled: true } }
  ]);

  const latestBeforeSync = await invoke(ctx.app, "GET", "/api/devices/GW_01/latest");
  assert.equal(latestBeforeSync.status, 200);
  assert.equal(latestBeforeSync.json.config_synced, false);
});

test("PUT /api/devices/:gatewayId/config returns 503 if MQTT disconnected after DB save", async () => {
  const ctx = createTestApp({ mqttConnected: false });
  const res = await invoke(ctx.app, "PUT", "/api/devices/GW_01/config", {
    target_soil_pct: 65,
    irrigation_enabled: false
  });
  assert.equal(res.status, 503);
  assert.equal(res.json.saved, true);
  assert.equal(res.json.mqtt_published, false);
  assert.equal(ctx.configMap.get("GW_01").target_soil_pct, 65);
});

test("GET /api/devices/:gatewayId/history queries aggregation pipeline and returns points", async () => {
  const points = [
    { timestamp: "2026-12-06T12:00:00.000Z", soil_pct: 32.5, target_soil_pct: 60 }
  ];
  const ctx = createTestApp({ historyPoints: points });
  const res = await invoke(ctx.app, "GET", "/api/devices/GW_01/history?hours=12&intervalSec=60");
  assert.equal(res.status, 200);
  assert.equal(res.json.points.length, 1);
  assert.equal(res.json.points[0].soil_pct, 32.5);
  assert.ok(ctx.getCapturedPipeline());
});
