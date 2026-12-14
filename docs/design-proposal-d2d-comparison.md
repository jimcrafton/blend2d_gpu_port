# Design proposal: a Direct2D comparison (task 6.18)

Status: **done 2026-12-14**, accepted with its recommendation ("6.18 accepted, mark it done"). Built and measured 2026-12-14, approved with "build the d2d bench" (open questions taken as recommended:
the 7 workloads, ABeeZee from memory, results in benchmark section 15). Asked 2026-12-14: "would it be worth comparing
our times to other open source solutions? ... Maybe we're just hitting a limit and it's not worth the extra hassle?",
then "yes add d2d comparison". Results in section 7.

## 1. The question

At a UI's frame rate, our D3D12 frames cost 1-2 ms or more of wall time. newui on D3D12 ties GDI end to end at best
(benchmark 13.6, 14). Most of that is fixed cost, not drawing:

* the GPU idles at 255-480 MHz between frames;
* each group is a chain of 7 dependent dispatches;
* submission and wake-up latency (6.17's fix 1 removed GPU work, and the frame still finished later).

**Is that floor our design, or the platform's?** If a mature GPU 2D renderer on the same machine has the same floor,
more latency work has little return, and the GPU path should be judged on what it buys elsewhere: large windows, heavy
vector content, animation, a lighter UI thread. If it is clearly faster at a UI pace, the gap is ours to close, and the
comparison shows where.

## 2. Why Direct2D, and not the others

| candidate | for | against |
|---|---|---|
| **Direct2D** | What a Windows UI would otherwise use; in the Windows SDK, no new dependency; same driver and GPU; mature batching, text (DirectWrite), images, gradients | Closed source: we can't see why it's fast or slow, only that it is |
| Vello | Closest architecture (compute pipeline, like ours) | Rust + wgpu toolchain, workloads ported to Rust; published numbers are heavy scenes at full clock |
| Skia (Ganesh/Graphite) | Chrome's renderer | Very large build; its own GPU backends add a variable |

Direct2D answers the question at the lowest cost. Vello could follow if Direct2D is much faster and we want to know
whether a compute design can match it.

## 3. What to build

A separate benchmark, `bl_bench_d2d` in `blend2d-testing/bench/`, built only with `BL_BUILD_OPT_GPU_D3D12` (Windows).
It needs no Blend2D changes beyond CMake registration.

* **Device:** D3D11 device on the same adapter → `ID2D1Device` / `ID2D1DeviceContext`, rendering into a 32-bit
  premultiplied BGRA `ID2D1Bitmap1` target. That is what a D2D-based UI renders into before presenting.
* **Workloads:** the same names, sizes and draw calls as `bl_bench_d3d12`, ported to Direct2D. The same geometry,
  colors, fonts (ABeeZee via a DirectWrite in-memory font loader, if that's simple; otherwise a system font of the same
  size, recorded) and images.
  * `ui-frame`, `ui-frame-cleared`, `ui-dirty-row` (clipped), `rects-aligned`, `text-labels`, `icons-32`,
    `large-paths`. These cover UI frames, text, images and heavy vector content.
* **Timing, matching `bl_bench_d3d12`:**
  * frame wall time: `BeginDraw` → `EndDraw` → wait for the GPU (a D3D11 event query), like our `flush(SYNC)`;
  * GPU time: D3D11 timestamp queries around the frame (disjoint query for the frequency);
  * back to back and with `--interval=<ms>` (the same sleep, the same 15.6 ms timer ticks), plus the nvidia-smi
    clock, as in 13.6;
  * the same CSV columns where they exist (`gpu_frame_ms`, `gpu_batch_ms`, `interval_ms`), so one script compares both.
* **Run:** our D3D12 and the CPU raster context (from `bl_bench_d3d12`) against Direct2D, interleaved, 3 rounds,
  back to back and at ~60 fps.
* **Sanity, not pixel equality:** save each Direct2D frame as a PNG next to Blend2D's (`--save`), to check by eye that
  it draws the same scene. Anti-aliasing and text rendering differ by design, so no max-diff limit.

Size: S-M (a day or so). Most of it is porting the 7 workloads.

## 4. Not proposed

* **A Direct2D backend for newui.** It would answer the end-to-end question for real apps, but it's a large change to
  newui for a measurement.
* **Present-path comparison.** Both would present the same way; this is about rendering cost.
* **WARP (Direct2D's software renderer).** Our CPU baseline is Blend2D's raster context, which is faster on this kind
  of content.

## 5. What we'd learn, and the decision after

* **Direct2D ≈ our D3D12 at a UI pace (both around 1 ms):** the floor is the platform's. Stop latency work; keep the
  GPU path for large and heavy frames and the lighter UI thread, and keep GDI/CPU as the default for small UI frames.
* **Direct2D much faster at a UI pace:** the gap is our dispatch chain or submission. Its GPU time vs wall time shows
  which, and the next task targets that (early submit, fewer dependent steps, indirect dispatch).
* **Direct2D slower on heavy vector content (`large-paths`):** a point for the compute design, worth keeping for
  sketch-like apps.

## 6. Open questions

1. Workload list as in section 3, or a different set?
2. Font: try the in-memory ABeeZee loader first (exact same glyphs), falling back to a system font if it gets complicated?
3. Write the results into `docs/benchmark-task-6.9.md` as section 15?

## 7. Results (2026-12-14)

Full tables: `docs/benchmark-task-6.9.md` section 15.

* **Built:** `blend2d-testing/bench/bl_bench_d2d.cpp` and its CMake target `bl_bench_d2d`, flag ON only.
  * Links d3d11, d2d1, dwrite and dxgi. No library changes.
  * Each workload is written once against a painter interface. The Blend2D reference frame is byte-identical to
    `bl_bench_d3d12`'s CPU frame.
  * ABeeZee loads from memory as planned.
* **Added beyond the proposal:** `--text=cached`, which keeps one text layout per label.
  * With per-call `DrawText()`, Direct2D spends ~1 ms of the UI frame laying text out again. That made Direct2D look
    3x slower than it is in a real UI, which caches its layouts.
  * The cached mode is the fair comparison.
* **Answer (section 5's first case, mostly):**
  * At a UI pace Direct2D needs 0.40 ms back to back and 0.66 ms at ~60 fps for the UI frame. We need 0.51 and 0.74:
    a 0.08-0.12 ms gap, under 1% of a 60 fps frame.
  * Our host recording is faster than Direct2D's. The gap is our GPU work (0.2 ms vs 0.01 ms per frame).
  * We are faster on dirty rects (0.31 vs 0.49 ms) and far faster on heavy vector content (large-paths 0.50 vs
    10.9 ms).
  * Direct2D is faster on plain rects and blits (by 0.04-0.2 ms).
* **Caveat:** the GPU stayed at full clock in every run. At the low clocks seen in newui (benchmark 13.6) our GPU
  share grows, so the gap would be larger there.
* **Recommendation:** stop latency work on the compute pipeline; the most it can win is ~0.1-0.2 ms a frame.
  * Keep D3D12 for large windows, heavy vector content and dirty-rect repaints.
  * Keep the CPU raster context for small dirty rects of simple content (0.10 ms).
  * If low-clock frames matter in practice, the one target is the GPU work per group (fewer dependent dispatches),
    measured first at a pace where the clock drops.
