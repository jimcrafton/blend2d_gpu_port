# Task 6.9 benchmark: D3D12 context vs CPU raster context

Status: baseline measured 2026-12-09, **before** any 6.9 optimisation. This file records the method, the numbers and
the conclusions, so the 6.9 work can be judged against them. The raw results are in `docs/bench/*.csv`. Sections 1-6
describe that baseline; section 7 is the result of 6.9a and **section 8 the result of 6.9b (merged draws, 2026-12-12):
the GPU is now faster than the CPU on 10 of 15 workloads, including the newui-like window frame.**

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

## 8. After 6.9b: merged draws (2026-12-12)

**Change**
* **6.9b-1** (design in `docs/design-proposal-task-6.9b.md`): the draws of a batch (up to 256) run in one group of
  7 dependent steps instead of ~10 dispatches each. Steps: clear, flatten, counts + backdrop deltas, two-level tile
  scan + backdrop scan, scan top, bin fill, fine. The fine pass runs one 16x16 group per screen tile of the
  group's union box. It composites the draws in order with the pixel in a register. Recording a draw no longer touches
  the command list.
* **6.9b-2:** the fine pass first finds the draws that touch its tile in parallel. Each thread tests one draw and
  sets one bit in a 256-bit group-shared mask. The group then walks the set bits from the lowest, which is draw
  order. Before, every thread stepped through all 256 draws for every tile (see "Fine pass" below).

**Correctness**
* All 15 GPU frames of the bench are byte-identical to the frames saved before 6.9b-1 (per-draw passes). That holds
  for 6.9b-1 and 6.9b-2, and for the 512 and 1024 batch-size builds.
* `d3d12_surface` "Merged draws": 11 scenes compared with the per-draw path at tolerance 0, with checks of the path
  taken. All are identical except one heavy scene, which differs by 1 level on a few pixels, as much as the per-draw
  path differs from itself between runs (atomic order of the bin entries).
* Mutation checks:
  * 6.9b-1: reversed draw order in `fine`, and an off-by-one draw tile;
  * 6.9b-2: bits walked from the highest (wrong order), and only the first 32 bits walked.

  All four fail the suite.
* All suites pass.

**Results** (three runs each, medians; `docs/bench/task-6.9b-1-run2..4.csv`, `task-6.9b-2-run1..3.csv`; frame ms)

| Workload | 6.9a | 6.9b-1 | **6.9b-2** | CPU | 6.9b-2 vs CPU | GPU time 6.9b-2 | Recording 6.9b-2 |
| :-- | --: | --: | --: | --: | --: | --: | --: |
| rects-aligned | 15.99 | 0.87 | **0.34** | 0.05 | 0.15x | 0.20 | 0.22 |
| rects-fractional | 15.81 | 0.83 | **0.33** | 0.15 | 0.45x | 0.19 | 0.22 |
| circles-small | 16.51 | 1.37 | **0.39** | 0.73 | **1.9x** | 0.24 | 0.24 |
| glyph-paths | 33.33 | 1.09 | **0.63** | 1.56 | **2.5x** | 0.36 | 0.52 |
| buttons | 13.98 | 1.02 | **0.80** | 1.22 | **1.5x** | 0.26 | 0.67 |
| gradient-buttons | 7.89 | 0.69 | **0.40** | 0.61 | **1.5x** | 0.17 | 0.24 |
| text-labels | 10.52 | 1.75 | **1.69** | 3.13 | **1.8x** | 0.35 | 1.50 |
| text-paragraph | 3.45 | 2.11 | **2.10** | 3.80 | **1.8x** | 0.44 | 1.84 |
| icons-32 | 8.04 | 0.77 | **0.47** | 0.09 | 0.19x | 0.18 | 0.34 |
| icons-scaled | 8.30 | 0.77 | **0.47** | 1.22 | **2.6x** | 0.18 | 0.34 |
| panels-256 | 0.94 | 0.47 | **0.47** | 0.17 | 0.37x | 0.25 | 0.13 |
| **ui-frame** | 6.44 | 1.10 | **0.87** | 1.26 | **1.5x** | 0.20 | 0.58 |
| ui-dirty-row | 0.53 | 0.36 | **0.36** | 0.10 | 0.27x | 0.04 | 0.24 |
| large-paths (1920x1080) | 0.84 | 0.39 | **0.37** | 3.03 | **8.2x** | 0.26 | 0.03 |
| large-strokes (1920x1080) | 1.45 | 0.98 | **0.97** | 4.96 | **5.1x** | 0.33 | 0.57 |

"vs CPU" is the CPU time divided by the GPU frame time, so above 1x means the GPU is faster. "GPU time" is the GPU
timestamp sum of the batches. "Recording" is the host time spent in the draw calls. The frame time is recording plus
the wait for the last batch. The spread between runs was 0.3-11% (icons 22%).

**Fine pass** (6.9b-1 code, `task-6.9b-2-fine-experiment.csv`; ms per frame, single runs). There were two timing-only
shader edits, both reverted: A, where the fine pass returns right after its setup, and B, where it only runs the loop
over the draws' tile boxes.

| Workload | A: group launches | B: launches + loop over draws | full fine pass 6.9b-1 | full fine pass 6.9b-2 |
| :-- | --: | --: | --: | --: |
| rects-aligned | 0.019 | 0.601 | 0.599 | **0.075** |
| circles-small | 0.035 | 1.148 | 1.127 | **0.113** |
| glyph-paths | 0.026 | 0.634 | 0.651 | **0.125** |
| buttons | 0.019 | 0.541 | 0.572 | **0.112** |
| text-labels | 0.012 | 0.362 | 0.410 | **0.109** |
| ui-frame | 0.008 | 0.277 | 0.314 | **0.083** |
| large-paths | 0.007 | 0.062 | 0.199 | **0.174** |

* In 6.9b-1, the sequential loop over the 256 draw boxes was 90-97% of the fine pass for small draws. Launching one
  group per tile is cheap: 8-35 µs.
* The parallel hit mask removes that loop and keeps the output byte-identical. The fine pass is now within
  0.06-0.08 ms of the launch-only floor on the small-draw workloads.
* **Coarse pass: not needed.** A separate coarse pass (a per-tile draw list built in its own step, as in Vello) could
  at most save the remaining ~0.05-0.1 ms, and it would add a step and scratch memory.

**Batch size** (three runs each; `task-6.9b-2-batch512-run1..3.csv`, `task-6.9b-2-batch1024-run1..3.csv`; frame ms / GPU ms, with the 6.9b-2 fine pass)

| Workload | 256 (batches) | 512 | 1024 |
| :-- | --: | --: | --: |
| rects-aligned | 0.34 / 0.20 (4) | 0.32 / 0.17 | 0.36 / 0.18 |
| circles-small | 0.39 / 0.24 (4) | 0.35 / 0.19 | 0.40 / 0.18 |
| glyph-paths | 0.63 / 0.36 (8) | 0.53 / 0.29 | 0.57 / 0.31 |
| buttons | 0.80 / 0.26 (4) | 0.77 / 0.22 | 0.91 / 0.22 |
| gradient-buttons | 0.40 / 0.17 (2) | 0.45 / 0.15 | 0.44 / 0.15 |
| text-labels | 1.69 / 0.35 (2) | 1.88 / 0.33 | 1.89 / 0.33 |
| icons-32 | 0.47 / 0.18 (2) | 0.64 / 0.16 | 0.56 / 0.16 |

* Bigger batches cut GPU time by 10-20%, because there are fewer groups with a fixed 7-step cost. But they make most
  frames slower or no faster. With fewer batches, the GPU starts later and the frame waits for it at the end: with 3
  batch slots, a batch already runs on the GPU while the next is recorded.
* The 512 runs were noisy: 23-75% spread on 4 workloads.
* **Decision: keep 256.** The constant is in `d3d12merge_p.h`, `d3d12surface_p.h` and `merged.hlsl`, and the reasoning
  is noted at the constant.

**Reading**
* UI frames are now faster on the GPU than on the CPU:
  * window frame: 0.87 against 1.26 ms (was 7.7 against 1.4 at the baseline);
  * text: 1.8x faster;
  * glyph-sized paths: 2.5x faster;
  * scaled icons: 2.6x faster.
* The GPU still loses on:
  * work the CPU does with blits or fills of aligned rects (rects-aligned, icons-32, panels): 0.05-0.17 ms on the CPU;
  * the dirty-rect repaint: 0.36 against 0.10 ms.
* **The GPU part is now small:** 0.04-0.44 ms of GPU time per frame. What remains is host-side:
  * **Recording:** 0.22-1.84 ms. Text is host bound: glyph outlines are decoded and uploaded every frame (7-8.6 MB
    of uploads per frame).
  * **The synchronous end of a frame:** submit, fence wait, present. This costs ~0.1-0.3 ms even when the GPU work
    is 0.04 ms (ui-dirty-row: recording 0.24, wait 0.12, GPU 0.04).

  That is 6.9c (host recording cost) and, for text, the glyph cache planned after 6.9.
* **Finding for 6.9c: the bin-entry bound is far too generous for long curves.**
  * text-paragraph reserves 26.5M entries and uses 0.15M. Its scratch (129 MB per frame) exhausts the 128 MB ring:
    1.45 extra submit-and-wait cycles per frame. large-strokes has 0.33.
  * The bound comes from `bin_entry_capacity()` in `d3d12context.cpp`.
  * A tighter host bound (per segment, from its length in tiles) would remove these waits. The per-draw path had the
    same bound (6.9a: 109 MB per frame).

**6.9b-3: per-draw passes removed** (three runs, `docs/bench/task-6.9b-3-run1..3.csv`)
* The merged passes are the only path now. A single draw over a group limit closes the open group and gets a group
  of its own; this had taken the per-draw passes before.
* All 15 GPU frames are byte-identical to the frames saved before 6.9b-1.
* Frame and GPU times are unchanged: within 1-5% of 6.9b-2 in medians, with the CPU times of the same runs 1-3%
  higher (machine noise). The spread between runs was higher this time (up to 66% on ui-dirty-row), so single
  workloads can look slower in one run.

## 9. After 6.9c: exact host bounds, empty clips (2026-12-12)

**What changed**
* **Bin entry bound.** `bin_entry_capacity()` in `d3d12context.cpp` now takes the smaller of two bounds:
  * the old one: per segment, `2 * (tiles_x + tiles_y) + 4` tiles of the draw's box;
  * a new one, from the segments' length: `4 * segments + variation / 16`.
    * `variation` is the sum of `|dx| + |dy|` over the control polygons of the draw's records.
    * The bin walk lists a segment in fewer than `|dx| / 16 + |dy| / 16 + 3` tiles. It covers fewer than
      `|dy| / 16 + 2` rows, and the column steps of all its rows add up to fewer than `|dx| / 16 + 1`, because
      adjacent rows share the x where they meet.
    * A curve's flattened segments are no longer than its control polygon (Bezier curves are variation
      diminishing), so the sum over all segments is at most `variation`. The fourth entry per segment covers the
      float error of the evaluated points.
* **One walk over the path.** The bounds of a draw (segments and variation) are summed while its records are
  written to the upload ring (`bl_d3d12_flatten_upload_records()`), so there is no separate bound walk any more.
  * The context first runs a bbox-only loop to cull draws outside the clip, then uploads the records.
  * `BLD3D12MergeDraw` now carries the uploaded records instead of the path, and the group's record limit uses the
    exact record count.
* **Empty clip.** Every draw (fill, stroke, text, blit, clear) returns before its geometry work when the clip box is
  empty, as the raster context does with its no-op flags. Before, a repaint of one list row shaped, outlined and
  flattened the labels of every other row only to find their draws clipped away.

**Results** (three runs each, medians; `docs/bench/task-6.9b-3-run1..3.csv` against `task-6.9c-run1..3.csv`; all
15 GPU frames byte-identical to the frames saved before 6.9b-1)

| Workload | frame ms | record ms | wait ms | batches | entries reserved (used) | scratch MB |
| :-- | --: | --: | --: | --: | --: | --: |
| rects-aligned | 0.35 -> 0.35 | 0.23 -> 0.24 | 0.12 -> 0.11 | 4 -> 4 | 100,020 -> 21,276 (8,130) | 0.8 -> 0.5 |
| rects-fractional | 0.34 -> 0.34 | 0.23 -> 0.23 | 0.11 -> 0.10 | 4 -> 4 | 90,420 -> 21,276 (6,130) | 0.7 -> 0.5 |
| circles-small | 0.39 -> 0.40 | 0.25 -> 0.26 | 0.14 -> 0.13 | 4 -> 4 | 414,568 -> 83,276 (19,042) | 2.3 -> 1.0 |
| glyph-paths | 0.63 -> 0.67 | 0.52 -> 0.57 | 0.10 -> 0.10 | 8 -> 8 | 1,355,120 -> 266,276 (61,162) | 7.2 -> 2.9 |
| buttons | 0.81 -> 0.84 | 0.68 -> 0.72 | 0.12 -> 0.12 | 4 -> 4 | 1,004,840 -> 160,676 (34,530) | 5.1 -> 1.8 |
| gradient-buttons | 0.40 -> 0.42 | 0.24 -> 0.25 | 0.15 -> 0.15 | 2 -> 2 | 226,600 -> 36,676 (10,530) | 1.3 -> 0.6 |
| text-labels | 1.78 -> 1.89 | 1.56 -> 1.69 | 0.20 -> 0.20 | 2 -> 2 | 5,118,736 -> 747,385 (121,427) | 25.6 -> 6.6 |
| text-paragraph | 2.18 -> 2.41 | 1.90 -> 1.96 | 0.26 -> 0.45 | 2.45 -> 1 | 26,489,556 -> 933,226 (145,378) | 125.9 -> 8.3 |
| icons-32 | 0.49 -> 0.49 | 0.35 -> 0.36 | 0.13 -> 0.12 | 2 -> 2 | 48,920 -> 9,876 (4,930) | 0.5 -> 0.3 |
| icons-scaled | 0.49 -> 0.48 | 0.36 -> 0.36 | 0.12 -> 0.12 | 2 -> 2 | 45,120 -> 9,076 (4,170) | 0.4 -> 0.3 |
| panels-256 | 0.48 -> 0.47 | 0.14 -> 0.13 | 0.34 -> 0.33 | 1 -> 1 | 7,130 -> 1,476 (1,093) | 0.2 -> 0.1 |
| ui-frame | 0.88 -> 0.94 | 0.58 -> 0.64 | 0.29 -> 0.29 | 1 -> 1 | 1,798,306 -> 276,708 (46,662) | 8.5 -> 2.5 |
| ui-dirty-row | 0.37 -> 0.22 | 0.24 -> 0.09 | 0.12 -> 0.12 | 1 -> 1 | 51,160 -> 7,936 (1,271) | 0.2 -> 0.1 |
| large-paths | 0.38 -> 0.38 | 0.03 -> 0.03 | 0.35 -> 0.34 | 1 -> 1 | 3,694,352 -> 104,188 (37,936) | 15.8 -> 1.6 |
| large-strokes | 0.98 -> 1.01 | 0.58 -> 0.61 | 0.41 -> 0.39 | 1.33 -> 1 | 13,336,004 -> 329,939 (95,852) | 60.1 -> 3.4 |

* **Memory:** 4.7-40x fewer entries reserved; reserves are now 1.4-6.4x what is used (was 6.5-182x). No workload runs out
  of ring memory: the 1.45 (text-paragraph) and 0.33 (large-strokes) extra submit-and-wait cycles per frame are gone.
  GPU batch time drops for both (0.44 -> 0.36 and 0.33 -> 0.29 ms): fewer groups (no forced closes) and less
  scratch to clear and scan.
* **Empty clip:** ui-dirty-row 0.37 -> 0.22 ms per frame (recording 0.24 -> 0.09). It is now faster than the CPU
  context's 0.10 ms if the 0.12 ms wait at the end of the frame is left out, and 2x slower with it.
* **Recording got slower on text** (text-labels +0.13 ms, ui-frame +0.06, glyph-paths +0.05). The variation sum
  costs ~0.13 ms per text-labels frame (measured with the sum removed); one walk over the path instead of two saved
  nothing, because the bound math (two square roots per curve) costs the same in either walk.
* **text-paragraph is slower overall** (2.18 -> 2.41 ms) although its recording barely changed: its batches are
  now submitted only at the end of the frame, so the GPU starts later (wait 0.26 -> 0.45). The out-of-memory
  submits had been starting the GPU early by accident. A policy "submit early when the GPU is idle" would win this
  back on purpose (not built; the batch-of-128 experiment below suggests ~0.07 ms on ui-frame).

**Experiments during 6.9c** (rdtsc probes in the recording path, removed again; per frame)
* **Where recording goes** (before the change): text-labels records in 1.50 ms, of which 1.08 is the draw path
  (0.64 bound walk, 0.37 record upload). ui-dirty-row: 0.24, of which 0.16 went to text shaped and outlined for rows
  whose clip is empty (233 render calls, 9 draws). icons-32: 0.22 of image upload (an image cache is planned).
  buttons: 0.37 in the CPU stroker. The fence wait at the end of the frame is 0.1-0.4.
* **Spin-wait instead of the fence event:** at most 0.013 ms gained; rejected.
* **Batch of 128 draws instead of 256:** ui-frame 0.86 -> 0.79 and text-labels 1.72 -> 1.68, but small-draw frames
  slower (rects 0.34 -> 0.44, circles 0.40 -> 0.52, glyph-paths 0.64 -> 0.82); kept 256. A policy that submits early
  only when the GPU is idle and enough work is recorded would get the gain without the loss; left as an option.
* **Writing the bounds in the record loop:** summing them next to each 36-byte write into the upload ring made the
  upload 1.22 ms per text-labels frame. Staging 64 records on the stack and summing their bounds in a separate loop
  before one copy made it 1.07, and computing `k / tolerance` once per path 1.00 (the records alone: 0.41).
  Float instead of double for the variation: no change.

## 10. After 6.10: glyph cache (2026-12-12)

Same machine and settings (`--frames=60 --warmup=10`, 3 runs, medians; `docs/bench/task-6.10-run1..3.csv`). Compared
with the 6.9c medians (`task-6.9c-run1..3.csv`). Design: `docs/design-proposal-glyph-cache.md`, option B.

| Workload | rec ms 6.9c | rec ms 6.10 | frame ms 6.9c | frame ms 6.10 | max_diff vs CPU |
| :-- | --: | --: | --: | --: | --: |
| text-labels | 1.90 | **0.53** | 2.11 | **0.75** | 26 (unchanged) |
| text-paragraph | 2.29 | **0.54** | 2.75 | **0.98** | 30 (unchanged) |
| ui-frame | 0.72 | **0.23** | 1.03 | **0.52** | 29 (unchanged) |
| ui-dirty-row | 0.10 | **0.04** | 0.24 | **0.16** | 28 (unchanged) |

* Recording of text frames is 3.5-4x faster, as estimated (0.5-0.6 ms for text-labels). GPU time, counters and
  reserved capacities are unchanged: the cached bounds are the bounds 6.9c computed (plus the 1/64 margin, which
  rounds to the same counts here).
* **Frames:** the 11 frames without text are byte-identical to the pre-6.9b reference. The 4 text frames differ from
  the previous GPU output in 160 / 287 / 149 / 6 pixels of 1,024,000, by 1 level (the cached vertices are rounded to
  float in glyph space and then translated, about one float ulp away from the old ones); max_diff against the CPU
  context is unchanged.
* The cache holds the bench's glyphs after the first frame: no misses or clears in the timed frames.
* Text recording is now ~0.5 ms, of which the shaping (~0.1) and the per-glyph copy dominate; option C
  (GPU-resident glyph records) could take it towards ~0.25 ms and stays deferred.

## 11. After 6.11: image cache (2026-12-13)

Same settings, 3 runs, medians (`docs/bench/task-6.11-run1..3.csv`), compared with 6.10. Design:
`docs/design-proposal-image-cache.md` (option B, content hash, 64 MB of video memory).

| Workload | rec 6.10 | rec 6.11 | frame 6.10 | frame 6.11 | GPU batch | raster pass | upload KB/frame |
| :-- | --: | --: | --: | --: | --: | --: | --: |
| icons-32 | 0.36 | **0.21** | 0.49 | **0.36** | 0.18 -> 0.15 | 0.101 -> 0.066 | 1832 -> 232 |
| icons-scaled | 0.38 | **0.21** | 0.50 | **0.35** | 0.18 -> 0.15 | 0.097 -> 0.064 | 1832 -> 232 |
| panels-256 | 0.13 | **0.09** | 0.45 | **0.29** | 0.245 -> 0.113 | 0.185 -> 0.054 | 3871 -> 24 |
| ui-frame | 0.23 | 0.23 | 0.52 | 0.52 | unchanged | unchanged | 1479 -> 1439 |

* **GPU:** reading the pixels from video memory instead of the upload ring (system memory over PCIe) cut the panels'
  raster pass from 0.185 to 0.054 ms, as the PCIe estimate of the proposal said; the icons' from 0.10 to 0.066.
* **CPU:** the hash replaces the copy. The first hash (scalar, two families of multiply rounds) ran at ~9 GB/s, no
  faster than the copy: icons-32 recorded in 0.36 ms as before and panels-256 got slower (0.13 -> 0.44). The final
  SSE2 hash (XXH3-style accumulation) runs at ~40 GB/s; the numbers above are with it.
* **Frames:** all 15 frames byte-identical to 6.10, except text-labels in some runs: one pixel by one level, which also
  varies between repeated runs of the same build (the atomic-order nondeterminism of 6.9b-1, no images involved).
* ui-frame draws few images (16x16 icons, mostly drawn once): no measurable change.
