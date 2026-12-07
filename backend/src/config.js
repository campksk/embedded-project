import path from "node:path";
import { fileURLToPath } from "node:url";
import dotenv from "dotenv";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
dotenv.config({ path: path.resolve(__dirname, "../.env") });

function intEnv(name, fallback) {
  const val = Number.parseInt(process.env[name] ?? "", 10);
  return Number.isFinite(val) && val > 0 ? val : fallback;
}

export const config = {
  port: intEnv("PORT", 3000),
  mongoUri: process.env.MONGO_URI || "mongodb://localhost:27017",
  mongoDbName: process.env.MONGO_DB_NAME || "smart_chili",
  mqttBrokerUrl: process.env.MQTT_BROKER_URL || "",
  mqttCaFile: process.env.MQTT_CA_FILE ? path.resolve(__dirname, "..", process.env.MQTT_CA_FILE) : "",
  httpBindHost: process.env.HTTP_BIND_HOST || "127.0.0.1",
  dashboardUsername: process.env.DASHBOARD_USERNAME || "",
  dashboardPassword: process.env.DASHBOARD_PASSWORD || "",
  mqttTelemetryTopic: process.env.MQTT_TELEMETRY_TOPIC || "smartpot/cedt/gateway/telemetry",
  mqttConfigTopic: process.env.MQTT_CONFIG_TOPIC || "smartpot/cedt/gateway/config",
  mqttCmdTopic: process.env.MQTT_CMD_TOPIC || "smartpot/cedt/gateway/cmd",
  mqttUsername: process.env.MQTT_USERNAME || "",
  mqttPassword: process.env.MQTT_PASSWORD || "",
  defaultGatewayId: process.env.DEFAULT_GATEWAY_ID || "GW_01",
  sensorStaleMs: intEnv("SENSOR_STALE_MS", 30000)
};
