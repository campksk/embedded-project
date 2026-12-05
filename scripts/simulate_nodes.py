import time
import json
import random
import paho.mqtt.client as mqtt

BROKER = "broker.hivemq.com"
TOPIC_PREFIX = "smartpot/cedt/sim_node"

client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
client.connect(BROKER, 1883, 60)
client.loop_start()

print("กำลังจำลองข้อมูล Sensor Node 2 และ Node 3 ส่งเข้า Cloud...")
try:
    while True:
        for node_id in [2, 3]:
            payload = {
                "node_id": node_id,
                "soil_pct": random.randint(42, 68),
                "temp_c": round(random.uniform(27.5, 31.2), 1),
                "lux": round(random.uniform(4500, 12000), 1),
                "ai_status": 0
            }
            client.publish(f"{TOPIC_PREFIX}/{node_id}", json.dumps(payload))
            print(f"[SIM NODE {node_id}] -> {payload}")
        time.sleep(5)
except KeyboardInterrupt:
    client.loop_stop()