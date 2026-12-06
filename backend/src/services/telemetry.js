const STRING_FIELDS = [
  "gateway_id",
  "controller_state",
  "controller_reason",
  "dosing_mode"
];
const BOOLEAN_FIELDS = [
  "pump_on",
  "node1_online",
  "node2_online",
  "sensors_fresh",
  "irrigation_enabled",
  "flow_sensor_available"
];
const NUMBER_FIELDS = [
  "soil_pct",
  "temp_c",
  "water_pct",
  "node1_lux",
  "ai_status",
  "ai_conf",
  "disease_class",
  "disease_conf",
  "flow_lpm",
  "session_water_ml",
  "total_water_ml",
  "estimated_session_water_ml",
  "estimated_total_water_ml",
  "pump_rate_ml_s",
  "pump_runtime_ms",
  "uptime_ms",
  "soil_raw",
  "target_soil_pct",
  "dose_ml",
  "preview_dose_ml",
  "moisture_error_pp"
];

const GATEWAY_ID_RE = /^[A-Za-z0-9_-]{1,64}$/;

export function isValidGatewayId(value) {
  return typeof value === "string" && GATEWAY_ID_RE.test(value);
}

export function normalizeTelemetry(raw) {
  if (!raw || typeof raw !== "object" || Array.isArray(raw)) return null;
  if (!isValidGatewayId(raw.gateway_id)) return null;

  const doc = {};
  for (const field of STRING_FIELDS) {
    doc[field] = typeof raw[field] === "string" ? raw[field].slice(0, 80) : null;
  }
  for (const field of BOOLEAN_FIELDS) {
    doc[field] = typeof raw[field] === "boolean" ? raw[field] : null;
  }
  for (const field of NUMBER_FIELDS) {
    const val = raw[field];
    doc[field] = typeof val === "number" && Number.isFinite(val) ? val : null;
  }
  return doc;
}

function isNonNegNumber(value) {
  return typeof value === "number" && Number.isFinite(value) && value >= 0;
}

function resolveWaterCounter(doc) {
  if (!doc) return null;
  if (doc.total_water_ml !== null && doc.total_water_ml !== undefined) {
    return isNonNegNumber(doc.total_water_ml)
      ? { source: "measured", value: doc.total_water_ml }
      : null;
  }
  if (isNonNegNumber(doc.estimated_total_water_ml)) {
    return { source: "estimated", value: doc.estimated_total_water_ml };
  }
  return null;
}

export function computeLifetimeWater(prev, incoming) {
  const prevLifetime = prev && isNonNegNumber(prev.lifetime_water_ml) ? prev.lifetime_water_ml : 0;
  const inCounter = resolveWaterCounter(incoming);

  if (!inCounter) {
    return { delta: 0, lifetime_water_ml: prevLifetime };
  }

  const prevCounter = resolveWaterCounter(prev);
  const inUptime = incoming?.uptime_ms;
  const canCompare =
    prevCounter &&
    prevCounter.source === inCounter.source &&
    isNonNegNumber(prev?.uptime_ms) &&
    isNonNegNumber(inUptime);

  const delta =
    canCompare && inCounter.value >= prevCounter.value && inUptime >= prev.uptime_ms
      ? inCounter.value - prevCounter.value
      : inCounter.value;

  return {
    delta,
    lifetime_water_ml: prevLifetime + delta
  };
}

export function createTelemetryIngestor({ deviceLatestState, telemetryHistory }) {
  const queues = new Map();

  async function processMessage(rawPayload) {
    const doc = normalizeTelemetry(rawPayload);
    if (!doc) return null;

    const now = new Date();
    const prev = await deviceLatestState.findOne({ gateway_id: doc.gateway_id });
    const { lifetime_water_ml } = computeLifetimeWater(prev, doc);

    const record = {
      ...doc,
      lifetime_water_ml,
      timestamp: now
    };

    await deviceLatestState.updateOne(
      { gateway_id: doc.gateway_id },
      { $set: { ...record, updated_at: now } },
      { upsert: true }
    );
    await telemetryHistory.insertOne(record);

    return record;
  }

  function enqueue(rawPayload) {
    const gatewayId = isValidGatewayId(rawPayload?.gateway_id) ? rawPayload.gateway_id : "_invalid";
    const prior = queues.get(gatewayId) || Promise.resolve();
    const next = prior
      .catch(() => {})
      .then(() => processMessage(rawPayload));
    queues.set(gatewayId, next);
    return next;
  }

  return { enqueue, processMessage };
}
