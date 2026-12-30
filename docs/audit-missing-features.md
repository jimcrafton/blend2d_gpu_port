# Audit: what the D3D12 backend still can't do (2026-12-13)

Requested after Task 6.11 ("propose the audit of what's still missing", then "close 6.2 and 6.3 and run the audit").
Scope: everything a caller of the D3D12 context or surface gets refused, everything that is accepted but differs from
the CPU context, and the deferred tracker rows (5.1-5.3, 6.1, 6.4) with two measurements. No code was changed; the
probes were throwaway programs in the scratchpad, linked against the Release build of 2026-12-13.

## 1. Summary

* Of the context's function table only `fill_mask` (6 entries) is a stub. Everything else is implemented, with five
  kinds of input refused: **blend modes after PLUS**, **clip boxes with fractional edges**, **explicit conics**,
  **A8 images** (as blit / pattern source and as target) and **targets larger than 16384 pixels**.
  *(Update after Task 6.15: `fill_mask` is implemented within the CPU's scope and A8 images work as blit and pattern
  sources. Every entry of the function table now has an implementation; A8 targets and large targets remain refused.)*
  *(Update after Task 6.19: A8 targets work too, only large targets remain refused.)*
* The gap newui is most exposed to is **blend modes**: its style system passes any `CompositingFlag` to
  `set_comp_op()` (controls, shapes, overlay, underlay) and the sketch demo blends layers with all of them.
* **Arcs are fine.** Pies, chords, `stroke_arc`, `arc_to` and SVG `elliptic_arc_to` all work: Blend2D's own arc
  builder writes its final conic as a cubic. Only a conic added with `BLPath::conic_to()` was refused. Corrected
  2026-12-13 (Task 6.13): the CPU draws such a conic as its quad and ignores the weight. The D3D12 context does the
  same since 6.13, see `docs/design-proposal-conics.md`.
* **Async compute (5.1-5.3) has almost nothing left to overlap:** the UI frames are one group of merged draws; the
  largest window, on a synthetic 2000-draw frame, is at most 0.11 ms before fence costs.
* **The CPU stroker** takes about half of the recording time on stroke-heavy workloads (buttons, large-strokes) and
  under 1% on ui-frame.

## 2. Refused operations

Probe: each operation on a D3D12 context (image based begin, PRGB32 400x300, flatten tolerance 0.01) and on the CPU
context. "Size" is a rough estimate of the work: S (a day or less), M (a few days), L (a week or more).

| Gap | Result | Where it's refused | CPU context | newui uses it | Size | Recommendation |
|---|---|---|---|---|---|---|
| Blend modes after PLUS: MINUS, MODULATE, MULTIPLY, SCREEN, OVERLAY, DARKEN, LIGHTEN, COLOR_DODGE, COLOR_BURN, LINEAR_BURN, LINEAR_LIGHT, PIN_LIGHT, HARD_LIGHT, SOFT_LIGHT, DIFFERENCE, EXCLUSION (16) | `NOT_IMPLEMENTED` from the draw | `d3d12context.cpp:819` (`render_geometry`), `d3d12merge.cpp:184`, limit `BL_D3D12_COMP_OP_LAST_SUPPORTED = BL_COMP_OP_PLUS` in `d3d12composition_p.h:21` | all supported | yes: `toBLCompOp(style().compositingOp())` in `src/controls.cpp` (4x), `src/shapes.cpp` (3x), `src/overlay.cpp`, `src/underlay.cpp`, `include/newui/viewstyle.h` (2x); sketch demo layer blends (`demos/sketch/sketchobject.cpp`) | M | **do next** |
| Clip box with fractional edges (`clip_to_rect(10.5, ...)`, or a whole-pixel rect under a non-integer scale) | `NOT_IMPLEMENTED`, clip unchanged | `d3d12context.cpp:1575` (`clip_to_device_box`, snap tolerance 1/512 px) | supported (`BL_CLIP_MODE_UNALIGNED_RECT`: edges clipped to the box in 24.8 fixed point, so coverage is the area of shape ∩ box; corrected 2026-12-13, see `docs/design-proposal-fractional-clips.md`), `rastercontext.cpp:2171` | not today (whole-pixel dirty rects); would be hit as soon as a DPI scale is applied as a transform before clipping | S-M | later, or with DPI work |
| Explicit conic segments (`BLPath::conic_to()`) | `NOT_IMPLEMENTED` from the fill | `d3d12flatten.cpp:211` | drawn as the quad of its points, weight ignored (`EdgeBuilder::conic_to()`); the stroker returns `INVALID_GEOMETRY`; corrected 2026-12-13, the audit said "supported natively", see `docs/design-proposal-conics.md` | sketch demo only (`demos/sketch/sketchbin.cpp:359`) | S | do soon (small) |
| `fill_mask` (all 6 entries) | `NOT_IMPLEMENTED` (**done in Task 6.15**, within the CPU's scope) | `d3d12context.cpp:1731-1737` (`not_implemented_impl`) | only A8 at a pixel-aligned origin under a translation, the rest `NOT_IMPLEMENTED` (measured in 6.15) | no | M | later, with A8 sources |
| A8 image as blit or pattern source | `NOT_IMPLEMENTED` (**done in Task 6.15**) | `d3d12context.cpp:303`, `d3d12raster.cpp:59` | supported | no | S (once `fill_mask` reads A8) | later, with `fill_mask` |
| A8 target | `INVALID_VALUE` at `begin()` (should be `NOT_IMPLEMENTED`; changed to `NOT_IMPLEMENTED` in Task 6.13; implemented in Task 6.19) | `d3d12readback.cpp:70` | supported | no | M | leave out; fix the error code (XS) |
| Target wider or taller than 16384 px | `INVALID_VALUE` at `begin()` | `d3d12readback.cpp:68` (`kMaxTextureSize`, the D3D12 texture limit) | supported | no | L (tiling the target) | leave out, document |
| Device without Shader Model 6.0 or wave operations | `NOT_IMPLEMENTED` at device creation | `d3d12device.cpp:43, 48` | n/a | n/a | - | by design |

Not gaps, checked: pies, chords, `stroke_arc`, ellipses, `arc_to`, `elliptic_arc_to` (diff 2-4 vs CPU); dashed
strokes (the CPU stroker does them, diff 0); pattern quality nearest under rotation (diff 0); gradient quality
nearest (diff 0); XRGB32 targets (see 3). Bicubic pattern quality doesn't exist in this Blend2D version
(`BL_PATTERN_QUALITY_MAX_VALUE = BILINEAR`), so the check at `d3d12context.cpp:309` can never fire. Rotated clip
rects are a bounding box in both contexts (`map_box` in `rastercontext.cpp:2212`; Blend2D has no path clipping).

## 3. Accepted, but not identical to the CPU context

| Difference | Size | Source |
|---|---|---|
| Antialiasing rounding: fills differ by up to 5 levels, strokes up to 7 (`bl_test_context_d3d12` limits) | rasterizer arithmetic, not a bug | Task 4.2, plan.md |
| Flattening: the GPU flattener differs from the CPU one. At flatten tolerance 0.01 workloads are within 4 levels; at the default 0.2 the bench shows 10-35 on curved workloads (probe: ui-frame 29, large-strokes 35) | both within tolerance, different errors | plan.md (6.9) |
| `set_flatten_mode(RECURSIVE)` is accepted and stored but the GPU flattener has one mode | no visible effect in the probe | `d3d12context.cpp:1412` |
| Text is not byte-identical (glyph cache records, accepted in 6.10) | small | Task 6.10 |
| Image sampling: texel-boundary ties under rational scales can pick the neighbouring texel; bilinear within 3 levels | rare pixels | Task 6.8a/b |
| Gradients: radial / conic within 2 levels; singular pixels at a focal point on the border | rare pixels | Task 6.8c |
| Heavy-overlap scenes vary by 1 level between runs (atomic order) | 1 level | Task 6.9b-1 |
| **XRGB32 targets:** the GPU writes 0xFF into the unused byte, the CPU leaves the premultiplied alpha there (00 after `clear_all`, 80 after a half-transparent fill); the RGB values agree within the usual rounding | harmless by Blend2D's definition ("alpha ignored"), visible to a consumer that reads the byte anyway | probe |
| Capacity overflows are reported by the next `flush()` as `OUT_OF_MEMORY` with a partial picture; failures found after submission are reported by the next `flush()` | by design | Tasks 4.1, 5.0 |

Note on XRGB32 for newui: its root target and DXGI present surface are XRGB32 (`src/rootview.cpp:259`,
`include/newui/dxgipresentsurface.h:82`), while a `BLD3D12Surface` is always PRGB32. A swap chain presenting the
surface should ignore alpha (`DXGI_ALPHA_MODE_IGNORE`); the RGB results are the same.

## 4. Deferred rows, measured

### 4.1 Async compute (5.1-5.3)

Groups of merged draws per frame and GPU pass times (100 frames after 10 warm-up, profiled). *Window* is an upper bound
of what a second queue could hide: group k's raster pass overlapped with group k+1's flatten and binning, for every
consecutive pair in a frame (`(groups - 1) x min(raster, flatten + bin)` of an average group), before the cost of the
cross-queue fences.

| Workload | groups | GPU ms | flatten | bin | raster | window ms |
|---|---|---|---|---|---|---|
| rects-aligned | 4 | 0.200 | 0.035 | 0.082 | 0.075 | 0.056 |
| rects-fractional | 4 | 0.190 | 0.034 | 0.078 | 0.069 | 0.052 |
| circles-small | 4 | 0.241 | 0.037 | 0.082 | 0.113 | 0.085 |
| glyph-paths | 8 | 0.356 | 0.091 | 0.124 | 0.126 | 0.110 |
| buttons | 4 | 0.262 | 0.054 | 0.087 | 0.113 | 0.084 |
| gradient-buttons | 2 | 0.170 | 0.020 | 0.063 | 0.084 | 0.041 |
| text-labels | 2 | 0.346 | 0.165 | 0.068 | 0.110 | 0.055 |
| text-paragraph | 1 | 0.357 | 0.192 | 0.059 | 0.104 | 0 |
| icons-32 | 2 | 0.148 | 0.016 | 0.062 | 0.066 | 0.033 |
| icons-scaled | 2 | 0.147 | 0.016 | 0.062 | 0.065 | 0.032 |
| panels-256 | 1 | 0.113 | 0.006 | 0.051 | 0.054 | 0 |
| **ui-frame** | **1** | 0.201 | 0.061 | 0.054 | 0.083 | **0** |
| **ui-dirty-row** | **1** | 0.042 | 0.008 | 0.022 | 0.011 | **0** |
| large-paths | 1 | 0.261 | 0.012 | 0.073 | 0.175 | 0 |
| large-strokes | 1 | 0.295 | 0.049 | 0.076 | 0.167 | 0 |

* Every group is its own batch (command list) today: groups = batches in every workload.
* The newui-like frames (ui-frame, ui-dirty-row) are a single group: nothing to overlap.
* The largest window is 0.11 ms of 0.36 ms on 2000 glyph-sized paths, an upper bound that assumes perfect overlap and
  free fences.
* 5.2's purpose (recording frame N+1 while the GPU renders frame N) is already met: since 5.0 every batch's transient
  memory is fence-tagged and submitted without a wait.

**Recommendation:** close 5.1-5.3 as measured: no window for the UI frames, at most ~0.1 ms on synthetic frames with
1000+ draws. Reopen only if a real newui frame shows several groups with long raster passes.

### 4.2 GPU stroker (6.1)

CPU stroker time per frame, measured alone with the strokes the workloads draw (median of 50), against the D3D12
recording time of the same workload (`bl_bench_d3d12`, 200 frames):

| Workload | strokes per frame | CPU stroker ms | recording ms | share | frame ms |
|---|---|---|---|---|---|
| buttons | 400 round rects, 1 px | 0.339 | 0.720 | 47% | 0.838 |
| large-strokes | 20 full-screen 128-curve paths, 3 px | 0.291 | 0.624 | 47% | 1.003 |
| ui-frame | 1 line + 2 round rects, 1 px | 0.002 | 0.259 | <1% | 0.543 |

* Where strokes dominate, the stroker is half of the host's recording time; a GPU stroker would move it to the GPU
  (which is idle at those times) but must reproduce Blend2D's stroker closely (caps, joins, miter limit, dashes, both
  transform orders, the stroke frames of 6.7b) to keep the 7-level stroke limit. Size L.
* A cheaper option for UI scenes: a **stroke cache** in the style of the glyph cache (6.10). Repeated shapes (buttons,
  borders) stroked once in a translation-free frame and reused with the translation added; buttons would stroke one
  round rect instead of 400. Size M.
* newui's ui-frame strokes almost nothing.

**Recommendation:** keep 6.1 deferred. If stroke-heavy newui screens matter, propose the stroke cache first and
measure it.

### 4.3 Row 6.4

6.4 listed clip_to_rect, text, fill_mask, blit_image and comp ops after PLUS. Clip (6.5, aligned boxes), text (6.7)
and blit_image (6.8) are done; what is left is in section 2.

## 5. Proposed tracker changes (for your approval)

| Row | Change |
|---|---|
| 6.4 | Close as split: the remaining refusals become the rows below |
| 6.12 (new) | Blend modes after PLUS (16 modes, byte-close to the CPU) - **recommended next**, M |
| 6.13 (new) | Explicit conics in paths (+ A8 target error code `NOT_IMPLEMENTED`) - S |
| 6.14 (new) | Clip boxes with fractional edges (`BL_CLIP_MODE_UNALIGNED_RECT` semantics) - S-M |
| 6.15 (new) | `fill_mask` and A8 image sources - M |
| 6.1 | Stays Deferred; notes get the stroker measurement and the stroke-cache option |
| 5.1, 5.2, 5.3 | Close as measured (no window for UI frames); the tracker has no "won't do" status, so either Done with that note or Deferred with the note - your choice |

Not proposed: A8 targets and targets over 16384 px (no consumer; large work). *(A8 targets were requested later and
turned out to be a small change, Task 6.19.)*

## 6. Method

1. Every `BL_ERROR_NOT_IMPLEMENTED` and every assignment of the context's function table (`init_virt()` in
   `d3d12context.cpp`) read in the source; the CPU context's handling looked up where they differ.
2. A probe ran 25 operations on both contexts and printed the result codes and the largest channel difference.
3. A second probe ran the bench workloads with profiling for groups and pass times, and timed
   `BLPath::add_stroked_path()` with the workloads' strokes.
4. newui's own sources (392 files, its vendored Blend2D copy excluded) were searched for each gap.
5. Known differences were collected from plan.md section 7 and the design notes.
