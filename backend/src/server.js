import path from "node:path";
import { fileURLToPath } from "node:url";
import express from "express";
import { config } from "./config.js";
import { connectDb } from "./db.js";
import { createTelemetryIngestor } from "./services/telemetry.js";
import { createMqttService } from "./services/mqtt.js";
import { createApiRouter } from "./routes/api.js";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const dashboardDir = path.resolve(__dirname, "../../dashboard");

async function main() {
  const { client: mongoClient, db, telemetryHistory, deviceLatestState, deviceConfig } =
    await connectDb(config);
  console.log(`[MongoDB] Connected (${config.mongoDbName})`);

  const ingestor = createTelemetryIngestor({ deviceLatestState, telemetryHistory });
  const mqttService = createMqttService(config, (payload) => ingestor.enqueue(payload));

  const app = express();
  app.use(express.json({ limit: "32kb" }));

  app.use(
    "/api",
    createApiRouter({
      db,
      deviceLatestState,
      telemetryHistory,
      deviceConfig,
      mqttService,
      sensorStaleMs: config.sensorStaleMs
    })
  );

  app.use(express.static(dashboardDir));
  app.use((err, _req, res, _next) => {
    console.error("[HTTP] Unhandled error:", err);
    res.status(500).json({ error: "Internal server error" });
  });

  const server = app.listen(config.port, () => {
    console.log(`[HTTP] Server listening at http://localhost:${config.port}`);
  });

  let shuttingDown = false;
  async function shutdown(signal) {
    if (shuttingDown) return;
    shuttingDown = true;
    console.log(`[SYS] Received ${signal}, shutting down...`);
    server.close();
    await mqttService.close();
    await mongoClient.close();
    process.exit(0);
  }

  process.on("SIGINT", () => shutdown("SIGINT"));
  process.on("SIGTERM", () => shutdown("SIGTERM"));
}

main().catch((err) => {
  console.error("[SYS] Startup failed:", err);
  process.exit(1);
});
