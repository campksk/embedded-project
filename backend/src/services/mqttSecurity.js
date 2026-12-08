import { readFileSync } from "node:fs";
import { createSecureContext } from "node:tls";
import { X509Certificate } from "node:crypto";

export function secureMqttOptions(config) {
  let url;
  try { url = new URL(config.mqttBrokerUrl); }
  catch { throw new Error("Set MQTT_BROKER_URL to the private mqtts:// hostname:8883"); }
  if (url.protocol !== "mqtts:" || url.port !== "8883" || !url.hostname || url.username || url.password) {
    throw new Error("Only mqtts://hostname:8883 without URL credentials is allowed");
  }
  if (!config.mqttUsername || !config.mqttPassword || !config.mqttCaFile) {
    throw new Error("MQTT_USERNAME, MQTT_PASSWORD and MQTT_CA_FILE are required");
  }
  const ca = readFileSync(config.mqttCaFile);
  const certs = ca.toString("utf8").match(/-----BEGIN CERTIFICATE-----[\s\S]+?-----END CERTIFICATE-----/g);
  if (!certs?.length || !certs.every(pem => new X509Certificate(pem).ca)) {
    throw new Error("MQTT_CA_FILE must contain trusted CA certificate(s) in PEM format");
  }
  createSecureContext({ ca });
  return {
    username: config.mqttUsername,
    password: config.mqttPassword,
    ca,
    servername: url.hostname,
    rejectUnauthorized: true,
    minVersion: "TLSv1.2"
  };
}
