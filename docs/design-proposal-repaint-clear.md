# Design proposal: the blank clear of a newui repaint (task 6.16, step 4 follow-up)

Status: **done 2026-12-14.** Approved 2026-12-14 ("approve both fixes, make it row 6.17"): fix 1 and fix 2 with its
5% bar, tracker row 6.17. Asked 2026-12-13: "yes, write the proposal for the clear fixes". Results in section 7:
fix 1 confirmed and kept, fix 2 below the bar and dropped.

Measurements this rests on: `docs/benchmark-task-6.9.md` sections 13.3-13.5.

## 1. Problem

`RootView::repaint()` (newui-gpu, `src/rootview.cpp`) draws a frame in two contexts:

1. **Context A:** `beginContext`, `clip_to_rect(region)` when pruning, `clear_all()`, `end()`.
2. `onRedrawNeeded` handlers (only `PopupTool` has one).
3. **Context B:** `beginContext`, then `paintTree()`: `clip_to_rect(region)`, the root's style and paint, the
   children, the overlay, `end()`.

On the CPU this costs one extra context, a few tens of µs. On the D3D12 backend it costs far more, because a clear is
an ordinary draw (`clear_all_impl` → a target-sized box with `BL_COMP_OP_CLEAR`):

* **Context A becomes its own batch and its own group.** That's the full chain of 7 dependent dispatches (clear,
  flatten, counts, 3 scans, bin fill), followed by a fine pass over every tile of the window, just to write zeros.
* **This shows in the measurements:**
  * batches per frame = groups + 1;
  * manyrows has 3 groups and 9,324 fine tiles per frame, against `ui-frame`'s 1 group and 4,000;
  * sketch has 2 groups for only 65 draws.
* **At a UI's pace this cost grows.** The GPU stays at 255-480 MHz, and each dependent dispatch's fixed latency
  dominates. Measured: sketch's segment count step takes 0.18 ms for 5.5k threads.

The clear group's share hasn't been measured on its own. It is inferred from the counts: removing one of sketch's 2
groups and its window-sized fine pass should remove a large part of sketch's 1.05 ms GPU frame. Step 5 measures it.

## 2. Fix 1 (newui): blank inside the paint context

When there is no `onRedrawNeeded` handler (every RootView except PopupTool's), skip context A. Clear in context B
instead, after the clip and before the root paints.

* **Code:**
  * `paintTree(BLContext&, region, clip)` gets a `blankFirst` parameter. When it is set, `paintTree` calls
    `ctx.clear_all()` right after `clip_to_rect(region)`.
  * `repaint()` passes `blankFirst = onRedrawNeeded.empty()`, and runs context A only when it is false.
  * PopupTool, and any future handler, keep today's order: blank, then the handler, then the tree.
* **Same pixels:**
  * On the CPU, the same operations run in the same order with the same clip, so the result is identical.
  * On D3D12, the clear becomes the first draw of the paint group. The fine pass composes draws in order within each
    tile, so the result is identical there too.
  * The existing tests check this: the pruned-repaint check, the GPU frame check (`NEWUI_VERIFY_GPU`), and the
    RootView pixel tests.
* **Expected effect:**
  * D3D12: one batch and one group fewer per frame, and one window-sized fine pass fewer.
  * GDI and DXGI: one context fewer per repaint, a small gain.
* **Not proposed: skipping the clear when the root paints an opaque background.** The RootView can't know that its
  root's style covers the region (rounded corners, transparent themes, layered windows). A wrong guess leaves stale
  pixels, which is exactly what the clear exists to prevent (see `repaint()`'s comment on glyph edges thickening).

## 3. Fix 2 (Blend2D): a clear with nothing before it as a direct GPU clear

When `clear_all()`, or a clear clipped to a whole-pixel box, is the first thing in a group, record
`ClearUnorderedAccessViewUint` on the target instead of a draw.

* **Conditions** (otherwise the clear stays an ordinary draw, as now):
  * The open group has no draws. The clear comes first in the batch, or right after a group was closed.
    * Clearing over draws that are still open would need their group closed first. That adds a group, the opposite
      of the goal.
  * Global alpha is 1.0, and the clip is the target or a box with whole-pixel edges.
    * A fractional clip edge (task 6.14) needs coverage, so it stays a draw.
    * The CPU's semantics for global alpha with `clear_*` will be checked with a probe first, as in 6.13-6.15.
  * `clear_rect` is not covered in the first version, only `clear_all` under a box clip.
* **Clear value:** what the CPU leaves in the target.
  * 0 for PRGB32.
  * For XRGB32, probably `0xFF000000`. A CPU probe and a test confirm this before it's used.
* **What's needed:**
  * `ClearUnorderedAccessViewUint` takes a GPU handle and a CPU handle from a non-shader-visible heap. So the render
    target gets a second, CPU-only descriptor heap with the same UAV, rebuilt whenever the target is.
  * A UAV barrier after the clear.
  * A profile counter, `direct_clears`.
* **Expected effect:**
  * Before fix 1: context A records no group at all. It still submits its own batch.
  * After fix 1: the clear leaves the paint group, so it isn't flattened, binned or composed per tile. Its bin
    entries are few (a box has 2 vertical edges). Its fine-pass cost is one more draw on every tile.
  * **The gain on top of fix 1 is expected to be small.** It helps every Blend2D user that clears before drawing,
    not just newui.
* **Risk:** low, but it is a second path to the same pixels. A test compares direct clears against the draw path
  and the CPU: both formats, the whole target and a clip box, and a clear between draws (which must stay a draw).

## 4. Recommendation

1. **Fix 1 now.** It's small, newui-only, doesn't change a pixel, and goes at the measured cause: the extra batch and
   group.
2. **Fix 2 after fix 1, with an A/B.** Keep it only if it lowers the GPU time of real newui frames (manyrows, sketch)
   or of a bench workload that clears first, by at least 5% at a real 60 fps (`--interval=1`, which this machine's
   15.6 ms sleep ticks turn into a ~16 ms period; see benchmark section 13.6). Otherwise drop it and record the
   numbers.

## 5. Measurement

* **newui** (the 13.1 driver): manyrows scroll and sketch pan, at 1200x800 and 1920x1080.
  * Builds: before, fix 1, fix 1 + 2.
  * D3D12 with the GPU counters, 2 rounds, interleaved.
  * GDI and DXGI before and after fix 1, to confirm the small CPU gain or that nothing changed.
* **Bench:** a new workload `ui-frame-cleared`: `clear_all()` then `ui-frame`, as newui draws it. Run it back to back
  and at ~60 fps (`--interval=1`), with and without fix 2.
* **Pace:** newui runs at both ~33 fps and ~60 fps (driver `-StepMs 16` and `-StepMs 10`, section 13.6), because
  the GPU clock, and with it the value of removing a group, depends on the frame rate.
* **Correctness:**
  * newui: full suite in both modes, with `NEWUI_VERIFY_GPU=1` across the suite (only the 3 deliberate reports
    expected), and a mutation check.
  * Blend2D: all suites with the flag ON and OFF, the new direct-clear test, and a mutation check (a wrong clear
    value must fail it).

## 6. Open questions

1. Approve fix 1, fix 2 (with its 5% bar), both, or neither?
2. Tracker: a new row for this (6.17, "repaint clear"), or keep it under 6.16 step 4?

Answered 2026-12-14: both fixes, tracker row 6.17.

## 7. Results (2026-12-14)

Measurement details and tables: `docs/benchmark-task-6.9.md` section 14.

### 7.1 Fix 1 (newui-gpu): built and tested

* **Code:** `RootView::paintTree(ctx, region, clip, blankFirst)` calls `clear_all()` right after the region clip.
  `repaint()` runs the separate blank context only when `onRedrawNeeded` has handlers (PopupTool).
* **Tests:**
  * newui_tests: default 2062 pass; D3D12 with `NEWUI_VERIFY_GPU=1` 2061 pass and 1 skip (pre-existing). The same 3
    deliberate frame-check reports as before; `TextFoldingControl.TheMarkColumn...` fails as before.
  * manyrows_tests 131 and sketch_tests 257 pass in both modes.
  * Mutation (blankFirst ignored): `RootViewRepaintIdempotence.ATranslucentRootBackgroundDoesNotAccumulateAcrossRepaints`
    fails in both modes, plus 4 more GPU frame-check reports.
* **Effect (D3D12):** exactly the predicted structure. Per frame, one batch, one group and one window-sized fine pass
  fewer: manyrows 4 → 3 batches and 9,324 → 6,216 fine tiles; sketch 3 → 2 batches and 4,664 → 2,332.
  * GPU cycles (GPU time × clock) per frame drop 18-27% at 1200x800, and 6-26% at 1080p.
  * **End to end it doesn't help, and at ~33 fps it got worse** (total +14 to +23%; GPU time down, GPU wait up).
    Explanation: context A's early submission woke the GPU while the CPU was still recording the tree. Now the GPU
    starts cold when the frame is submitted. Not measured directly; it fits the data (the wait now exceeds the GPU time).
  * GDI and DXGI: unchanged within noise.

### 7.2 Fix 2 (Blend2D): built and tested, keep or drop is open

* **Code:**
  * `clear_all_impl()` records `bl_d3d12_surface_clear_box()` when direct clears are on, the clip has whole-pixel
    edges, and the open group has no draws.
  * `ClearUnorderedAccessViewUint` is recorded on the clip box between two UAV barriers, using a second, CPU-only
    descriptor heap on the render target.
  * Debug switch `bl_d3d12_surface_set_direct_clears()`, profile counter `direct_clears`, bench workload
    `ui-frame-cleared` with `--direct-clears=0|1`.
* **CPU semantics:** the probe was the source itself. The raster context clears with SRC_COPY of transparent black at
  full alpha (`fullAlphaI`), so global alpha doesn't apply, which is what the draw path already did. An XRGB32 target
  clears to `0xFF000000`, like the draw path.
* **Tests:** new `d3d12_surface` section, 11 scenes on PRGB32 plus 6 on XRGB32. In every scene the direct and drawn
  clears are byte identical, the CPU difference is at most 2, and the direct clear count is as expected (clears between
  draws, under a fractional clip, or under an empty clip stay draws).
  * Mutations: a wrong XRGB32 value (8,276 px differ), and direct clears over open draws (caught by `d3d12_context`'s
    "clip" scene).
  * All flag-ON suites pass. newui suites as in 7.1.
* **Effect:** one draw fewer per frame in newui (manyrows 379 → 378, sketch 65 → 64); batches, groups and fine tiles are
  unchanged.
  * **newui at a real 60 fps:** GPU time manyrows −4.4% / −3.1%, sketch +4.4% / +2.8%; total and UI thread flat.
    **Below the 5% bar.**
  * **Bench `ui-frame-cleared`:** 0.218 → 0.207 ms GPU in every round where the clock stayed steady (−5.0%, 11 µs);
    wall time unchanged. Exactly at the bar.
* **Recommendation: drop fix 2.** It is a real, correct saving of one draw, but it shows on no real frame. The only
  number that reaches the bar is an 11 µs synthetic one, and it adds a second path to the same pixels.
* **Decision 2026-12-14: dropped** ("drop the direct clear, fix 1 confirmed"). Removed: the `clear_all_impl()` branch,
  `bl_d3d12_surface_clear_box()`, `bl_d3d12_surface_set_direct_clears()`, the `clear_count` / `direct_clears` counters,
  the target's CPU-only descriptor heap, the bench's `--direct-clears` option and CSV columns, and the
  `d3d12_surface` "Direct clears" test. The bench keeps `ui-frame-cleared` (newui's frame shape, used by 6.18). After
  the removal all flag-ON suites pass (runner, `bl_test_context_d3d12` 18/0/0, device, simple, jit, mt).
* **Fix 1 confirmed 2026-12-14.**
