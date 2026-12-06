import { Router } from "express";
import { isValidGatewayId } from "../services/telemetry.js";

export function buildHistoryPipeline(gatewayId, since, intervalSec) {
  return [
    { $match: { gateway_id: gatewayId, timestamp: { $gte: since } } },
    { $sort: { timestamp: 1 } },
    {
      $group: {
        _id: {
          $dateTrunc: {
            date: "$timestamp",
            unit: "second",
            binSize: intervalSec
          }
        },
        soil_pct: {
          $avg: {
            $cond: [
              {
                $and: [
                  { $eq: ["$node2_online", true] },
                  { $gte: ["$soil_pct", 0] },
                  { $lte: ["$soil_pct", 100] }
                ]
              },
              "$soil_pct",
              "$$REMOVE"
            ]
          }
        },
        temp_c: {
          $avg: {
            $cond: [
              {
                $and: [
                  { $eq: ["$node2_online", true] },
                  { $gte: ["$temp_c", 0] }
                ]
              },
              "$temp_c",
              "$$REMOVE"
            ]
          }
        },
        water_pct: {
          $avg: {
            $cond: [
              {
                $and: [
                  { $gte: ["$water_pct", 0] },
                  { $lte: ["$water_pct", 100] }
                ]
              },
              "$water_pct",
              "$$REMOVE"
            ]
          }
        },
        node1_lux: {
          $avg: {
            $cond: [
              {
                $and: [
                  { $eq: ["$node1_online", true] },
                  { $gte: ["$node1_lux", 0] }
                ]
              },
              "$node1_lux",
              "$$REMOVE"
            ]
          }
        },
        target_soil_pct: {
          $last: {
            $cond: [
              {
                $and: [
                  { $gte: ["$target_soil_pct", 0] },
                  { $lte: ["$target_soil_pct", 100] }
                ]
              },
              "$target_soil_pct",
              "$$REMOVE"
            ]
          }
        },
        lifetime_water_ml: {
          $max: {
            $cond: [
              { $gte: ["$lifetime_water_ml", 0] },
              "$lifetime_water_ml",
              "$$REMOVE"
            ]
          }
        }
      }
    },
    { $sort: { _id: 1 } },
    {
      $project: {
        _id: 0,
        timestamp: "$_id",
        soil_pct: 1,
        temp_c: 1,
        water_pct: 1,
        node1_lux: 1,
        target_soil_pct: 1,
        lifetime_water_ml: 1
      }
    }
  ];
}

function clampInt(raw, fallback, min, max) {
  const num = Number.parseInt(raw ?? "", 10);
  if (!Number.isFinite(num)) return fallback;
  return Math.min(max, Math.max(min, num));
}

function isConfigSynced(telemetry, desired) {
  if (!desired) return true;
  if (!telemetry) return false;
  return (
    typeof telemetry.target_soil_pct === "number" &&
    Math.abs(telemetry.target_soil_pct - desired.target_soil_pct) < 0.05 &&
    telemetry.irrigation_enabled === desired.irrigation_enabled
  );
}

export function createApiRouter({
  db,
  deviceLatestState,
  telemetryHistory,
  deviceConfig,
  mqttService,
  sensorStaleMs
}) {
  const router = Router();

  router.param("gatewayId", (req, res, next, gatewayId) => {
    if (!isValidGatewayId(gatewayId)) {
      return res.status(400).json({ error: "Invalid gateway_id" });
    }
    return next();
  });

  router.get("/health", async (_req, res) => {
    let mongoOk = false;
    try {
      await db.command({ ping: 1 });
      mongoOk = true;
    } catch {
      mongoOk = false;
    }
    const mqttConnected = mqttService.isConnected();
    res.status(mongoOk ? 200 : 503).json({
      ok: mongoOk,
      mongodb: mongoOk,
      mqtt_connected: mqttConnected,
      timestamp: new Date().toISOString()
    });
  });

  router.get("/devices/:gatewayId/latest", async (req, res, next) => {
    try {
      const { gatewayId } = req.params;
      const [latest, desired] = await Promise.all([
        deviceLatestState.findOne({ gateway_id: gatewayId }, { projection: { _id: 0 } }),
        deviceConfig.findOne({ gateway_id: gatewayId }, { projection: { _id: 0 } })
      ]);

      const stale =
        !latest?.timestamp ||
        Date.now() - new Date(latest.timestamp).getTime() > sensorStaleMs;

      res.json({
        gateway_id: gatewayId,
        stale,
        telemetry: latest || null,
        desired_config: desired || null,
        config_synced: isConfigSynced(latest, desired)
      });
    } catch (err) {
      next(err);
    }
  });

  router.get("/devices/:gatewayId/history", async (req, res, next) => {
    try {
      const { gatewayId } = req.params;
      const hours = clampInt(req.query.hours, 12, 1, 168);
      const intervalSec = clampInt(req.query.intervalSec, 60, 5, 3600);
      const since = new Date(Date.now() - hours * 3600 * 1000);

      const pipeline = buildHistoryPipeline(gatewayId, since, intervalSec);
      const points = await telemetryHistory.aggregate(pipeline).toArray();

      res.json({
        gateway_id: gatewayId,
        hours,
        interval_sec: intervalSec,
        points
      });
    } catch (err) {
      next(err);
    }
  });

  router.get("/devices/:gatewayId/config", async (req, res, next) => {
    try {
      const { gatewayId } = req.params;
      const [desired, latest] = await Promise.all([
        deviceConfig.findOne({ gateway_id: gatewayId }, { projection: { _id: 0 } }),
        deviceLatestState.findOne({ gateway_id: gatewayId }, { projection: { _id: 0 } })
      ]);

      res.json({
        gateway_id: gatewayId,
        desired_config: desired || {
          gateway_id: gatewayId,
          target_soil_pct: latest?.target_soil_pct ?? 60,
          irrigation_enabled: latest?.irrigation_enabled ?? false,
          updated_at: null
        },
        config_synced: isConfigSynced(latest, desired)
      });
    } catch (err) {
      next(err);
    }
  });

  router.put("/devices/:gatewayId/config", async (req, res, next) => {
    try {
      const { gatewayId } = req.params;
      const { target_soil_pct: targetSoilPct, irrigation_enabled: irrigationEnabled } = req.body ?? {};

      if (
        typeof targetSoilPct !== "number" ||
        !Number.isFinite(targetSoilPct) ||
        targetSoilPct < 0 ||
        targetSoilPct > 100
      ) {
        return res.status(400).json({ error: "target_soil_pct must be a number between 0 and 100" });
      }
      if (typeof irrigationEnabled !== "boolean") {
        return res.status(400).json({ error: "irrigation_enabled must be a boolean" });
      }

      const updatedAt = new Date();
      const desiredConfig = {
        gateway_id: gatewayId,
        target_soil_pct: targetSoilPct,
        irrigation_enabled: irrigationEnabled,
        updated_at: updatedAt
      };

      await deviceConfig.updateOne(
        { gateway_id: gatewayId },
        { $set: desiredConfig },
        { upsert: true }
      );

      try {
        await mqttService.publishConfig(gatewayId, {
          target_soil_pct: targetSoilPct,
          irrigation_enabled: irrigationEnabled
        });
      } catch (err) {
        return res.status(503).json({
          error: `Config saved to MongoDB, but MQTT publish failed: ${err.message}`,
          saved: true,
          mqtt_published: false,
          desired_config: desiredConfig
        });
      }

      return res.json({
        saved: true,
        mqtt_published: true,
        desired_config: desiredConfig
      });
    } catch (err) {
      next(err);
    }
  });

  return router;
}
