import mqtt from "mqtt";

export function createMqttService(config, onTelemetry) {
  const options = {
    clientId: `smart-chili-backend-${Math.random().toString(16).slice(2, 10)}`,
    clean: true,
    reconnectPeriod: 3000,
    connectTimeout: 10000
  };
  if (config.mqttUsername) {
    options.username = config.mqttUsername;
    options.password = config.mqttPassword;
  }

  const client = mqtt.connect(config.mqttBrokerUrl, options);

  client.on("connect", () => {
    console.log(`[MQTT] Connected to ${config.mqttBrokerUrl}`);
    client.subscribe(config.mqttTelemetryTopic, { qos: 0 }, (err) => {
      if (err) console.error("[MQTT] Subscribe error:", err.message);
    });
  });

  client.on("message", async (topic, payload, packet) => {
    if (topic !== config.mqttTelemetryTopic || packet?.retain) return;
    let parsed;
    try {
      parsed = JSON.parse(payload.toString("utf8"));
    } catch {
      console.warn("[MQTT] Ignored invalid JSON payload");
      return;
    }
    try {
      await onTelemetry(parsed);
    } catch (err) {
      console.error("[MQTT] Telemetry ingest error:", err.message);
    }
  });

  client.on("error", (err) => {
    console.error("[MQTT] Client error:", err.message);
  });

  function publishConfig(gatewayId, { target_soil_pct, irrigation_enabled }) {
    if (!client.connected) {
      return Promise.reject(new Error("MQTT broker is not connected"));
    }
    const payload = JSON.stringify({
      gateway_id: gatewayId,
      target_soil_pct,
      irrigation_enabled
    });
    return new Promise((resolve, reject) => {
      client.publish(config.mqttConfigTopic, payload, { qos: 1, retain: true }, (err) => {
        if (err) reject(err);
        else resolve();
      });
    });
  }

  function publishCommand(command) {
    if (!client.connected) {
      return Promise.reject(new Error("MQTT broker is not connected"));
    }
    return new Promise((resolve, reject) => {
      client.publish(config.mqttCmdTopic, command, { qos: 0, retain: false }, (err) => {
        if (err) reject(err);
        else resolve();
      });
    });
  }

  function close() {
    return new Promise((resolve) => {
      client.end(false, {}, () => resolve());
    });
  }

  return {
    isConnected: () => client.connected,
    publishConfig,
    publishCommand,
    close
  };
}
