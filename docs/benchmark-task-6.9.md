# Task 6.9 benchmark: D3D12 context vs CPU raster context

Status: baseline measured 2026-12-09, **before** any 6.9 optimisation. This file records the method, the numbers and
the conclusions, so the 6.9 work can be judged against them. The raw results are in `docs/bench/*.csv`.

## 1. Summary

* **The GPU loses on every UI-style workload, by 4x to 100x, and wins about 3x on large paths.** For example, 1000
  small rects take 0.05-0.2 ms on the CPU and 21-23 ms on the GPU. A newui-like window frame takes 1.4 ms on the
  CPU and 7.7 ms on the GPU.
* **The cost is per draw, on both sides.**
  * **GPU side:** each draw costs 13-21 µs of GPU time (at 320x200 and 1280x800), even for a 24x16 rect.
  * **Host side:** recording each draw costs another 6-9 µs (simple shapes) up to 30-40 µs (strokes, long text runs).
  * For comparison, the CPU context draws a small shape in 0.05-4 µs.
* **Cause of the GPU-side cost:** every draw runs about ten compute dispatches, each followed by a UAV barrier.
  * Four of these dispatches cover the whole target, not the draw: the bin clear, the backdrop clear, the backdrop
    scan, and the raster grid.
  * Their per-tile scratch arrays are also sized for the whole target.
  * So the cost per draw grows with the target: 13 µs at 320x200, 21 µs at 1280x800, 56 µs at 2560x1600, for the
    same rects.
  * At 2560x1600 the scratch needed (250 KB per draw) is larger than the ring can supply per frame, so recording
    waits for the GPU.
* **Image uploads are not the problem.** A 32x32 icon blit costs the same as a rect, and 3.8 MB of panel images per
  frame do not show up as a cost.
* **Recommendation (section 6):**
  1. First, size every pass and every per-tile array to the draw's clipped bounding box. This is small, low risk,
     and measurable here.
  2. Then propose merging the draws of a batch into shared passes, which is the only way to remove the ~13 µs floor.
     Without that, UI frames stay several times slower than the CPU.

## 2. Setup and method

**Machine and build**

| | |
| :-- | :-- |
| Machine | AMD Ryzen 9 7900X, 64 GB, NVIDIA GeForce RTX 4070 Ti SUPER (driver 32.0.15.6636). The backend picks the high-performance adapter. Windows 11 Pro 10.0.26100. |
| Build | MSVC (VS 2026) Release, `BL_BUILD_OPT_GPU_D3D12=ON`, `BLEND2D_TEST=ON`, shared library. |

**Program and how to run it**

* **Program:** `bl_bench_d3d12` (`blend2d-testing/bench/bl_bench_d3d12.cpp`). It is a CMake target and is built only
  when both the D3D12 option and the tests are enabled.
* **Command line:**
  * `bl_bench_d3d12 --frames=60 --warmup=10 --csv=<file>` gives the main results.
  * `--workload=<name>` runs one workload.
  * `--size=WxH` changes the target size.
  * `--tolerance=0.01` sets the flatten tolerance on both contexts.
  * `--save=<dir>` writes the compared frames as PNG.

**What is timed** (median of 60 frames after 10 warm-up frames, wall time from `std::chrono::steady_clock`)

| Column | Meaning |
| :-- | :-- |
| CPU | `begin()` + draws + `end()` of a raster context (single-threaded, JIT) on a persistent image. A new context every frame, like newui's per-paint context. |
| GPU rec | The draw calls of a D3D12 context on a persistent `BLD3D12Surface`: path preparation, stroking and shaping on the host, uploads into the transient ring, command recording, plus any wait for ring space. |
| GPU wait | `flush(BL_CONTEXT_FLUSH_SYNC)` after the draws: submits the last batch and waits for the GPU. |
| GPU frame | `begin()` + rec + wait + `end()`. **No read-back:** the pixels stay on the GPU, as with a swap chain. |
| GPU ts, flatten, bin, raster | GPU time per frame from timestamp queries, taken in a **second, separate run** with profiling enabled (see section 3). The run is separate because the timestamps cost a little: profiled frames are 1-3% slower. |
| diff | Maximum channel difference between one GPU frame (rendered into an image) and the CPU frame. It checks that each workload really draws the same thing. |

**Variance**

* Three full runs agree within about 5% for every GPU figure (`task-6.9-baseline-run1..3.csv`).
* CPU figures below 0.3 ms vary more, by up to 4x between runs (for example rects-aligned 0.05-0.21 ms), because
  they are dominated by context creation. They are still at least 20x below the GPU figures, so the conclusions
  don't depend on them.

**Flatten tolerance**

* The workloads use the default tolerance (0.2), like newui does. At 0.2 the `diff` column shows 10-35 on curved
  workloads. That is not a rendering error: the GPU's flattener differs from the CPU's.
* Check against an exact reference (CPU at tolerance 0.001), for 11px text at tolerance 0.2:
  * CPU: max 16, mean 5.9.
  * GPU: max 42, mean 5.2.
* For a 12px glyph-like path at 0.2:
  * CPU: max 40, mean 8.7.
  * GPU: max 27, mean 13.5.
* So both are within their tolerance, with different errors.
* With `--tolerance=0.01` every workload is within 4, the same as the tests.
* The GPU's subdivision is coarser on small, strongly curved shapes. Matching the CPU's flattener would make
  default-tolerance output closer. That is a separate item and not part of this benchmark.

## 3. Instrumentation (debug interface, off by default)

* **Header:** `blend2d/d3d12/d3d12profile_p.h`. It is not installed and not part of the public API.
* **Functions:** `bl_d3d12_surface_set_profiling(surface, enabled)` and
  `bl_d3d12_surface_get_profile(surface, &out, reset)`. Both are only allowed while no context uses the surface.
  They are exported so that a program linked against the DLL can use them.
* **Timestamps** (`ID3D12QueryHeap` of type TIMESTAMP, created on first enable):
  * four per draw: before flatten, after flatten, after binning, after raster;
  * two per batch: start and end.
  * They are resolved into a READBACK buffer when the batch is submitted, and added up when the batch is retired.
    The draw counters are retired at the same point.
* **What a pass interval contains:** a timestamp is written when the commands before it have finished, so a pass
  interval includes the barrier that ends the pass and any idle time.
* **What "batch" contains beyond the three passes:** uploads, the overflow-check copies, and gaps between draws.
* **Counters:** batches, out-of-memory submits, draws, uploads, upload and scratch ring bytes, and segment and
  bin-entry reservations against what was actually used.
* **Cost when off:** one flag test per timestamp point.
* **Unit test:** `d3d12_surface`, "Profiling" case. It checks:
  * 300 draws give 3 batches;
  * the counters;
  * the sum of the pass times is at most the batch time;
  * the pixels are identical with and without profiling;
  * the error cases.

## 4. Results

Run 1, 1280x800 unless noted. Times are ms per frame. "µs/draw" = GPU frame / draw calls.

| Workload | Draws | CPU | GPU rec | GPU wait | GPU frame | GPU ts | flatten | bin | raster | Batches | Upload KB | GPU vs CPU |
| :-- | --: | --: | --: | --: | --: | --: | --: | --: | --: | --: | --: | :-- |
| rects-aligned: 1000 24x16 rects | 1001 | 0.21 | 7.98 | 13.84 | 21.83 | 20.43 | 2.65 | 8.11 | 9.51 | 4 | 500 | 100x slower |
| rects-fractional: 1000 rects, alpha | 1001 | 0.21 | 7.78 | 13.41 | 21.18 | 19.99 | 2.76 | 7.70 | 9.36 | 4 | 500 | 100x slower |
| circles-small: 1000 r=6 | 1001 | 1.00 | 8.07 | 13.92 | 21.89 | 20.68 | 2.92 | 7.95 | 9.65 | 4 | 1000 | 22x slower |
| glyph-paths: 2000 12px paths | 2001 | 1.62 | 28.88 | 13.92 | 42.73 | 43.94 | 7.05 | 16.76 | 19.77 | 8 | 2500 | 26x slower |
| buttons: 400 x (fill + 1px stroke) | 801 | 1.42 | 7.33 | 11.89 | 19.22 | 17.85 | 2.73 | 6.95 | 8.05 | 4 | 1601 | 14x slower |
| gradient-buttons: 400 | 401 | 0.95 | 2.27 | 8.25 | 10.57 | 8.90 | 1.28 | 3.48 | 4.07 | 2 | 800 | 11x slower |
| text-labels: 400 labels 11px | 401 | 3.21 | 3.57 | 9.42 | 13.00 | 10.67 | 1.32 | 3.35 | 5.91 | 2 | 6930 | 4x slower |
| text-paragraph: 50 lines 11px | 51 | 3.86 | 2.05 | 1.80 | 3.94 | 1.68 | 0.35 | 0.55 | 0.78 | 1 | 8511 | equal |
| icons-32: 400 blits 32x32 | 401 | 0.20 | 2.33 | 8.28 | 10.71 | 9.02 | 1.37 | 3.54 | 4.02 | 2 | 1800 | 54x slower |
| icons-scaled: 400 blits 32 -> 24, bilinear | 401 | 1.48 | 2.35 | 8.28 | 10.61 | 9.08 | 1.23 | 3.52 | 4.27 | 2 | 1800 | 7x slower |
| panels-256: 15 blits 256x256 | 16 | 0.43 | 0.21 | 0.80 | 1.01 | 0.73 | 0.05 | 0.32 | 0.36 | 1 | 3856 | 2.3x slower |
| ui-frame: newui-like window | 233 | 1.43 | 1.76 | 5.86 | 7.66 | 5.95 | 0.89 | 2.29 | 2.69 | 1 | 2560 | 5x slower |
| ui-dirty-row: same frame, clipped to one list row | 233 | 0.10 | 0.80 | 2.20 | 3.14 | 2.09 | 0.32 | 0.99 | 0.76 | 1 | 744 | 32x slower |
| large-paths: 20 full-screen 128-curve paths (1920x1080) | 21 | 3.62 | 0.13 | 0.99 | 1.13 | 0.96 | 0.10 | 0.43 | 0.42 | 1 | 146 | **3.2x faster** |
| large-strokes: same paths, 3px stroke (1920x1080) | 21 | 5.53 | 0.66 | 1.05 | 1.73 | 1.01 | 0.11 | 0.43 | 0.46 | 1 | 1680 | **3.2x faster** |

The window frame (`ui-frame`) is modelled on newui's views:
* a gradient toolbar with 16 icons and labels;
* a 24-item tree;
* a 30-row list with 4 text columns, each row in its own `clip_to_rect`;
* two gradient buttons with borders;
* a status bar.

## 5. Analysis

### 5.1 The GPU's own per-draw cost

**Per-pass cost per draw.** In the small-shape workloads, each draw costs:

| Pass | GPU time per draw |
| :-- | --: |
| flatten | 2.6-3.5 µs |
| bin | 8-8.5 µs |
| raster | 9.5-10 µs |
| total | 20-22 µs |

These costs are almost independent of what is drawn: rect, circle, icon or gradient.

**Dispatches per draw.** `bl_d3d12_flatten_path`, `bl_d3d12_bin_segments` and `bl_d3d12_raster_tiles` issue:

```
flatten : clear (1 group)         | flatten (segments)
binning : clear (all tiles)       | count (segments) | scan (1 group) | fill (segments)
raster  : clear (all tiles)       | delta (segments) | scan (all tile rows) | raster (all tiles: tiles_x x tiles_y groups)
```

A UAV barrier follows nearly every dispatch, so the GPU drains between them. That gives about ten serialized
dispatch-and-barrier steps per draw. Four of them scale with the target, not with the draw.

**Effect of target size.** The same 1000 rects, with only the target size changed (`task-6.9-baseline-target-size.csv`):

| Target | GPU µs/draw | flatten | bin | raster | Scratch KB/draw | GPU rec µs/draw |
| :-- | --: | --: | --: | --: | --: | --: |
| 320x200 | 13.2 | 3.1 | 5.2 | 4.8 | 6 | 6.0 |
| 640x400 | 14.5 | 3.2 | 5.4 | 5.8 | 17 | 6.3 |
| 1280x800 | 21.5 | 2.8 | 8.4 | 10.2 | 64 | 8.3 |
| 2560x1600 | 56.4 | 3.0 | 29.4 | 23.9 | 251 | 31.7 |

* **Fixed floor:** about 13 µs per draw for ten tiny dispatches with barriers. Removing it needs fewer passes per
  draw.
* **Area-dependent part:** about 8 µs at 1280x800 and 43 µs at 2560x1600, in the bin and raster clears, the scan
  and the raster grid. Sizing these to the draw's tile box removes it.
* **Scratch memory:**
  * Per-tile cursors and backdrops are allocated for every tile of the target: 64 KB per draw at 1280x800.
  * At 2560x1600 a frame needs about 250 MB from a 128 MB scratch ring, so `alloc_scratch` waits for older batches.
  * That wait is why recording jumps to 31.7 µs per draw there.

**Effect of clipping.** `ui-dirty-row` paints the same 233 draws inside a 1059x23 clip, as newui's dirty-rect paint
does.
* Raster drops from 2.69 to 0.76 ms, because tiles outside the clip exit early.
* Flatten and bin barely change.
* Overall the GPU still takes 2.1 ms where the CPU takes 0.1 ms, because the CPU skips almost all of the work.

### 5.2 Host (recording) cost per draw

GPU rec time per draw call:

| Draw | µs per draw | Note |
| :-- | --: | :-- |
| rect, circle, round-rect fill, icon blit, gradient fill | 5.7-8.1 | Path conversion, segment bounds, several transient allocations and the root-parameter and dispatch calls of about ten passes. |
| 12px glyph-like path | 14.4 | |
| 11px text label (12 glyphs) | 8.9 | Shaping plus glyph outlines. |
| 11px paragraph line (about 130 glyphs) | 40 | |
| stroke of a full-screen 128-curve path | 31 | The CPU stroker (`bl_path_add_stroked_path`) dominates. |

For comparison, the CPU context draws a whole small shape in 0.2-1.6 µs. So even with free GPU time, host
recording alone would make the GPU 5-40x slower on small shapes.

### 5.3 Uploads and memory

**Image blits cost the same as rects.**
* 400 blits of a 32x32 icon cost 5.8 µs per draw to record and about 22 µs per draw on the GPU, the same as a rect.
* 15 blits of a 256x256 image upload 3.8 MB per frame, and the frame still takes 1.0 ms in total.
* The per-draw image copy decided in 6.8 is therefore not a bottleneck yet. An image cache would save little
  until the per-draw cost is fixed.

**Text uploads are large.** Text sends 7-8.5 MB per frame through the upload ring: the outlines of every glyph,
every frame. This is cheap compared with the dispatches, but it is the place where a glyph cache would help later.

**Reservations.** The segment and bin-entry reservations from Task 6.7 hold. There were no out-of-memory submits in
any workload. Batches fill at 256 draws.

### 5.4 Where the GPU wins

* **Large paths:** 3.2x faster at 1920x1080. 20 full-screen paths with 128 curves each, alpha blended: 1.1 ms
  against 3.6 ms on the CPU.
* **The same paths stroked:** 3.2x faster (1.7 against 5.5 ms), even though the stroke is computed on the host.
* **The 50-line text paragraph:** the two sides are about equal.

This matches the Task 5.0 finding: the GPU wins when there are few draws that each cover a lot of pixels.

### 5.5 Overlap

* GPU frame ≈ rec + wait, and wait < GPU ts. The GPU runs earlier batches while the host records later ones, but
  only up to three batches ahead.
* For large paths the host is idle most of the frame: 0.13 ms rec against 1.0 ms wait.

## 6. Conclusions and proposed order for 6.9

1. **6.9a - size the per-draw work to the draw.**
   * **Change:**
     * Compute the draw's clipped tile box on the host (the path bbox is already known since 6.7).
     * Run the clears, the backdrop scan and the raster grid over that box only.
     * Allocate the per-tile cursor and backdrop arrays for that box.
   * **Expected:**
     * GPU per draw: 21.5 to about 13 µs at 1280x800, and 56 to about 13 µs at 2560x1600.
     * Scratch per small draw: 64 KB to under 1 KB.
     * No more ring waits during recording.
     * The dirty-rect case gains the most.
   * **Risk and effort:** low risk, moderate effort. Every shader keeps its algorithm, only offsets and sizes
     change, and the existing tests cover correctness.
   * **Limit:** it cannot make UI frames competitive on its own. 1000 rects would still take about 13 ms of GPU
     time against 0.2 ms on the CPU.
2. **6.9b - fewer dispatches per draw (design proposal first).**
   * **Idea:** flatten and bin all draws of a batch in shared passes, and raster each tile once with the draws'
     coverage composited in draw order (a per-tile command list, as in Vello).
   * **Gain:** removes the 13 µs floor, which is about ten barrier round trips per draw, and is the only change
     here that can bring UI frames near the CPU.
   * **Cost:** this is a large change. It needs draw ids in segments and bins, ordered compositing per tile, and
     per-draw style data in one buffer. It must be designed and agreed before any code.
3. **6.9c - host recording cost.**
   * **Target:** recording is 6-9 µs per simple draw.
   * **Options:**
     * fewer command-list calls (root constants instead of a constant buffer per pass);
     * a rect and round-rect path that skips the general path code;
     * doing everything for a batch with one transient allocation.
   * **Expected:** about 2x. This matters only after 6.9a and 6.9b.
4. **Later:** a glyph outline cache (text uploads 7-8.5 MB per frame) and an image cache. After 6.9a-c, the
   flattener difference from section 2 could also be addressed.

Re-run `bl_bench_d3d12 --frames=60 --warmup=10 --csv=...` after each step and add the results to this file.

## 7. After 6.9a: passes sized to the draw's tile box (2026-12-09)

**Change**
* Each draw gets a tile box: the tiles of its path's bounding box plus a margin of one tile, intersected with the
  clip's tiles (`draw_tile_box()` in `d3d12context.cpp`).
* The binning and raster passes run over that box only. This covers:
  * the bin clear and the backdrop clear;
  * the backdrop scan;
  * the raster grid;
  * the per-tile counts, offsets, cursors and backdrop arrays.
* The shaders get the box origin as two more root constants (`g_tile_x0`, `g_tile_y0`). Segment and pixel
  coordinates stay absolute, so every float operation is the same as before. Only tile indexes are offset.
* Parts of a path left of the box are binned into the box's first column, and their crossings go into its backdrop.
  This is exactly how the whole-target grid treats parts left of the target.
* A draw whose box is empty is no longer recorded at all, because nothing of it is inside the clip.

**Correctness**
* GPU frames of `glyph-paths`, `text-labels` and `large-strokes` are byte-identical to the frames before the change.
* The `bl_test_context_d3d12` reports of all 8 stroke commands × 4 seeds are identical to before.
* New tests:
  * `d3d12_context` "Tile boxes": 9 scenes with clips cutting paths on every side, paths partly outside the target
    or entirely outside the clip, huge coordinates, even-odd with nested contours, and 300 small draws;
  * `d3d12_binning`: invalid and valid boxes.
* Mutation check: with the box-specific backdrop clamp removed from `raster_delta`, the existing "clip" scene fails
  (9364 pixels wrong). The tests therefore exercise the winding carried in from the left of a box.
* All suites pass.

**Results** (three runs, medians; data in `docs/bench/task-6.9a-run1..3.csv`)

| Workload | GPU frame before (ms) | after (ms) | Speed-up | GPU ts before | after | Scratch KB/frame before | after |
| :-- | --: | --: | --: | --: | --: | --: | --: |
| rects-aligned | 22.86 | 15.99 | 1.43x | 21.47 | 14.76 | 64323 | 2319 |
| rects-fractional | 22.18 | 15.81 | 1.40x | 21.04 | 14.55 | 64323 | 2319 |
| circles-small | 23.02 | 16.51 | 1.39x | 21.70 | 15.28 | 66172 | 3789 |
| glyph-paths | 44.64 | 33.33 | 1.34x | 43.77 | 32.28 | 135403 | 9904 |
| buttons | 19.22 | 13.98 | 1.37x | 17.85 | 12.67 | 56212 | 5928 |
| gradient-buttons | 10.54 | 7.89 | 1.34x | 8.90 | 6.36 | 26751 | 1768 |
| text-labels | 13.04 | 10.52 | 1.24x | 10.73 | 8.21 | 51607 | 23785 |
| text-paragraph | 3.94 | 3.45 | 1.14x | 1.70 | 1.38 | 114966 | 108617 |
| icons-32 | 10.70 | 8.04 | 1.33x | 9.02 | 6.48 | 25870 | 969 |
| icons-scaled | 10.65 | 8.30 | 1.28x | 9.08 | 6.70 | 25844 | 969 |
| panels-256 | 1.01 | 0.94 | 1.07x | 0.74 | 0.66 | 1052 | 193 |
| ui-frame | 7.73 | 6.44 | 1.20x | 5.79 | 4.54 | 24606 | 8673 |
| **ui-dirty-row** | 3.14 | **0.53** | **5.9x** | 2.09 | 0.17 | 9121 | 252 |
| large-paths (1920x1080) | 1.13 | 0.84 | 1.34x | 0.95 | 0.64 | 17772 | 15597 |
| large-strokes (1920x1080) | 1.74 | 1.45 | 1.20x | 1.01 | 0.71 | 57649 | 54613 |

**GPU time per executed draw vs. target size** (1000 rects; `task-6.9a-target-size.csv`)

The per-draw cost no longer depends on the target. On small targets most of the rects fall outside the target and
are now skipped, so this table divides by the draws actually executed:

| Target | Draws executed | GPU µs/draw before | after (flatten / bin / raster) | Scratch KB/draw before | after |
| :-- | --: | --: | :-- | --: | --: |
| 320x200 | 78 (was 1001) | 13.2 | 14.6 (2.7 / 6.1 / 5.6) | 6.1 | 2.3 |
| 640x400 | 274 (was 1001) | 14.5 | 14.8 (2.8 / 6.1 / 5.7) | 17.2 | 2.3 |
| 1280x800 | 1001 | 21.5 | 14.8 (2.7 / 6.1 / 5.8) | 64.3 | 2.3 |
| 2560x1600 | 1001 | 56.4 | 14.8 (2.6 / 6.1 / 5.8) | 251.3 | 2.5 |

Recording per draw at 2560x1600 fell from 31.7 to 6.5 µs. The scratch ring no longer fills, so recording never
waits for the GPU.

**Reading**
* The prediction in section 6 held: the part of the cost that grew with the target is gone, and what remains is a
  floor of about 15 µs of GPU time per draw. That floor is the ~10 dependent dispatches and barriers per draw.
* The dirty-rect repaint, which is newui's normal case, gains the most. 224 of its 233 draws are now skipped because
  they are outside the clip, and the other 9 cover only a few tiles. It still takes 0.53 ms against 0.10 ms on the
  CPU, about 0.3 ms of which is the fixed cost of a synchronous frame.
* UI frames are still several times slower than on the CPU:
  * window frame: 6.4 against 1.2 ms;
  * 1000 rects: 16 against 0.1-0.2 ms.
* As expected, only 6.9b (fewer dispatches per draw) can change that. Large paths now win 3.7-4.0x.
