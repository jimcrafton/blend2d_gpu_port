import csv, glob, os, statistics as st, sys
folder = sys.argv[1]
rows = {}
for p in glob.glob(os.path.join(folder, '*.csv')):
    base = p[:-4]
    name = os.path.basename(base)
    w, rest = name.rsplit('-iv', 1)
    iv, rnd = rest.split('-r')
    r = next(csv.DictReader(open(p)))
    clk = [int(x) for x in open(base + '.clk').read().split() if x.strip().isdigit()]
    wall = float(open(base + '.wall').read())
    cpu = float(r['cpu_ms'])
    period = (wall - 220 * cpu) / 440.0   # two GPU passes of 220 frames
    rows.setdefault((w, int(iv)), []).append((float(r['gpu_frame_ms']), float(r['gpu_batch_ms']), st.median(clk) if clk else 0,
                                              max(clk) if clk else 0, period))
print(f"{'workload':14} {'interval':>8} {'period':>7} {'fps':>6} {'frame':>12} {'GPU time':>12} {'clock med':>10} {'clock max':>10}")
for (w, iv) in sorted(rows, key=lambda k: (k[0], -k[1])):
    v = rows[(w, iv)]
    rng = lambda i, fmt: '-'.join(fmt % x for x in sorted({round(t[i], 3) for t in v}))
    per = st.mean(t[4] for t in v)
    print(f"{w:14} {iv:8d} {per:7.1f} {1000/per:6.0f} {rng(0, '%.3f'):>12} {rng(1, '%.3f'):>12} {rng(2, '%.0f'):>10} {rng(3, '%.0f'):>10}")
