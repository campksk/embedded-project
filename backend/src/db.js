import { MongoClient } from "mongodb";

export async function connectDb(config) {
  const client = new MongoClient(config.mongoUri);
  await client.connect();
  const db = client.db(config.mongoDbName);

  const existing = await db
    .listCollections({ name: "telemetry_history" }, { nameOnly: true })
    .toArray();

  if (existing.length === 0) {
    await db.createCollection("telemetry_history", {
      timeseries: {
        timeField: "timestamp",
        metaField: "gateway_id",
        granularity: "seconds"
      }
    });
  }

  const telemetryHistory = db.collection("telemetry_history");
  const deviceLatestState = db.collection("device_latest_state");
  const deviceConfig = db.collection("device_config");

  await Promise.all([
    telemetryHistory.createIndex({ gateway_id: 1, timestamp: -1 }),
    deviceLatestState.createIndex({ gateway_id: 1 }, { unique: true }),
    deviceConfig.createIndex({ gateway_id: 1 }, { unique: true })
  ]);

  return { client, db, telemetryHistory, deviceLatestState, deviceConfig };
}
