"""Task 6.18: summarizes task-6.18-matrix.ps1's output. Usage: python task-6.18-analyze.py <out dir>

For each workload and pace, the median over rounds of each run's medians: the CPU raster frame (bl_bench_d3d12), the
frames (wall time) of the D3D12 context, Direct2D with DrawText per label (D2D) and with cached text layouts (D2Dc),
their host part (rec) and wait, GPU time from timestamps, and the median SM clock over all runs (nvidia-smi, MHz)."""
import csv, glob, os, statistics, sys

out = sys.argv[1]
WORKLOADS = ['rects-aligned', 'text-labels', 'icons-32', 'ui-frame', 'ui-frame-cleared', 'ui-dirty-row', 'large-paths']
RUNS = ['d3d12', 'd2d', 'd2dc']


def runs(r, w, iv):
    rows, clocks = [], []
    for path in sorted(glob.glob(os.path.join(out, f'{r}-{w}-iv{iv}-r*.csv'))):
        with open(path, newline='') as f:
            rows += list(csv.DictReader(f))
        clk = path[:-4] + '.clk'
        if os.path.exists(clk):
            with open(clk) as f:
                clocks += [int(x) for x in f.read().split() if x.strip().isdigit()]
    return rows, clocks


def med(rows, key):
    vals = [float(x[key]) for x in rows if x.get(key) not in (None, '')]
    return statistics.median(vals) if vals else float('nan')


print(f'{"workload":17} {"pace":>5} | {"CPU":>6} | {"D3D12":>6} {"D2D":>6} {"D2Dc":>6} | {"rec12":>6} {"recD2c":>6} | '
      f'{"wait12":>6} {"waitD2c":>7} | {"GPU12":>6} {"GPUD2c":>6} | {"MHz":>5} | rounds')
for iv in (0, 1):
    for w in WORKLOADS:
        data = {r: runs(r, w, iv) for r in RUNS}
        if any(not data[r][0] for r in RUNS):
            continue
        a, b, c = (data[r][0] for r in RUNS)
        clocks = [x for r in RUNS for x in data[r][1]]
        print(f'{w:17} {"b2b" if iv == 0 else "16ms":>5} | {med(a, "cpu_ms"):6.3f} | '
              f'{med(a, "gpu_frame_ms"):6.3f} {med(b, "gpu_frame_ms"):6.3f} {med(c, "gpu_frame_ms"):6.3f} | '
              f'{med(a, "gpu_rec_ms"):6.3f} {med(c, "gpu_rec_ms"):6.3f} | {med(a, "gpu_wait_ms"):6.3f} {med(c, "gpu_wait_ms"):7.3f} | '
              f'{med(a, "gpu_batch_ms"):6.3f} {med(c, "gpu_batch_ms"):6.3f} | '
              f'{statistics.median(clocks) if clocks else 0:5.0f} | {len(a)}/{len(b)}/{len(c)}')
    print()
print('Frame = wall time. D2D = DrawText per label, D2Dc = cached text layouts (same as D2D without text).')
print('rec = host part (D3D12: draw calls; D2D: BeginDraw..EndDraw); wait = submit + wait for the GPU;')
print('GPU = timestamps (D3D12: batch; D2D: around the frame).')
