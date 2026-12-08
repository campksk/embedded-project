"""Offline synthetic fixture. Never writes to the live telemetry CSV."""
from datetime import datetime, timezone, timedelta
from pathlib import Path
import csv, json
from mqtt_logger import make_row, COLUMNS
from analyze import summarize

def main():
    path = Path('data/demo_simulated.csv'); path.parent.mkdir(exist_ok=True)
    rows = []
    t = datetime(2026,12,6,2,tzinfo=timezone.utc)
    for sec in range(0, 141, 5):
        total = 0 if sec == 0 else 50 if sec <= 70 else 80
        soil = 30 if sec == 0 else 32 if sec < 65 else 57 if sec <= 70 else 58 if sec < 135 else 60
        state = 'WATERING' if sec in (0,70) else 'SOAKING' if sec < 135 else 'IDLE'
        data = dict(gateway_id='GW_01',soil_pct=soil,temp_c=29.5,water_pct=78.4,
                    pump_on=state=='WATERING',node1_lux=6420.5,ai_status=0,ai_conf=.92,
                    node2_online=True,flow_lpm=0,session_water_ml=0,total_water_ml=total,
                    uptime_ms=sec*1000,controller_state=state,controller_reason='SIMULATED',
                    target_soil_pct=60,dose_ml=50 if sec==0 else 30 if sec==70 else 0,
                    preview_dose_ml=50 if sec==0 else 0,moisture_error_pp=60-soil,
                    sensors_fresh=True,irrigation_enabled=True)
        rows.append(make_row(json.dumps(data),received_at=(t+timedelta(seconds=sec)).isoformat(),source='simulation'))
    result, issues, _ = summarize(rows)
    assert result[0]['observed_water_ml']==80 and not issues
    # Reset/gap regression: neither interval may be counted.
    changed = [dict(rows[0]), dict(rows[1]), dict(rows[2]), dict(rows[3])]
    changed[2]['uptime_ms']=1; changed[2]['total_water_ml']=0
    changed[3]['received_at_utc']=(t+timedelta(seconds=100)).isoformat()
    r, issues, _=summarize(changed)
    assert r[0]['observed_water_ml']==50
    assert issues['counter_reset_or_order_or_wrap']==1 and issues['telemetry_gap']==1
    with path.open('w', encoding='utf-8', newline='') as f:
        w=csv.DictWriter(f,fieldnames=COLUMNS); w.writeheader(); w.writerows(rows)
    print('Offline demo and reset/gap checks: PASS. Synthetic data only:',path)

if __name__=='__main__': main()
