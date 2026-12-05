# Phase 5 — Smart Chili logging and performance testing

Add this folder to ESP32/scripts/phase5 on your `closed-loop` branch. It does not replace any firmware, protocol, hardware configuration, or dashboard files. Based on Phase 4 Revised telemetry. CSV is local testing storage, not the M5 cloud database.

## Run offline first (PowerShell, from ESP32)
```
cd scripts/phase5
python demo.py
python analyze.py data/demo_simulated.csv --out data/demo_analysis
```
No pip install is required for these commands. Demo data is synthetic, not evidence of actual irrigation. The demo tests an 80 ml observed delta, counter reset and gap exclusions. For plots and live MQTT, install dependencies when internet is available:
```
python -m pip install -r requirements.txt
python analyze.py data/demo_simulated.csv --out data/demo_analysis --plots
python mqtt_logger.py --output data/telemetry.csv
```
Stop logging with Ctrl+C. In another terminal, or after stopping, run:
```
python analyze.py data/telemetry.csv --out data/real_analysis --plots
```
Default broker/topic/gateway: broker.hivemq.com:1883, smartpot/cedt/gateway/telemetry, GW_01. Override via --broker, --port, --topic, --gateway. If a private TLS broker is configured, use --tls and environment variables MQTT_USERNAME / MQTT_PASSWORD (never commit secrets). No publish or actuator commands. Public broker can receive other people's data or spoofed GW_01 messages; use a unique authenticated topic/broker and coordinate with team for verified tests. Retained messages ignored, QoS 0 matches current firmware; no delivery guarantee. One logger per output file. Keep live data outside Git (data/ ignored). `source=mqtt` means received, not independently verified. Use separate files per experiment, preferably start before powering the board. No live broker test performed here.

## Interpret output
- received_at_utc is logger reception time, not sensor acquisition time; daily groups use Thailand UTC+7.
- Raw JSON and all Phase 4 fields stored; missing or malformed fields left blank in extracted columns. Sensor sentinel values retained in raw data. Analysis filters range/online flags; node1_lux has no freshness timestamp, so light may be stale. Temperature -1 treated as missing as in firmware. Means are sample means, not time-weighted. No causal claims.
- Water usage = difference of cumulative flow counter in consecutive valid snapshots within same local day, monotonic uptime and <=20 s gaps. First sample not a delta. Duplicate snapshots skipped; resets, wrap, ordering anomalies, midnight boundaries and gaps excluded. Counter reboot detection is heuristic without boot ID; cannot recover lost usage. `observed_water_ml` is only volume accounted for in accepted intervals, not necessarily daily consumption. Coverage shown in seconds. Verify counter calibration and actual source. Session volume and dose must not be summed across repeated packets. Plots show reception-time series, not high-resolution pump events; short pulses may be missed. `pump_on` is commanded relay state, not independent pump measurement. Do not derive PDR, precise latency or actual uptime from these samples alone.
- `data/analysis` output includes daily_summary.csv, quality_report.txt and optional PNGs. Separate synthetic and real paths. For future analytics use comparable days with coverage, fixed configuration, and record environmental confounders. Consider adding boot ID, sequence and acquisition timestamps in a future protocol revision with teammates.

## Tomorrow: build and calibrate
1. Teammate builds Phase 4 Revised using `pio run -e gateway_s3` from ESP32. Keep pump physically disconnected and IRRIGATION_ENABLE_PUMP=false. Verify actual telemetry and DISARMED preview.
2. Before live irrigation, hardware teammate verifies electrical safe-off, tank and soil calibration, flow meter signal, physical cutoff and supervised safety. Never leave unattended. Current thresholds/Kp/timeout are provisional. Do not enable actual pump until checks pass. Review firmware limitations in README_PHASE4_REVISED.md.
3. Flow calibration: record independent measured volume in a graduated cup and actual counter increment or raw pulse count if teammate exposes it. Current assumed factor 98 Hz/(L/min), 5880 pulses/L. New factor = sum(pulses)*1000/(60*sum(actual_ml)); if only measured volume using old calibration is available, factor_new = factor_old*sum(measured_ml)/sum(actual_ml). Verify separately after adjustment. MAE = mean(abs(measured_ml - actual_ml)). Use calibration_flow.csv. Only test with safe controlled setup and suitable measured doses.
4. Soil response: use calibration_soil.csv. Measure soil before, known actual water dose, soil after a stable soak period. Kp_i = actual_ml/(soil_after_pct-soil_before_pct), only valid positive changes exceeding noise. Test multiple starting moistures, use median as initial gain, then validate with separate trials. Soil_pct is calibrated relative reading, not absolute volumetric water content. 60 s soak, 35/60% thresholds, 50/300 ml caps need validation for actual pot. Avoid excessive watering. No automated parameter updates.
5. hardware_tests.csv is a blank test plan; fill actual result and evidence. Test no-flow/timeout safely via simulated input or isolated rig, never deliberately dry-run pump. Test network failure and node loss under supervision. Relay off command is not proof of physical stop. Fault reset is local serial `r`; only after inspection because dry soil may start immediately when armed. No hardware results supplied.
6. Metrics: flow volume accuracy vs cup; latency from local event timestamps or synchronized instrument; PDR from sender/receiver unique sequence logs (current telemetry lacks sequence); 24h uptime from independent monitoring and defined availability, not merely logger duration. Record repeated tests mean/min/max and compare targets. Test actual site if possible. Use real values only in report. Cloud storage/Dashboard and AI work remain group responsibilities.
