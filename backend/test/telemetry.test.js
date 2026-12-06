import test from "node:test";
import assert from "node:assert/strict";
import {
  computeLifetimeWater,
  createTelemetryIngestor,
  normalizeTelemetry
} from "../src/services/telemetry.js";
import { buildHistoryPipeline } from "../src/routes/api.js";

const BASE_PAYLOAD = {
  gateway_id: "GW_01",
  soil_pct: 30,
  temp_c: 26,
  water_pct: 78.4,
  pump_on: false,
  node1_online: true,
  node1_lux: 15000,
  ai_status: 0,
  ai_conf: 0.75,
  disease_class: 2,
  disease_conf: 0.824219,
  node2_online: true,
  flow_lpm: 0,
  session_water_ml: 0,
  total_water_ml: 0,
  uptime_ms: 522529,
  soil_raw: 2630,
  controller_state: "DISARMED",
  controller_reason: "WATER_PULSE",
  target_soil_pct: 60,
  dose_ml: 0,
  preview_dose_ml: 50,
  moisture_error_pp: 30,
  sensors_fresh: true,
  irrigation_enabled: false
};

test("normalizeTelemetry keeps all 31 fields including TIMED_PUMP and negative sentinels", () => {
  const payload = {
    ...BASE_PAYLOAD,
    soil_pct: -1,
    temp_c: -1,
    disease_class: -1,
    dosing_mode: "TIMED_PUMP",
    flow_sensor_available: false,
    flow_lpm: null,
    session_water_ml: null,
    total_water_ml: null,
    estimated_session_water_ml: 35,
    estimated_total_water_ml: 70,
    pump_rate_ml_s: 35,
    pump_runtime_ms: 2000
  };
  const doc = normalizeTelemetry(payload);
  assert.equal(Object.keys(doc).length, 31);
  assert.equal(doc.soil_pct, -1);
  assert.equal(doc.temp_c, -1);
  assert.equal(doc.disease_class, -1);
  assert.equal(doc.dosing_mode, "TIMED_PUMP");
  assert.equal(doc.flow_sensor_available, false);
  assert.equal(doc.total_water_ml, null);
  assert.equal(doc.estimated_session_water_ml, 35);
  assert.equal(doc.estimated_total_water_ml, 70);
  assert.equal(doc.pump_rate_ml_s, 35);
  assert.equal(doc.pump_runtime_ms, 2000);
});

test("computeLifetimeWater handles first packet, monotonic increase, and reboot reset", () => {
  const first = computeLifetimeWater(null, { total_water_ml: 25, uptime_ms: 10000 });
  assert.deepEqual(first, { delta: 25, lifetime_water_ml: 25 });

  const next = computeLifetimeWater(
    { total_water_ml: 25, uptime_ms: 10000, lifetime_water_ml: 25 },
    { total_water_ml: 80, uptime_ms: 25000 }
  );
  assert.deepEqual(next, { delta: 55, lifetime_water_ml: 80 });

  const dup = computeLifetimeWater(
    { total_water_ml: 80, uptime_ms: 25000, lifetime_water_ml: 80 },
    { total_water_ml: 80, uptime_ms: 25000 }
  );
  assert.deepEqual(dup, { delta: 0, lifetime_water_ml: 80 });

  const rebootZero = computeLifetimeWater(
    { total_water_ml: 80, uptime_ms: 25000, lifetime_water_ml: 80 },
    { total_water_ml: 0, uptime_ms: 4000 }
  );
  assert.deepEqual(rebootZero, { delta: 0, lifetime_water_ml: 80 });

  const rebootWithFlow = computeLifetimeWater(
    { total_water_ml: 80, uptime_ms: 25000, lifetime_water_ml: 80 },
    { total_water_ml: 15, uptime_ms: 8000 }
  );
  assert.deepEqual(rebootWithFlow, { delta: 15, lifetime_water_ml: 95 });
});

test("computeLifetimeWater guards against negative total_water_ml", () => {
  const noPrev = computeLifetimeWater(null, { total_water_ml: -1, uptime_ms: 5000 });
  assert.deepEqual(noPrev, { delta: 0, lifetime_water_ml: 0 });

  const withPrev = computeLifetimeWater(
    { total_water_ml: 40, uptime_ms: 20000, lifetime_water_ml: 140 },
    { total_water_ml: -5, estimated_total_water_ml: 50, uptime_ms: 25000 }
  );
  assert.deepEqual(withPrev, { delta: 0, lifetime_water_ml: 140 });
});

test("computeLifetimeWater falls back to estimated_total_water_ml in TIMED_PUMP mode", () => {
  const first = computeLifetimeWater(null, {
    total_water_ml: null,
    estimated_total_water_ml: 35,
    uptime_ms: 10000
  });
  assert.deepEqual(first, { delta: 35, lifetime_water_ml: 35 });

  const inc = computeLifetimeWater(
    {
      total_water_ml: null,
      estimated_total_water_ml: 35,
      uptime_ms: 10000,
      lifetime_water_ml: 35
    },
    {
      total_water_ml: null,
      estimated_total_water_ml: 85,
      uptime_ms: 25000
    }
  );
  assert.deepEqual(inc, { delta: 50, lifetime_water_ml: 85 });

  const reboot = computeLifetimeWater(
    {
      total_water_ml: null,
      estimated_total_water_ml: 85,
      uptime_ms: 25000,
      lifetime_water_ml: 85
    },
    {
      total_water_ml: null,
      estimated_total_water_ml: 20,
      uptime_ms: 4000
    }
  );
  assert.deepEqual(reboot, { delta: 20, lifetime_water_ml: 105 });

  const uncalibrated = computeLifetimeWater(
    {
      total_water_ml: null,
      estimated_total_water_ml: 20,
      uptime_ms: 4000,
      lifetime_water_ml: 105
    },
    {
      total_water_ml: null,
      estimated_total_water_ml: null,
      uptime_ms: 9000
    }
  );
  assert.deepEqual(uncalibrated, { delta: 0, lifetime_water_ml: 105 });

  const negEst = computeLifetimeWater(
    {
      total_water_ml: null,
      estimated_total_water_ml: 20,
      uptime_ms: 4000,
      lifetime_water_ml: 105
    },
    {
      total_water_ml: null,
      estimated_total_water_ml: -1,
      uptime_ms: 9000
    }
  );
  assert.deepEqual(negEst, { delta: 0, lifetime_water_ml: 105 });
});

test("createTelemetryIngestor updates latest state and appends history across reboot", async () => {
  const latestMap = new Map();
  const historyRows = [];

  const deviceLatestState = {
    async findOne({ gateway_id }) {
      return latestMap.get(gateway_id) || null;
    },
    async updateOne({ gateway_id }, { $set }) {
      latestMap.set(gateway_id, { ...$set });
    }
  };
  const telemetryHistory = {
    async insertOne(doc) {
      historyRows.push(doc);
    }
  };

  const ingestor = createTelemetryIngestor({ deviceLatestState, telemetryHistory });
  await ingestor.enqueue({ ...BASE_PAYLOAD, total_water_ml: 50, uptime_ms: 10000 });
  await ingestor.enqueue({ ...BASE_PAYLOAD, total_water_ml: 90, uptime_ms: 20000 });
  await ingestor.enqueue({ ...BASE_PAYLOAD, total_water_ml: 12, uptime_ms: 3000 });

  assert.equal(historyRows.length, 3);
  assert.equal(historyRows[0].lifetime_water_ml, 50);
  assert.equal(historyRows[1].lifetime_water_ml, 90);
  assert.equal(historyRows[2].lifetime_water_ml, 102);
  assert.equal(latestMap.get("GW_01").lifetime_water_ml, 102);
});

test("createTelemetryIngestor accumulates TIMED_PUMP estimated water across reboot", async () => {
  const latestMap = new Map();
  const historyRows = [];

  const deviceLatestState = {
    async findOne({ gateway_id }) {
      return latestMap.get(gateway_id) || null;
    },
    async updateOne({ gateway_id }, { $set }) {
      latestMap.set(gateway_id, { ...$set });
    }
  };
  const telemetryHistory = {
    async insertOne(doc) {
      historyRows.push(doc);
    }
  };

  const timedBase = {
    ...BASE_PAYLOAD,
    dosing_mode: "TIMED_PUMP",
    flow_sensor_available: false,
    flow_lpm: null,
    session_water_ml: null,
    total_water_ml: null,
    pump_rate_ml_s: 35,
    pump_runtime_ms: 1000
  };

  const ingestor = createTelemetryIngestor({ deviceLatestState, telemetryHistory });
  await ingestor.enqueue({ ...timedBase, estimated_total_water_ml: 35, uptime_ms: 10000 });
  await ingestor.enqueue({ ...timedBase, estimated_total_water_ml: 70, uptime_ms: 20000 });
  await ingestor.enqueue({ ...timedBase, estimated_total_water_ml: 15, uptime_ms: 3000 });

  assert.equal(historyRows.length, 3);
  assert.equal(historyRows[0].lifetime_water_ml, 35);
  assert.equal(historyRows[1].lifetime_water_ml, 70);
  assert.equal(historyRows[2].lifetime_water_ml, 85);
  assert.equal(latestMap.get("GW_01").dosing_mode, "TIMED_PUMP");
  assert.equal(latestMap.get("GW_01").lifetime_water_ml, 85);
});

test("buildHistoryPipeline excludes sentinel < 0 values using $$REMOVE", () => {
  const pipeline = buildHistoryPipeline("GW_01", new Date("2026-01-01T00:00:00Z"), 60);
  const groupStage = pipeline.find((s) => s.$group)?.$group;
  assert.ok(groupStage);
  assert.equal(groupStage.soil_pct.$avg.$cond[2], "$$REMOVE");
  assert.equal(groupStage.temp_c.$avg.$cond[2], "$$REMOVE");
  assert.equal(groupStage.water_pct.$avg.$cond[2], "$$REMOVE");
  assert.equal(groupStage.node1_lux.$avg.$cond[2], "$$REMOVE");
});
