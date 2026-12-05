"""Summarize observed telemetry; never assume missing intervals delivered zero water."""
import argparse
import csv
from collections import defaultdict, Counter
from datetime import datetime, timezone, timedelta
import math
from pathlib import Path
from statistics import mean

THAI = timezone(timedelta(hours=7))

def number(row, key, low=0, high=math.inf):
    try:
        v = float(row[key])
        return v if math.isfinite(v) and low <= v <= high else None
    except (KeyError, TypeError, ValueError):
        return None

def summarize(rows, max_gap=20):
    daily = defaultdict(lambda: {'soil': [], 'temp': [], 'lux': [], 'ml': 0.0,
                                 'intervals': 0, 'seconds': 0.0, 'samples': 0})
    issues = Counter()
    points = []
    prev = None
    for r in rows:
        try:
            t = datetime.fromisoformat(r['received_at_utc'])
            if t.tzinfo is None: raise ValueError('missing timezone')
        except (ValueError, KeyError, TypeError):
            issues['bad_timestamp'] += 1; prev = None; continue
        day = t.astimezone(THAI).date().isoformat()
        up = number(r, 'uptime_ms', 0, 4294967295)
        total = number(r, 'total_water_ml')
        if prev and t <= prev[0]:
            issues['non_increasing_receive_time'] += 1; continue
        if prev and up is not None and up == prev[2] and total == prev[3]:
            issues['duplicate_snapshot'] += 1; continue
        d = daily[day]; d['samples'] += 1
        soil = number(r, 'soil_pct', 0, 100) if r.get('node2_online') == 'true' else None
        temp = number(r, 'temp_c', -50, 125) if r.get('node2_online') == 'true' else None
        if temp == -1: temp = None  # firmware sentinel (also excludes genuine -1 C)
        lux = number(r, 'node1_lux')
        for key, value in [('soil', soil), ('temp', temp), ('lux', lux)]:
            if value is not None: d[key].append(value)
        delta = None
        if prev:
            pt, pd, pu, pv = prev
            dt = (t - pt).total_seconds()
            if None in (up, total, pu, pv): issues['missing_counter'] += 1
            elif up <= pu or total < pv: issues['counter_reset_or_order_or_wrap'] += 1
            elif day != pd: issues['midnight_boundary'] += 1
            elif dt > max_gap or (up-pu)/1000 > max_gap: issues['telemetry_gap'] += 1
            else:
                delta = total - pv
                d['ml'] += delta; d['intervals'] += 1; d['seconds'] += dt
        prev = (t, day, up, total)
        points.append((t.astimezone(THAI), soil, number(r,'target_soil_pct',0,100),
                       number(r,'water_pct',0,100), delta, r.get('controller_state',''),
                       r.get('pump_on',''), temp, lux))
    result = []
    for day, d in sorted(daily.items()):
        def avg(k): return round(mean(d[k]), 3) if d[k] else ''
        result.append({'date_th': day, 'samples': d['samples'],
                       'mean_soil_pct': avg('soil'), 'mean_temp_c': avg('temp'),
                       'mean_lux': avg('lux'), 'observed_water_ml': round(d['ml'],3) if d['intervals'] else '',
                       'accepted_intervals': d['intervals'], 'covered_seconds': round(d['seconds'],1)})
    return result, issues, points

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('csv_file', type=Path)
    p.add_argument('--out', type=Path, default=Path('data/analysis'))
    p.add_argument('--gateway', default='GW_01')
    p.add_argument('--max-gap', type=float, default=20)
    p.add_argument('--plots', action='store_true')
    args = p.parse_args()
    if args.max_gap <= 0: p.error('--max-gap must be positive')
    with args.csv_file.open(encoding='utf-8-sig', newline='') as f:
        rows = [r for r in csv.DictReader(f) if r.get('gateway_id') == args.gateway]
    if not rows: raise SystemExit('No samples for this gateway.')
    sources = {r.get('source') for r in rows}
    if len(sources) != 1 or not sources <= {'mqtt','simulation'}:
        raise SystemExit('Use a single known data source (mqtt or simulation) per input file.')
    source = next(iter(sources))
    result, issues, points = summarize(rows, args.max_gap)
    if not result: raise SystemExit('No valid timestamps.')
    args.out.mkdir(parents=True, exist_ok=True)
    out = args.out / 'daily_summary.csv'
    with out.open('w', encoding='utf-8', newline='') as f:
        w = csv.DictWriter(f, fieldnames=['source']+list(result[0])); w.writeheader()
        w.writerows([{'source':source, **r} for r in result])
    print('SOURCE:', source, '| samples:', len(rows))
    for r in result: print(r)
    print('Excluded intervals / rows:', dict(issues))
    print('Observed volume is not a complete daily total; check coverage and calibration.')
    print('Saved:', out)
    (args.out/'quality_report.txt').write_text(f'Source: {source}\nRows: {len(rows)}\nExcluded: {dict(issues)}\nMax gap: {args.max_gap}s\nObserved deltas only; not complete daily usage.\n', encoding='utf-8')
    if args.plots:
        import matplotlib
        matplotlib.use('Agg')
        import matplotlib.pyplot as plt
        import matplotlib.dates as mdates
        times = [r[0] for r in points]
        def chart(name, series, ylabel):
            plt.figure(figsize=(10,4))
            for label, values in series:
                plt.plot(times, [float('nan') if x is None else x for x in values], label=label, marker='.', markersize=3)
            plt.title(f'{name} — {source.upper()}'); plt.ylabel(ylabel); plt.xlabel('Received time (UTC+7)')
            plt.legend(); plt.gca().xaxis.set_major_formatter(mdates.DateFormatter('%H:%M:%S', tz=THAI))
            plt.gcf().autofmt_xdate(); plt.tight_layout()
            plt.savefig(args.out/(name+'.png'), dpi=150); plt.close()
        chart('soil_response', [('Soil',[r[1] for r in points]),('Target',[r[2] for r in points])], '%')
        chart('water_delta', [('Observed interval volume',[r[4] for r in points])], 'ml / interval')
        chart('temperature', [('Temperature',[r[7] for r in points])], 'C')
        chart('light', [('Light',[r[8] for r in points])], 'lux')

if __name__ == '__main__': main()
