# Float backend benchmark: 8-bit CPU vs float CPU vs D3D12

Status: sections 1 to 5 are the baseline, measured 2026-12-26 after task F7-B and **before** any speed work on the float
backend (F8). Section 6 has the results of the first speed task (F8-A), about 1.2x faster on average. It compares
regular Blend2D (8 bits per component, with and without JIT), the float backend (`BL_FORMAT_PRGB128F`, no JIT) and the
D3D12 context on the same 19 workloads. The history of the D3D12 context alone is in `docs/benchmark-task-6.9.md`; those
numbers come from a different machine, so don't mix them with the ones below.

## 1. Summary

Ratios are frame times, averaged over the 19 workloads (geometric mean). Above 1 means that float is slower.

| Float compared with | Default settings | Same flatten tolerance (0.01) | 8 threads |
| :-- | --: | --: | --: |
| 8-bit, JIT (regular Blend2D) | 4.9x | 3.6x | 3.3x |
| 8-bit, no JIT (18 workloads) | 1.8x | 1.4x | 1.7x |
| D3D12 context | 5.3x | 4.8x | 1.6x |

* **Text and vector shapes cost 2-4x of regular Blend2D.** A newui-like window frame (`ui-frame`) takes 3.1 ms on float,
  1.2 ms on 8-bit and 0.7 ms on the GPU.
* **Part of that is accuracy that was asked for.** Float targets flatten curves at 0.01 px, others at 0.2 px. At the same
  tolerance text costs only 1.1-1.2x of regular Blend2D.
* **Corrected 2026-12-26:** the no-JIT averages leave out `blend-layers`. The 8-bit pipelines used without JIT only
  implement `SRC_OVER` and `SRC_COPY`, so the blended layers were not drawn and the time was meaningless.
* **Solid rectangles and image copies are much slower than with JIT** (up to 26x), but these frames are short: 0.7 ms
  for 1000 rectangles. Without JIT, 8-bit is slow there as well.
* **Blend modes are the weakest point:** `blend-layers` takes 17.3 ms, 9 times the 8-bit JIT time. Scaled images
  (`icons-scaled`, 5.6x) come next. These two were the first candidates for speed work in F8; sections 6
  to 8 have the results (now 3.5x and 1.7x if the CPU has AVX2).
* **Threads help float:** with 8 threads `ui-frame` drops from 3.1 to 0.9 ms and `blend-layers` from 17.3 to 4.2 ms.
* The D3D12 context is the fastest on large or complex frames, but it only renders 8 bits per component, so it is not a
  replacement if float precision or colors above 1 are needed.

## 2. Setup and method

| | |
| :-- | :-- |
| Machine | AMD Ryzen AI MAX+ 395 (16 cores, 32 threads), 64 GB, integrated Radeon 8060S (driver 32.0.31041.1004), Windows 11, power scheme "Balanced" |
| Build | MSVC (VS 2026) Release, `BL_BUILD_OPT_GPU_D3D12=ON`, `BLEND2D_TEST=ON`, static library, branch `float_backend` with F7-B |
| Program | `bl_bench_d3d12` with three more columns: `nojit`, `float` and `fdiff` |

* **What is timed:** the median of 30 frames after 6 warm-up frames, as described in `docs/benchmark-task-6.9.md`
  section 2. A CPU frame is `begin()`, all draws and `end()` on a persistent image. A GPU frame also includes
  `flush(BL_CONTEXT_FLUSH_SYNC)`, but no read-back.
* **Runs:** 12 with default settings, 5 with `--tolerance=0.01` (all contexts), 5 with `--cpu-threads=8` (only affects
  the CPU contexts). The tables show the median of the runs.
* **Run it at high process priority, on a quiet machine, and several times.** CPU times on this machine switch between two
  levels about 2x apart, even if little else is running. High priority makes it rarer but doesn't prevent it: in one later
  run everything from `text-paragraph` on was about 2x slower. The cause was not found (clock speed is a guess). Usually all
  CPU columns slow down by a similar factor, so ratios between them mostly survive it, but absolute times and ratios to
  D3D12 don't.
* **Variance:** single runs still differ, typically by 5-20% and in the worst case by up to 84%, which is why several runs
  are needed. Differences below about 10% mean nothing.
* **Code position:** the same library can be repeatably 8 to 12% slower in another build, only because the linker placed
  its code elsewhere (`large-paths` in float, measured 2026-12-30, see `plan.md`). Before looking for the cause of such a
  slowdown, link the program again with 16 to 112 bytes of padding and compare.
* **`diff` and `fdiff`** are the largest channel difference (0-255) of a GPU frame and of a float frame (rounded to 8 bits)
  from the 8-bit JIT frame. They show that everybody draws the same thing. The larger values at default settings come from
  different flattening; at tolerance 0.01 all of them are 5 or less.

Raw data: `docs/bench/float-backend-csv.zip`.

```cmd
start "" /high /wait bl_bench_d3d12.exe --frames=30 --warmup=6 --csv=default-run1.csv
start "" /high /wait bl_bench_d3d12.exe --frames=30 --warmup=6 --tolerance=0.01 --csv=tol001-run1.csv
start "" /high /wait bl_bench_d3d12.exe --frames=30 --warmup=6 --cpu-threads=8 --csv=threads8-run1.csv
```

## 3. Default settings, single-threaded

Frame times in ms. This is what an application gets without changing anything: curves are flattened at 0.01 px on float
targets and at 0.2 px on the others.

| Workload | 8-bit JIT | 8-bit no JIT | Float | D3D12 | Float / JIT | Float / no JIT | Float / D3D12 | diff | fdiff |
| :-- | --: | --: | --: | --: | --: | --: | --: | --: | --: |
| `rects-aligned` | 0.05 | 0.29 | 0.73 | 0.38 | 16.0x | 2.5x | 1.9x | 0 | 0 |
| `rects-fractional` | 0.13 | 0.93 | 0.97 | 0.36 | 7.5x | 1.0x | 2.7x | 1 | 1 |
| `circles-small` | 0.69 | 1.12 | 2.22 | 0.48 | 3.2x | 2.0x | 4.7x | 3 | 26 |
| `glyph-paths` | 1.38 | 2.01 | 3.95 | 0.66 | 2.9x | 2.0x | 5.9x | 20 | 35 |
| `buttons` | 1.10 | 1.80 | 3.83 | 0.81 | 3.5x | 2.1x | 4.7x | 1 | 7 |
| `gradient-buttons` | 0.56 | 1.11 | 3.64 | 0.48 | 6.5x | 3.3x | 7.6x | 2 | 2 |
| `text-labels` | 2.65 | 3.19 | 5.34 | 0.77 | 2.0x | 1.7x | 6.9x | 26 | 20 |
| `text-paragraph` | 3.26 | 3.83 | 6.71 | 1.23 | 2.1x | 1.8x | 5.5x | 30 | 16 |
| `icons-32` | 0.07 | 1.02 | 1.54 | 0.49 | 20.8x | 1.5x | 3.2x | 0 | 0 |
| `icons-scaled` | 1.35 | 2.33 | 7.54 | 0.50 | 5.6x | 3.2x | 15.2x | 2 | 2 |
| `mask-icons` | 0.08 | 0.61 | 0.96 | 0.46 | 11.6x | 1.6x | 2.1x | 0 | 1 |
| `panels-256` | 0.12 | 2.08 | 3.02 | 0.49 | 25.7x | 1.5x | 6.2x | 0 | 0 |
| `blend-layers` | 1.93 | n/a | 17.31 | 0.64 | 9.0x | n/a | 27.0x | 18 | 17 |
| `ui-frame` | 1.18 | 1.67 | 3.10 | 0.68 | 2.6x | 1.9x | 4.6x | 29 | 21 |
| `ui-frame-cleared` | 1.24 | 1.85 | 3.59 | 0.74 | 2.9x | 1.9x | 4.8x | 29 | 21 |
| `ui-frame-dpi` | 1.40 | 2.29 | 4.82 | 0.78 | 3.4x | 2.1x | 6.2x | 32 | 23 |
| `ui-dirty-row` | 0.12 | 0.16 | 0.23 | 0.16 | 2.0x | 1.4x | 1.5x | 28 | 21 |
| `large-paths` | 3.03 | 10.24 | 11.29 | 0.83 | 3.7x | 1.1x | 13.6x | 10 | 5 |
| `large-strokes` | 4.99 | 8.36 | 10.55 | 1.92 | 2.1x | 1.3x | 5.5x | 35 | 24 |

## 4. Same flatten tolerance (0.01), single-threaded

Everybody processes about the same number of line segments, so this compares the backends rather than their defaults.

| Workload | 8-bit JIT | 8-bit no JIT | Float | D3D12 | Float / JIT | Float / no JIT | Float / D3D12 | diff | fdiff |
| :-- | --: | --: | --: | --: | --: | --: | --: | --: | --: |
| `rects-aligned` | 0.05 | 0.29 | 0.73 | 0.38 | 16.0x | 2.5x | 1.9x | 0 | 0 |
| `rects-fractional` | 0.13 | 0.93 | 0.97 | 0.37 | 7.5x | 1.0x | 2.7x | 1 | 1 |
| `circles-small` | 1.40 | 1.83 | 2.24 | 0.55 | 1.6x | 1.2x | 4.1x | 3 | 2 |
| `glyph-paths` | 2.86 | 3.46 | 3.94 | 0.82 | 1.4x | 1.1x | 4.8x | 2 | 1 |
| `buttons` | 1.82 | 2.51 | 3.83 | 0.84 | 2.1x | 1.5x | 4.5x | 1 | 2 |
| `gradient-buttons` | 0.77 | 1.31 | 3.65 | 0.51 | 4.8x | 2.8x | 7.2x | 1 | 1 |
| `text-labels` | 4.51 | 5.06 | 5.36 | 1.13 | 1.2x | 1.1x | 4.7x | 3 | 2 |
| `text-paragraph` | 5.79 | 6.26 | 6.62 | 1.98 | 1.1x | 1.1x | 3.3x | 3 | 2 |
| `icons-32` | 0.06 | 1.00 | 1.55 | 0.49 | 24.5x | 1.5x | 3.1x | 0 | 0 |
| `icons-scaled` | 1.39 | 2.34 | 7.50 | 0.50 | 5.4x | 3.2x | 14.9x | 2 | 2 |
| `mask-icons` | 0.11 | 0.69 | 0.95 | 0.45 | 8.8x | 1.4x | 2.1x | 0 | 1 |
| `panels-256` | 0.12 | 3.05 | 3.37 | 0.49 | 28.7x | 1.1x | 6.8x | 0 | 0 |
| `blend-layers` | 1.97 | n/a | 17.59 | 0.66 | 8.9x | n/a | 26.6x | 3 | 3 |
| `ui-frame` | 1.94 | 2.46 | 3.09 | 0.79 | 1.6x | 1.3x | 3.9x | 4 | 2 |
| `ui-frame-cleared` | 1.97 | 2.67 | 3.57 | 0.70 | 1.8x | 1.3x | 5.1x | 4 | 2 |
| `ui-frame-dpi` | 2.40 | 3.56 | 4.82 | 0.93 | 2.0x | 1.4x | 5.2x | 3 | 3 |
| `ui-dirty-row` | 0.18 | 0.20 | 0.23 | 0.18 | 1.3x | 1.2x | 1.3x | 3 | 2 |
| `large-paths` | 3.94 | 11.19 | 11.07 | 0.93 | 2.8x | 1.0x | 12.0x | 3 | 3 |
| `large-strokes` | 6.94 | 10.25 | 10.48 | 1.86 | 1.5x | 1.0x | 5.6x | 4 | 5 |

## 5. Default settings, 8 threads

| Workload | 8-bit JIT | 8-bit no JIT | Float | D3D12 | Float / JIT | Float / no JIT | Float / D3D12 |
| :-- | --: | --: | --: | --: | --: | --: | --: |
| `rects-aligned` | 0.10 | 0.14 | 0.29 | 0.39 | 2.8x | 2.1x | 0.7x |
| `rects-fractional` | 0.14 | 0.32 | 0.33 | 0.38 | 2.4x | 1.0x | 0.9x |
| `circles-small` | 0.35 | 0.46 | 0.78 | 0.48 | 2.2x | 1.7x | 1.6x |
| `glyph-paths` | 0.68 | 0.88 | 1.79 | 0.68 | 2.6x | 2.0x | 2.6x |
| `buttons` | 0.41 | 0.53 | 1.02 | 0.82 | 2.5x | 1.9x | 1.2x |
| `gradient-buttons` | 0.45 | 0.46 | 0.98 | 0.49 | 2.2x | 2.1x | 2.0x |
| `text-labels` | 0.96 | 0.97 | 1.71 | 0.94 | 1.8x | 1.8x | 1.8x |
| `text-paragraph` | 0.98 | 1.02 | 1.90 | 1.10 | 1.9x | 1.9x | 1.7x |
| `icons-32` | 0.06 | 0.24 | 0.40 | 0.43 | 7.2x | 1.6x | 0.9x |
| `icons-scaled` | 0.30 | 0.57 | 1.39 | 0.44 | 4.6x | 2.5x | 3.1x |
| `mask-icons` | 0.06 | 0.14 | 0.28 | 0.46 | 4.8x | 1.9x | 0.6x |
| `panels-256` | 0.05 | 0.49 | 0.77 | 0.49 | 16.5x | 1.6x | 1.6x |
| `blend-layers` | 0.46 | n/a | 4.23 | 0.64 | 9.1x | n/a | 6.6x |
| `ui-frame` | 0.37 | 0.49 | 0.89 | 0.69 | 2.4x | 1.8x | 1.3x |
| `ui-frame-cleared` | 0.36 | 0.52 | 1.02 | 0.63 | 2.8x | 2.0x | 1.6x |
| `ui-frame-dpi` | 0.45 | 0.67 | 1.38 | 0.79 | 3.1x | 2.1x | 1.8x |
| `ui-dirty-row` | 0.10 | 0.11 | 0.15 | 0.17 | 1.5x | 1.4x | 0.9x |
| `large-paths` | 0.61 | 2.70 | 2.80 | 0.83 | 4.6x | 1.0x | 3.4x |
| `large-strokes` | 1.07 | 2.03 | 2.69 | 1.90 | 2.5x | 1.3x | 1.4x |

## 6. After F8-A (SSE2 operators, gradients and images)

Measured 2026-12-26. F8-A changes how pixels are calculated, not the result: the output is bit-identical to F7-B.

Averages over the workloads (geometric mean); "before" was measured again in the same session:

| | Default settings | Tolerance 0.01 | 8 threads |
| :-- | --: | --: | --: |
| Float speedup (before / after) | 1.2x | 1.2x | 1.3x |
| Float / 8-bit JIT, before | 5.1x | 3.7x | 3.3x |
| Float / 8-bit JIT, after | 4.4x | 3.1x | 2.7x |
| Float / 8-bit no JIT, after (18 workloads) | 1.5x | 1.2x | 1.4x |

Float frame times in ms, default settings, single-threaded:

| Workload | Before | After | Speedup | After / JIT |
| :-- | --: | --: | --: | --: |
| `rects-aligned` | 0.77 | 0.60 | 1.28x | 13.1x |
| `rects-fractional` | 0.97 | 0.77 | 1.26x | 5.6x |
| `circles-small` | 2.27 | 2.11 | 1.08x | 3.1x |
| `glyph-paths` | 3.95 | 3.77 | 1.05x | 2.7x |
| `buttons` | 3.85 | 3.72 | 1.03x | 3.4x |
| `gradient-buttons` | 3.73 | 3.31 | 1.13x | 5.9x |
| `text-labels` | 5.42 | 5.23 | 1.04x | 2.0x |
| `text-paragraph` | 13.19 | 12.96 | 1.02x | 3.9x |
| `icons-32` | 3.14 | 1.62 | 1.94x | 12.7x |
| `icons-scaled` | 15.14 | 12.74 | 1.19x | 5.1x |
| `mask-icons` | 1.93 | 1.61 | 1.20x | 10.6x |
| `panels-256` | 6.24 | 2.53 | 2.47x | 12.1x |
| `blend-layers` | 34.74 | 23.70 | 1.47x | 6.3x |
| `ui-frame` | 7.60 | 5.92 | 1.28x | 2.6x |
| `ui-frame-cleared` | 7.26 | 6.56 | 1.11x | 2.8x |
| `ui-frame-dpi` | 8.81 | 8.37 | 1.05x | 2.9x |
| `ui-dirty-row` | 0.40 | 0.35 | 1.15x | 2.2x |
| `large-paths` | 21.61 | 22.13 | 0.98x | 3.7x |
| `large-strokes` | 20.84 | 18.46 | 1.13x | 1.9x |

* **Don't compare these times with sections 3 to 5.** From about `text-paragraph` on, the machine was at its slower level
  (see section 2), so they are about 2x higher. Only the ratios are useful. `text-paragraph` / JIT is too high for the
  same reason: the JIT column switched levels between the runs.
* **Runs:** 4 with default settings, 3 with each of the others, old and new alternating, started only when the CPU was idle.
  Speedups that differ from 1 by less than about 10% mean nothing.
* **Image copies gain the most, text and shapes the least,** because those spend their time in the rasterizer.
* **`blend-layers` is limited by gradients:** in a profile the radial gradient below the `OVERLAY` layer took more time
  than all blend formulas together.

Time per pixel in ns (large fills, MSVC, one thread, best of several runs, prototype with the same code):

| | Before | After | Speedup |
| :-- | --: | --: | --: |
| `SRC_OVER` | 1.08 | 0.56 | 1.9x |
| `PLUS` | 1.07 | 0.58 | 1.8x |
| `MULTIPLY` | 1.93 | 1.01 | 1.9x |
| `SCREEN` | 0.80 | 0.59 | 1.4x |
| `OVERLAY` | 2.69 | 1.60 | 1.7x |
| `COLOR_DODGE` | 3.17 | 1.75 | 1.8x |
| `SOFT_LIGHT` | 4.38 | 3.17 | 1.4x |
| Linear gradient | 3.96 | 3.22 | 1.2x |
| Radial gradient | 8.49 | 6.44 | 1.3x |
| Conic gradient | 20.8 | 19.9 | 1.0x |
| `PRGB32` image, copy | 2.58 | 0.96 | 2.7x |
| `PRGB32` image, scaled (bilinear) | 18.9 | 13.5 | 1.4x |

* **Other CPUs:** targets without SSE2 (AArch64) use the portable version of the same code. Tested with GCC on x86, it was
  up to about 1.3x slower than before for many blend modes and 1.6x for `SOFT_LIGHT`, but faster for gradients and scaled
  images. Not measured on a real AArch64 machine.
* **GCC with SSE2** gains about as much as MSVC, but `DST_OUT`, and `SRC_COPY` and `MODULATE` with a global alpha, are
  slower than before (0.36 to 0.52, 0.36 to 0.70 and 0.51 to 0.69 ns).

Raw data: `docs/bench/float-backend-f8a-csv.zip`.

## 7. After F8-D (scaled images)

Measured 2026-12-27. F8-D only changes how transformed images are fetched; the output is bit-identical to F8-A.

`icons-scaled` (400 images, 32x32 to 24x24), float frame times in ms, median of 4 runs, old and new alternating:

| | Before | After | Speedup | Before / JIT | After / JIT |
| :-- | --: | --: | --: | --: | --: |
| Default settings | 7.83 | 4.15 | 1.9x | 5.6x | 2.8x |
| Tolerance 0.01 | 8.53 | 3.94 | 2.2x | 5.9x | 2.8x |
| 8 threads | 1.66 | 0.85 | 2.0x | 3.2x | 1.7x |

Time per pixel in ns (MSVC, one thread, best of several runs):

| | Before | After | Speedup | 8-bit JIT |
| :-- | --: | --: | --: | --: |
| Icons 32 to 24, `PRGB32` | 22.7 | 8.5 | 2.7x | 3.5 |
| Icons 32 to 24, `PRGB128F` | 16.6 | 7.9 | 2.1x | - |
| Icons 32 to 24, nearest, `PRGB32` | 7.7 | 2.4 | 3.2x | 1.3 |
| Large image, 2x up, `PRGB32` | 13.7 | 7.9 | 1.7x | 3.1 |
| Rotated, `PRGB32` | 16.5 | 10.8 | 1.5x | 3.1 |
| Repeated, 1.7x, `PRGB32` | 22.6 | 8.5 | 2.7x | 3.1 |

* **Why icons were so slow:** images are drawn with the REFLECT extend mode. Every pixel after the first period (2x the
  size of the image, counted from the origin of the target) needed a division, so only images close to the origin were
  fast. The period is now remembered from pixel to pixel.
* **Other workloads don't change, even if a run shows a difference of 15%.** In this session `icons-32`, `panels-256` and
  `rects-fractional` were repeatedly about 15% slower with the new build, although their machine code is the same. The
  cause is the position of functions in the executable: linking the same objects with different `/FUNCTIONPADMIN` values
  changes these workloads by up to about 50%, old and new alike, and with three of six values both were equally fast. So
  differences of this size between two builds don't prove anything on their own.

Raw data of the first table: `docs/bench/float-backend-f8d-csv.zip`.

## 8. After F8-E (AVX2 pipelines)

Measured 2026-12-27. F8-E adds a second version of the pipelines, which is used if the CPU has AVX2. The output is
bit-identical. Both versions were measured in the same executable (a private build with a switch), so the position of
functions, which made comparisons in section 7 difficult, doesn't matter here.

Float frame times in ms, one thread, MSVC, median of 4 runs:

| | SSE2 | AVX2 | Speedup | SSE2 / JIT | AVX2 / JIT |
| :-- | --: | --: | --: | --: | --: |
| `panels-256` | 1.79 | 0.75 | 2.4x | 17.7x | 7.4x |
| `icons-32` | 0.99 | 0.47 | 2.1x | 15.8x | 7.5x |
| `blend-layers` | 12.29 | 6.39 | 1.9x | 6.7x | 3.5x |
| `rects-aligned` | 0.61 | 0.41 | 1.5x | 13.3x | 9.0x |
| `icons-scaled` | 2.85 | 2.05 | 1.4x | 2.4x | 1.7x |
| `rects-fractional` | 0.82 | 0.60 | 1.4x | 6.3x | 4.7x |
| `mask-icons` | 0.79 | 0.59 | 1.3x | 10.4x | 7.8x |
| `gradient-buttons` | 3.25 | 2.48 | 1.3x | 5.8x | 4.4x |
| `large-paths` | 9.21 | 7.60 | 1.2x | 3.1x | 2.5x |
| `ui-frame` | 2.90 | 2.57 | 1.1x | 2.6x | 2.3x |
| `text-labels` | 5.26 | 5.11 | 1.0x | 2.0x | 1.9x |
| `large-strokes` | 9.87 | 9.62 | 1.0x | 2.0x | 1.9x |
| `blend-layers`, 8 threads | 2.49 | 1.54 | 1.6x | 5.0x | 3.1x |
| `ui-frame`, 8 threads | 1.05 | 0.98 | 1.1x | 2.1x | 1.9x |

Time per pixel in ns (MSVC, one thread, best of several runs):

| | SSE2 | AVX2 | Speedup |
| :-- | --: | --: | --: |
| `SRC_OVER` | 0.60 | 0.39 | 1.5x |
| `MULTIPLY` | 1.03 | 0.48 | 2.1x |
| `OVERLAY` | 1.65 | 0.66 | 2.5x |
| `COLOR_DODGE` | 1.80 | 0.71 | 2.5x |
| `SOFT_LIGHT` | 3.18 | 1.23 | 2.6x |
| `PRGB32` image, copy | 0.89 | 0.51 | 1.8x |
| `PRGB32` image, 2x up | 7.85 | 5.32 | 1.5x |
| `PRGB128F` image, 2x up | 7.29 | 4.32 | 1.7x |
| Icons 32 to 24, `PRGB32` | 8.39 | 5.78 | 1.5x |
| Linear gradient | 2.95 | 1.77 | 1.7x |
| Radial gradient | 6.28 | 3.51 | 1.8x |
| Conic gradient | 19.6 | 12.6 | 1.6x |
| Small antialiased circles | 11.6 | 11.7 | 1.0x |

* **Text, strokes and small shapes don't change** as most of their time is spent in the rasterizer.
* **Builds without JIT don't get faster**, because only builds with JIT detect CPU features.
* **Ratios in this section can't be compared with sections 3 to 7 exactly.** It's a different build, and frame times of
  simple workloads depend on it, see section 7.

Raw data of the first table: `docs/bench/float-backend-f8e-csv.zip`.

## 9. Float images on 8-bit targets (F8-F)

Time in ms to draw a 1920x1080 PRGB128F image onto a 1920x1080 PRGB32 target (MSVC, JIT build with AVX2, best of several
runs, 2026-12-27). "Convert first" converts a copy to PRGB32 with `BLImage::convert()` and draws that with the 8-bit JIT,
which was the only way before F8-F. The last columns draw the same image onto a PRGB128F target.

| | Convert first | Direct | Float target | Convert first, 8 threads | Direct, 8 threads | Float target, 8 threads |
| :-- | --: | --: | --: | --: | --: | --: |
| `SRC_COPY` | 4.58 | 2.21 | 1.24 | 4.38 | 0.56 | 0.66 |
| `SRC_OVER` | 4.62 | 2.26 | 1.31 | 4.45 | 0.55 | 0.68 |
| `MULTIPLY` | 4.60 | 2.66 | 1.44 | 4.42 | 0.66 | 0.68 |
| `SRC_OVER`, moved by 0.4 px | 6.83 | 10.52 | 9.04 | 4.91 | 2.27 | 2.05 |
| `SRC_OVER`, scaled 1.5x | 10.80 | 10.48 | 9.33 | 6.18 | 2.40 | 2.03 |
| 2000 icons 32x32 | 3.85 | 3.29 | 1.12 | 3.98 | 0.72 | 0.34 |

* **Unscaled images are about 2x faster than converting first, and 6 to 8x with 8 threads**, as the conversion isn't
  threaded.
* **Images at fractional positions are 1.5x slower on one thread**, because float pixels are interpolated in double
  precision. An image that is drawn many times is also faster if it's converted once, at the cost of lower precision.

## 10. Float image scaler (F8-G)

Time in ms of `BLImage::scale()` on one thread (it isn't threaded), PRGB128F / PRGB32 (MSVC, SSE2, best of 7 runs,
2026-12-27).

| | Nearest | Bilinear | Bicubic | Lanczos |
| :-- | --: | --: | --: | --: |
| 1920x1080 to 960x540 | 5.8 / 3.3 | 7.5 / 4.8 | 10.0 / 6.1 | 10.1 / 16.4 |
| 1920x1080 to 256x144 | 3.3 / 1.6 | 4.0 / 2.4 | 6.0 / 3.5 | 6.1 / 9.7 |
| 960x540 to 1920x1080 | 7.1 / 4.5 | 9.1 / 5.8 | 12.4 / 7.3 | 12.4 / 20.5 |

* Float images take 1.5 to 2.1x the time of 8-bit images, except with Lanczos, where they are 1.6x faster (the 8-bit
  scaler has a slower path for negative weights).
* The PRGB32 numbers were measured before B7, which changed how 8-bit weights are rounded. After it, bicubic enlargement
  takes 9.5 ms instead of 7.4, and the reduction to 256x144 with Lanczos 8.9 instead of 9.7. The others are the same.

## 11. When to repeat it

Repeat the three commands of section 2 on the same machine after each change that is meant to make the float backend
faster, or that touches its pipelines, and add a section with the results.
