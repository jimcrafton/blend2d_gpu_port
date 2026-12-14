import glob, os, statistics as st, sys
folder = sys.argv[1]
groups = {}
for p in glob.glob(os.path.join(folder, '*.csv')):
    base = p[:-4]
    app, step, backend, rnd = os.path.basename(base).split('-')
    start = int(open(p + '.start').read())
    lines = open(p).read().splitlines()
    h = lines[0].split(',')
    d = [dict(zip(h, l.split(','))) for l in lines[max(1, start):]]
    d = [r for r in d if r['root'] == 'rootview']
    med = lambda k: st.median(float(r[k]) for r in d)
    clk = [int(x) for x in open(base + '.clk').read().split() if x.strip().isdigit()]
    # The scroll is the last part of the log: 150 steps (16.4 or ~30 ms each), then 0.8 s of tail.
    scroll = int(150 * (16.4 if step == 'step10' else 30.0) / 100)
    window = clk[-(scroll + 8):-8] if len(clk) > scroll + 8 else clk
    groups.setdefault((app, step, backend), []).append(
        (len(d), med('paint_ms') + med('present_ms'), med('gpu_wait_ms'), med('total_ms'), st.median(window)))
print(f"{'app':9} {'pace':9} {'backend':7} {'n':>7} {'UI thread':>12} {'GPU wait':>12} {'total':>12} {'clock MHz':>11}")
for key in sorted(groups):
    v = groups[key]
    rng = lambda i, fmt: '-'.join(fmt % x for x in sorted({round(t[i], 2) for t in v}))
    pace = '~60 fps' if key[1] == 'step10' else '~33 fps'
    print(f"{key[0]:9} {pace:9} {key[2]:7} {rng(0, '%d'):>7} {rng(1, '%.2f'):>12} {rng(2, '%.2f'):>12} {rng(3, '%.2f'):>12} {rng(4, '%.0f'):>11}")
