"""Read-only MQTT telemetry logger for the Phase 4 Revised gateway."""
import argparse
import csv
from datetime import datetime, timezone
import json
import math
from pathlib import Path
import re
import os

FIELDS = ('gateway_id soil_pct temp_c water_pct pump_on node1_lux ai_status ai_conf '
          'node2_online flow_lpm session_water_ml total_water_ml uptime_ms controller_state '
          'controller_reason target_soil_pct dose_ml preview_dose_ml moisture_error_pp '
          'sensors_fresh irrigation_enabled').split()
COLUMNS = ['received_at_utc', 'source'] + FIELDS + ['raw_json']


def make_row(payload, gateway='GW_01', received_at=None, source='mqtt'):
    data = json.loads(payload)
    if not isinstance(data, dict) or data.get('gateway_id') != gateway:
        return None
    row = {'received_at_utc': received_at or datetime.now(timezone.utc).isoformat(),
           'source': source, 'raw_json': json.dumps(data, ensure_ascii=False)}
    for key in FIELDS:
        val = data.get(key)
        if isinstance(val, bool):
            row[key] = str(val).lower()
        elif isinstance(val, (float, int)) and math.isfinite(val):
            row[key] = val
        elif isinstance(val, str) and re.fullmatch(r'[A-Za-z0-9_ -]{1,80}', val) and val[0].isalnum():
            row[key] = val
        else:
            row[key] = ''  # raw JSON remains available; do not invent missing values
    return row


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--broker', default='broker.hivemq.com')
    p.add_argument('--port', type=int, default=1883)
    p.add_argument('--topic', default='smartpot/cedt/gateway/telemetry')
    p.add_argument('--gateway', default='GW_01')
    p.add_argument('--tls', action='store_true')
    p.add_argument('--output', type=Path, default=Path('data/telemetry.csv'))
    args = p.parse_args()
    import paho.mqtt.client as mqtt
    args.output.parent.mkdir(parents=True, exist_ok=True)
    if args.output.exists() and args.output.stat().st_size:
        with args.output.open(encoding='utf-8', newline='') as f:
            if next(csv.reader(f), []) != COLUMNS:
                raise SystemExit('CSV header mismatch: use a new --output file.')
    with args.output.open('a', encoding='utf-8', newline='') as f:
        writer = csv.DictWriter(f, fieldnames=COLUMNS)
        if f.tell() == 0:
            writer.writeheader(); f.flush()
        def on_connect(client, userdata, flags, reason_code, properties):
            print('MQTT:', reason_code, flush=True)
            if reason_code == 0:
                client.subscribe(args.topic, qos=0)
        def on_message(client, userdata, msg):
            if msg.retain:  # avoid counting old retained messages as live samples
                return
            try:
                row = make_row(msg.payload.decode('utf-8'), args.gateway)
            except (ValueError, TypeError, OverflowError) as exc:
                print('Skipped invalid payload:', exc, flush=True); return
            if row is not None:
                writer.writerow(row); f.flush()
                print(row['received_at_utc'], 'soil=', row['soil_pct'],
                      'state=', row['controller_state'], 'total_ml=', row['total_water_ml'], flush=True)
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
        client.on_connect = on_connect
        client.on_message = on_message
        if args.tls:
            client.tls_set()
        user = os.getenv('MQTT_USERNAME')
        if user:
            if not args.tls:
                raise SystemExit('Refusing to send credentials without TLS.')
            client.username_pw_set(user, os.getenv('MQTT_PASSWORD'))
        print('Logging to', args.output, '(subscribe only; Ctrl+C to stop)', flush=True)
        client.connect_async(args.broker, args.port, 60)
        try:
            client.loop_forever(retry_first_connection=True)
        except KeyboardInterrupt:
            print('\nStopped.')
        finally:
            client.disconnect()

if __name__ == '__main__':
    main()
