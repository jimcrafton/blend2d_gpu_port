# Design proposal: clip boxes with fractional edges (task 6.14)

Status: **done, confirmed 2026-12-13** (built with all four recommendations; box-fill limit 1 accepted instead of the proposed 0; results in section 9). Proposed 2026-12-13 from the audit (`docs/audit-missing-features.md`, section 2).
Sections 1-8 are the proposal as approved; section 9 records what was built and measured.

## 1. What is missing

`clip_to_rect()` on the D3D12 context accepts only boxes whose device-space edges are within 1/512 px of an integer.
Anything else returns `BL_ERROR_NOT_IMPLEMENTED` and leaves the clip unchanged (`d3d12context.cpp`
`clip_to_device_box()`), so the draws that follow are not clipped at all.

Two kinds of call hit this:

* a fractional rect, `clip_to_rect(10.5, ...)`;
* a whole-pixel rect under a non-integer scale. A DPI factor of 1.25 or 1.5, applied as a transform before newui
  clips to a dirty rect or a control, is enough.

newui doesn't hit it today because it clips to whole-pixel dirty rects with no scale. It will as soon as it does DPI
scaling through the transform.

A rotated clip rect is not part of this task. Both contexts clip to its bounding box (`map_box`), and Blend2D has no
path clipping.

## 2. How the CPU does it (read and measured)

The audit's note "edge coverage scaled" was wrong. The CPU does not multiply coverages.

* **The geometry is clipped.** `clip_to_final_box()` (`rastercontext.cpp:2171`) stores the box in 24.8 fixed point and
  sets `BL_CLIP_MODE_UNALIGNED_RECT`. The edge builder then clips every edge against that box:
  * parts above or below the box are dropped;
  * parts left or right of it become vertical edges on the box side.

  So a pixel's coverage is the **area of shape ∩ box ∩ pixel**. Box fills, `fill_all` and blits
  (`fill_clipped_box_u`) give the same result for their rectangle.
* **The edges are quantized to 1/256 px by truncation.** In the probe (`fill_all`, `fill_rect` and `fill_path` all
  agree), these are the clip's left edge `x0` and the coverage of pixel column 10:

  | `x0` | `x0` x 256 | Column 10 coverage |
  |---|---|---|
  | 10.0039 | 2560.998 | 255 (aligned) |
  | 10.004 | 2561.02 | 254 |
  | 10.25 | | 191 |
  | 10.3 | | 179 |
  | 10.5 | | 127 |
  | 10.75 | | 63 |
  | 10.999 | | 0 (1/256 of coverage shows as 0) |

  A box counts as aligned when all four truncated edges are whole pixels.
* **Shape edge and clip edge in the same pixel.** A clip from 10.3 with a rect from 10.6: the CPU writes 102 in pixel
  10, which is the area 0.4. Multiplying the two coverages (0.7 x 0.4) would give 71.

## 3. Options

| | How | Matches the CPU | Cost |
|---|---|---|---|
| **A (recommended)** | The fine pass integrates over **pixel ∩ clip box** instead of the whole pixel | Yes: the same area as clipping the edges | A few ALU ops per pixel, only for draws with a fractional clip (uniform branch). No change to segments, binning or reservations |
| B | Multiply the shape's coverage by the clip's coverage of the pixel | No: off by up to ~64 levels where a shape edge shares a pixel with the clip edge (71 vs 102 above) | Smallest |
| C | Clip the segments in the flatten pass, as the CPU's edge builder does | Yes | Up to 3 pieces per segment: segment and bin-entry reservations change, more binning work for every such draw |

**Why A gives the same result as C.** The fine pass already computes, per pixel, the integral of the winding over the
pixel square. It adds up three linear terms:

* the tile's backdrop (the winding at its top-left corner);
* the crossings of the tile's left edge, each applied below its height;
* the area to the right of every piece in the tile.

Clipping edges against a box does not change the winding at any point inside the box. So integrating the same terms
over the rectangle pixel ∩ box gives the area C would give, with less work:

* the backdrop is scaled by the clipped width x height;
* a crossing applies over the clipped height below it, times the clipped width;
* a piece's rows are limited to the clipped y range, and its "right of x" fraction is measured within the clipped x
  range.

Only pixels on the clip's edge rows and columns have a clipped rectangle smaller than 1x1; every other pixel computes
exactly what it does today. The fill rule is applied to the integrated value afterwards, as now; the CPU applies it the
same way to its cells of clipped edges.

## 4. Changes

* **Context state** (`d3d12context_p.h`, `d3d12context.cpp`):
  * Keep the clip as a device-space `BLBox` quantized like the CPU (`trunc(v * 256) / 256`), next to the integer
    `clip_box`. The integer box becomes the outer pixel box: floor of x0/y0, ceil of x1/y1.
  * `clip_to_device_box()` intersects the fractional boxes and recomputes the integer one. The 1/512 snap tolerance is
    replaced by the CPU's truncation rule, so a box is aligned exactly when the CPU says it is.
  * `save()`, `restore()` and `restore_clipping()` carry the fractional box as well.
  * An empty intersection is still a valid clip that hides everything. NaN edges fail the snap today and return
    `NOT_IMPLEMENTED`; the CPU's intersection test fails on them and the clip hides everything. I'll match the CPU,
    and the tests check it.
* **Draw record** (`d3d12merge.cpp`, `merged.hlsl`): dword 13 (byte 52, unused today; the record stays 64 bytes) holds
  the four edge fractions in 1/256 px, one byte each:
  * `x0` and `y0` store how far the edge lies inside its pixel;
  * `x1` and `y1` store how far the edge lies short of the outer pixel edge.

  0 in all four means aligned: the fine pass skips the new code with a uniform branch.
* **Fine pass** (`merged.hlsl` `fine()`, `rastercommon.hlsl` `accumulate_tile()`): for a pixel on an edge row or column
  of a fractional clip, run the integration over pixel ∩ box from section 3. That means a second variant of
  `accumulate_tile` with the clipped rectangle as parameters, selected per draw; the aligned path keeps its current
  code. The tile box (`draw_tile_box`) and the tile and pixel clip tests use the outer integer box, as today.
* **Nothing else changes:**
  * flatten, binning and the segment and entry reservations stay as they are;
  * text, strokes, patterns, gradients, blits and blend modes need nothing, because they all reach the fine pass as
    segments.

## 5. Tests

* **New section in `d3d12context_test.cpp`** ("Clipping: fractional edges"). Every case compares with the CPU through
  the public API.
  * **Edge positions:** each of the four edges at 1/256, 1/4, 0.3, 1/2, 3/4 and 255/256, and the truncation boundary
    (10.0039 aligned, 10.004 not).
  * **Small boxes:** a box narrower than one pixel (both edges in the same pixel) and a box smaller than one pixel in
    both directions.
  * **Geometry:** `fill_all`, `fill_rect`, `clear_all`, an antialiased path with a shape edge in the clip-edge pixel
    (the 10.3 / 10.6 case), non-zero with winding 2, even-odd, a stroke, text, a pattern blit with global alpha, and
    one blend-mode draw (MULTIPLY).
  * **Clip state:** nested intersections of fractional and integer boxes, `save()` / `restore()`,
    `restore_clipping()`, and an empty intersection.
  * **The DPI case:** `scale(1.25)`, then `clip_to_rect(BLRectI(...))` and a UI-like scene.
  * **Limits:** 0 levels on box fills and `fill_all` (the same arithmetic, expected exact; measured before it is
    accepted), and the existing fill limit of 5 on antialiased geometry. If anything needs more, I'll show you the
    numbers first.
* The "Unsupported operations" test stops expecting `NOT_IMPLEMENTED` for `clip_to_rect(0.5, ...)`.
* **Merging:** draws with different fractional clips in one group, compared against a flush after each draw. Expected 0.
* **Mutation check:** drop the clipped backdrop scaling, and confirm the new section fails.
* **Suites:**
  * `bl_test_runner` with the flag ON and OFF;
  * `bl_test_context_d3d12` (unchanged count expected: the upstream harness doesn't clip);
  * `bl_test_d3d12_device`, `bl_test_context_simple`, `bl_test_context_jit` and `bl_test_context_mt`.

## 6. Bench

* **Before/after in one session**, 3 runs each, on all workloads. Aligned clips must not slow down: the new code sits
  behind a per-draw uniform branch.
* **New workload `ui-frame-dpi`:** the ui-frame scene drawn under `scale(1.25)`. Its 30 list rows are clipped to
  whole-pixel rects that become fractional at that scale (row 1 ends at 99 x 1.25 = 123.75). It gives the cost of
  fractional clips in the DPI case, plus a CPU comparison.

## 7. Size and order

S-M, about 1.5 days:

* host state, quantization and the draw record (0.25);
* shader (0.5);
* tests (0.5);
* bench and documents (0.25).

Order: host and shader with the edge-position tests first, then the geometry, state and DPI tests, then the bench.

## 8. Decisions for you

1. **Option A:** integrate over pixel ∩ clip box in the fine pass (recommended). The alternatives are B (coverage
   multiply: simpler, but up to ~64 levels off where edges share a pixel) or C (clip segments in flatten: same result
   as A, more work).
2. **Quantize clip edges like the CPU** (truncate to 1/256 px, aligned exactly when the CPU says so), replacing today's
   1/512 rounding (recommended).
3. **Limits:** 0 levels for box fills and `fill_all`, and the existing 5 for antialiased geometry, both measured before
   you accept them.
4. **New bench workload `ui-frame-dpi`** (recommended).

## 9. Built and measured (2026-12-13)

Approved with all four recommendations ("yes, build 6.14 with all four recommendations").

**Code.**

* `d3d12contextimpl_p.h`, `d3d12context.cpp`: the clip is kept as `clip_box_d`, the exact device-space intersection,
  as the CPU keeps `final_clip_box_d`. `update_clip()` derives two things from it, both by the CPU's 24.8 truncation:
  * `clip_box`, the pixels the clip touches;
  * `clip_frac`, the four edge fractions in 1/256 px.

  `save()`, `restore()` and `restore_clipping()` carry all three. NaN edges give an empty clip, like the CPU. The 1/512
  snap and the `NOT_IMPLEMENTED` return are gone.
* `d3d12raster_p.h` / `d3d12merge.cpp`: `BLD3D12RasterParams::clip_frac` goes into dword 13 of the draw record (the
  record is still 64 bytes). The fraction of an edge clamped to the target is dropped.
* `merged.hlsl` / `rastercommon.hlsl`: `accumulate_tile_clipped()` integrates over pixel ∩ box. It is selected per draw
  with a uniform branch on `clip_frac != 0`. With the whole pixel, its expressions are those of `accumulate_tile()`.

**A difference in the CPU found by the tests.** It is not changed, since the code is upstream Blend2D.
`fill_rect(BLRectI)` and `blit_image(BLPointI)` without a scale take an integer fast path (`fillUnclippedRectI`,
`translateAndClipRectToFillI`). That path clips to the pixel box and ignores the fractional edges, while the same rect
given as `BLRect`, or any draw under a scale, honours them. The D3D12 context honours the edges for every draw. The
tests give rects as `BLRect` and blits at fractional positions, so both contexts take the clipping path.

**Tests.** A new section in `d3d12context_test.cpp`, "Clipping: fractional edges (Task 6.14)":

| Case | Max diff | Limit |
|---|---|---|
| Each edge at 1/256, 1/4, 0.3, 1/2, 3/4, 255/256 and both sides of the truncation (0.0039 / 0.004): `fill_all`, `fill_rect`, `clear_all` | 1 (translucent `fill_all`), 0 otherwise | 1 |
| Boxes narrower than a pixel, and smaller than a pixel both ways | 0 | 1 |
| Solid box with global alpha and MULTIPLY | 1 | 1 |
| Pattern box, then a blit at a fractional position with SCREEN | 1 | 2 (the blit limit) |
| Shape edge in the clip-edge pixel (clip 10.3, rect 10.6) | 1 | 5 |
| Non-zero winding 2, even-odd, stroke | 3 | 5 |
| Text | 2 | 4 |
| Nesting, save/restore, `restore_clipping`, empty, NaN | 0 | 1 |
| DPI: whole-pixel row clips under `scale(1.25)` with text and shapes | 2 | 5 |
| Merged group of 12 different fractional clips against one flush per draw | 0 | 0 |

**The box limit is 1, not the proposed 0.** The CPU fills boxes and `fill_all` through its box pipeline
(`fill_clipped_box_u`). Its masks on the partly covered edge rows and columns round differently from the area
rasterizer: with a translucent source, a whole edge row or column can be 1 level off (199 pixels in one case). Opaque
fills are exact.

Mutation check: without the backdrop scaling the section fails (max diff 157). It was restored, and grep confirms.

Tests that expected `NOT_IMPLEMENTED` were updated: the "Unsupported operations" case in `d3d12context_test.cpp`, and
`bl_test_d3d12_device.cpp`.

**Suites.**

* `bl_test_runner` passes with the flag ON and OFF.
* `bl_test_context_d3d12` passes 18/0/0.
* `bl_test_d3d12_device`, `bl_test_context_simple`, `bl_test_context_jit` and `bl_test_context_mt` pass.

**Bench.** `docs/bench/task-6.14-run1..6.csv`, with the baseline in `task-6.14-baseline-run1..6.csv`.

* **A/B in one session.** A is this build; B is a temporary build whose fine pass always takes the whole-pixel path.
  6 interleaved rounds each, `--frames=60 --warmup=10`.
  * Raster time of the 16 workloads with aligned clips: +0.4% to +1.4% (median of 6), under the 2% threshold. Single
    rounds vary by up to ±5%.
  * Frame times were noisy in this session: one round showed circles-small at +50% with the same raster time.
* **`ui-frame-dpi`.** ui-frame at 125%, 1600x1000, 233 draws, with the list-row clips fractional.

  | Measure | Value |
  |---|---|
  | CPU | 1.50 ms |
  | GPU frame | 0.56 ms (2.7x) |
  | GPU time | 0.24 ms |
  | max diff | 32 (ui-frame: 29; text edges) |

  Its raster pass is 4.2% slower than baseline B, which doesn't clip the fractional edges correctly. That 4.2% is
  the cost of the clipped path.
