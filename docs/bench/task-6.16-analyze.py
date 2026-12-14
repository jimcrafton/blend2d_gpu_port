import csv, glob, os, statistics, sys

folder = sys.argv[1]

def pct(values, p):
    if not values:
        return float('nan')
    s = sorted(values)
    k = min(len(s) - 1, max(0, int(round(p / 100.0 * (len(s) - 1)))))
    return s[k]

rows_out = []
for path in sorted(glob.glob(os.path.join(folder, '*.csv'))):
    start = int(open(path + '.start').read().strip()) if os.path.exists(path + '.start') else 1
    with open(path, newline='') as f:
        lines = f.read().splitlines()
    header = lines[0].split(',')
    data = [dict(zip(header, l.split(','))) for l in lines[max(1, start):]]
    data = [d for d in data if d.get('root') == 'rootview']
    name = os.path.basename(path)[:-4]
    if not data:
        rows_out.append((name, 0) + (float('nan'),) * 7)
        continue
    total = [float(d['total_ms']) for d in data]
    paint = [float(d['paint_ms']) for d in data]
    present = [float(d['present_ms']) for d in data]
    gpu = [float(d['gpu_wait_ms']) for d in data]
    area = [float(d['region_w']) * float(d['region_h']) / 1e6 for d in data]
    rows_out.append((name, len(data), statistics.median(paint), statistics.median(present), statistics.median(gpu),
                     statistics.median(total), pct(total, 95), statistics.median(area), sum(total)))

print(f"{'run':42} {'n':>4} {'paint':>7} {'present':>7} {'gpuwait':>7} {'total':>7} {'p95':>7} {'Mpx':>5} {'sum':>8}")
for r in rows_out:
    print(f"{r[0]:42} {r[1]:4d} " + ' '.join(f"{v:7.3f}" for v in r[2:7]) + f" {r[7]:5.2f} {r[8]:8.1f}")
