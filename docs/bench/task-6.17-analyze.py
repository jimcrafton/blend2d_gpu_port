import glob, os, statistics as st, sys
# Task 6.17 A/B: <app>-<W>x<H>-step<N>-<backend>-<build>-r<round>.csv (+ .start, .clk), from task-6.17-matrix.ps1.
# Usage: python task-6.17-analyze.py <folder>
folder = sys.argv[1]
groups = {}
for p in glob.glob(os.path.join(folder, '*.csv')):
    base = p[:-4]
    app, size, step, backend, build, rnd = os.path.basename(base).split('-')
    start = int(open(p + '.start').read())
    lines = open(p).read().splitlines()
    h = lines[0].split(',')
    d = [dict(zip(h, l.split(','))) for l in lines[max(1, start):]]
    d = [r for r in d if r['root'] == 'rootview']
    if not d:
        continue
    med = lambda k: st.median(float(r[k]) for r in d if r.get(k, '') != '')
    gpu = backend == 'd3d12'
    clk = [int(x) for x in open(base + '.clk').read().split() if x.strip().isdigit()] if os.path.exists(base + '.clk') else []
    scroll = int(150 * (16.4 if step == 'step10' else 30.0) / 100)
    window = clk[-(scroll + 8):-8] if len(clk) > scroll + 8 else clk
    row = dict(n=len(d), ui=med('paint_ms') + med('present_ms'), wait=med('gpu_wait_ms'), total=med('total_ms'),
               clock=st.median(window) if window else 0.0,
               gpu=med('gpu_batch_ms') if gpu else 0.0, batches=med('batches') if gpu else 0.0,
               groups=med('groups') if gpu else 0.0, fine=med('fine_tiles') if gpu else 0.0)
    groups.setdefault((app, size, step, backend, build), []).append(row)

def mean(rows, k):
    return sum(r[k] for r in rows) / len(rows)

builds = sorted({k[4] for k in groups})
print(f"{'app':9} {'size':9} {'pace':7} {'backend':7} {'build':7} {'n':>5} {'UI ms':>7} {'wait':>6} {'total':>7} {'GPU ms':>7} {'batch':>5} {'grp':>4} {'fine':>6} {'MHz':>5}  rounds(total)")
for key in sorted(groups, key=lambda k: (k[0], k[1], k[2], k[3], builds.index(k[4]))):
    v = groups[key]
    pace = '~60fps' if key[2] == 'step10' else '~33fps'
    totals = ' '.join('%.2f' % r['total'] for r in v)
    print(f"{key[0]:9} {key[1]:9} {pace:7} {key[3]:7} {key[4]:7} {int(mean(v, 'n')):5} {mean(v, 'ui'):7.2f} {mean(v, 'wait'):6.2f} {mean(v, 'total'):7.2f} "
          f"{mean(v, 'gpu'):7.3f} {mean(v, 'batches'):5.1f} {mean(v, 'groups'):4.1f} {mean(v, 'fine'):6.0f} {mean(v, 'clock'):5.0f}  {totals}")

# Relative change of each build against the first one (means over rounds); GPU cycles = GPU ms x median clock.
if len(builds) > 1:
    print()
    ref = builds[0]
    for key in sorted(groups):
        if key[4] == ref:
            continue
        rk = key[:4] + (ref,)
        if rk not in groups:
            continue
        a, b = groups[rk], groups[key]
        def pct(k):
            x, y = mean(a, k), mean(b, k)
            return (y - x) / x * 100.0 if x else 0.0
        pace = '~60fps' if key[2] == 'step10' else '~33fps'
        cyc = lambda rows: sum(r['gpu'] * r['clock'] for r in rows) / len(rows)
        extra = (f" GPU {pct('gpu'):+6.1f}%  GPU cycles {(cyc(b) - cyc(a)) / cyc(a) * 100.0 if cyc(a) else 0.0:+6.1f}%"
                 if key[3] == 'd3d12' else '')
        print(f"{key[0]:9} {key[1]:9} {pace:7} {key[3]:7} {key[4]} vs {ref}: total {pct('total'):+6.1f}%  UI {pct('ui'):+6.1f}%{extra}")
