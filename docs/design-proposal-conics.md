# Design proposal: explicit conics in paths, and the A8 target error code (task 6.13)

Status: **done, confirmed 2026-12-13** (built with all four recommendations; results in section 9).
Comes from the audit (`docs/audit-missing-features.md`, row 6.13). Sections 1-8 are the proposal as approved.

## 1. What is missing

* **Conics.** A path that holds a conic segment, written by `BLPath::conic_to(p1, p2, w)` as `[CONIC, WEIGHT, ON]`,
  is refused by the D3D12 context. `build_records()` in `d3d12flatten.cpp:211` returns `BL_ERROR_NOT_IMPLEMENTED`, and
  nothing is drawn.
* **A8 targets.** `begin()` on an A8 image fails with `BL_ERROR_INVALID_VALUE` (`d3d12readback.cpp:70`). The audit
  proposed returning `BL_ERROR_NOT_IMPLEMENTED` instead. The format is valid, the backend just doesn't support it.
  Drawing into A8 is not part of this task.

Blend2D's own geometry never writes conics. The arc builder's appender (`path_p.h:319`) turns its final conic into a
cubic, so pies, chords, `arc_to` and `elliptic_arc_to` already work. Only a direct call to `conic_to()` produces one.
The one known user is the newui sketch demo, which reads saved paths back with `conic_to()`
(`demos/sketch/sketchbin.cpp:357`).

## 2. What the CPU does (read and measured)

The audit's row said conics are "supported natively by the edge builder". That was wrong. The CPU doesn't support
conics either: it **draws every conic as the quad with the same three points and ignores the weight**.

* **Fill.** `EdgeBuilder::conic_to()` (`raster/edgebuilder_p.h:1898`) reads only the control point and the end point
  (`next_conic_to()`, line 267). It splits the curve with `split_conic_to_spline()`, which uses the quad's
  coefficients, and flattens it with `FlattenMonoConic`. That class is a quad flattener with no weight anywhere in it.
  The probe confirms this: the fill of a conic matches the fill of the quad exactly for every weight tried.

  | Weight `w` | CPU conic vs CPU quad | CPU conic vs the true conic (4000-point polyline) |
  |---|---|---|
  | 0.25 | 0 (identical) | 255, 9343 px |
  | 0.5 | 0 | 255, 5073 px |
  | 0.7071 (quarter circle) | 0 | 255, 2708 px |
  | 1.0 (a conic with w=1 is the quad) | 0 | 27, 424 px (just the polyline vs the CPU's flattening) |
  | 2.0 | 0 | 255, 4285 px |
  | 4.0 | 0 | 255, 6647 px |

  Segments after a conic draw normally. The leftover `ON` becomes a zero-length line.
* **Stroke.** The stroker (`core/pathstroke.cpp:459`) has no conic case. It stops the figure there, and
  `stroke_path()` returns `BL_ERROR_INVALID_GEOMETRY`. Nothing is drawn, not even the line before the conic.
  `BLPath::add_stroked_path()` returns the same error.
* **Transform.** `BLPath::transform()` and `add_transformed_path()` map the weight's pair `(w, NaN)` like a point, so
  the weight becomes NaN. The D3D12 context transforms every path this way before drawing
  (`d3d12context.cpp:879`), so the weight is gone before the flattener sees it.
* **Upstream's own note.** `path_p.h:336` says "TODO [Conic]: Use this instead of cubic approximation". The public
  `conic_to()` in `path.h` has no documentation comment. Conics look unfinished upstream.

These are upstream limits, not D3D12 bugs. Like the earlier CPU findings, I would record them and leave them as they
are.

## 3. Options

| | What the GPU draws | Matches the CPU | Cost |
|---|---|---|---|
| **A (recommended)** | The conic's quad, ignoring the weight, like the CPU | Yes, same as any quad fill | XS: one `case` in `build_records()` that writes a quad record. No shader, record-format or reservation change |
| B | The true conic: the host subdivides it into 2^k quads (Skia's `chopIntoQuadsPOW2` error bound, k up to 5) | No. Up to 255 levels off, over thousands of pixels, for any w other than 1 | S-M. The weight has to be read from the caller's path, because the transform destroys it. Reservations grow by up to 32 records per conic. Tests need a CPU reference made of the same quads, because the CPU's own conic can't be the reference |
| C | Keep refusing it | n/a | None |

**Why A.** Throughout this project the CPU context has been the reference. With A, a path draws the same on both
backends, and the differential tests mean what they say. The weight is ignored by the CPU's fill, lost by
`BLPath::transform`, and rejected by the stroker, so B would make one path draw differently on CPU and GPU. It would
also pick a meaning upstream hasn't settled. If upstream finishes conics, B becomes the follow-up, and its design is
above.

**How this differs from 6.14.** In 6.14 I recommended not copying the CPU's integer-rect fast path. There the CPU
contradicts itself: the same rect given as `BLRect` honours the clip. Here the CPU is consistent: every conic fill
draws as its quad.

## 4. Design for option A

* **`build_records()` (`d3d12flatten.cpp`).** A conic must be the complete `[CONIC, WEIGHT, ON]`. The control and end
  points must be finite. Otherwise the function returns `BL_ERROR_INVALID_GEOMETRY`, as for a broken quad or cubic. The
  weight's value is not read, because it may be NaN after a transform. The conic becomes one
  `BL_D3D12_FLATTEN_RECORD_QUAD` record from the current point, the control point and the end point. Then `i += 2`.
* **Nothing else changes.** A conic takes three commands and writes one record, so the per-command reservation
  (`size + 1` records) still holds. The segment bound and variation sums already handle quad records. `path_bbox()`
  already skips the weight vertex, because that vertex is never finite.
* **Stroke.** Nothing to do. The D3D12 context strokes with the CPU stroker, so `stroke_path()` on a conic already
  returns `BL_ERROR_INVALID_GEOMETRY`, like the CPU. A test will confirm it.
* **Documentation.** Update the comment of `bl_d3d12_flatten_upload_records()` in `d3d12flatten_p.h:55`. Correct the
  conic lines in the audit (lines 15-16 and the table row), as was done for fractional clips.

## 5. The A8 target error code

*(Update: A8 targets are implemented since Task 6.19, `begin()` accepts them.)*

`bl_d3d12_render_target_init()` would return `BL_ERROR_NOT_IMPLEMENTED` for `BL_FORMAT_A8` and keep
`BL_ERROR_INVALID_VALUE` for `BL_FORMAT_NONE` and out-of-range values. This one check serves every caller:
`begin(image)`, `begin(surface)` through `BLD3D12Surface`, and `resize`. The upload check in `d3d12surface.cpp:480`
covers a different case, copying an A8 image into a PRGB32 surface, and stays `INVALID_VALUE`, which is right there.

Tests to change:
* `d3d12readback_test.cpp:138` now expects `NOT_IMPLEMENTED` for A8 and keeps `INVALID_VALUE` for `BL_FORMAT_NONE`.
* `d3d12context_test.cpp` gains a check that `begin()` on an A8 image returns `NOT_IMPLEMENTED`.

## 6. Tests

* **`d3d12flatten_test.cpp`:**
  * A conic produces exactly the records of the same quad.
  * A broken conic returns `INVALID_GEOMETRY`. The broken forms tested are a missing `WEIGHT`, a truncated sequence
    and a non-finite control point.
  * The old `NOT_IMPLEMENTED` case at line 422 becomes an `INVALID_GEOMETRY` case. Its command order is wrong.
* **`d3d12context_test.cpp`, new section "Conics (Task 6.13)"**, D3D12 against the CPU:
  * Fill a conic for w in {0.25, 0.7071, 1, 2, 4}.
  * Under a rotate/scale transform.
  * Non-zero and even-odd fill rules.
  * Conics mixed with lines, quads and cubics in one path.
  * A conic partly outside the target.
  * `fill_geometry(BL_GEOMETRY_TYPE_PATH)`.
  * `fill_path` with an origin.
  * A merged group compared with a flush after each draw.

  Limit: the existing AA path tolerance. The draws are quad fills, so I expect what the quad tests show today (0-2). I
  will measure and report it.
* **Stroke:** `stroke_path()` on a path with a conic returns `INVALID_GEOMETRY` on both contexts and draws nothing.
* **Mutation check:** write the conic's quad with the control point swapped for the end point. The new section must
  fail.
* **Suites:** `bl_test_runner` (flag ON and OFF), `bl_test_context_d3d12`, `bl_test_d3d12_device`, and
  `bl_test_context_simple`/`jit`/`mt`.

## 7. Bench

No new workload, because no consumer draws conics. Option A adds one `case` to the host's command switch and leaves the
GPU untouched. One standard bench run will be compared against the 6.14 runs to show nothing moved. That is 3 runs,
saved as `docs/bench/task-6.13-run1..3.csv`.

## 8. Decisions

1. **Option A:** draw a conic as its quad, ignoring the weight, like the CPU. B (true conics) stays written down as
   the follow-up for when upstream finishes conics.
2. **A8 targets:** return `BL_ERROR_NOT_IMPLEMENTED` from the render-target check (section 5).
3. **Record the upstream gaps, don't work around them:** the CPU ignores the weight, the stroker rejects conics, and
   `BLPath::transform` turns the weight into NaN.
4. **Bench:** 3 standard runs for regression only, no new workload.

## 9. Results (built 2026-12-13)

Approved with "yes, build 6.13 with all four recommendations".

**Code**
* `d3d12flatten.cpp` `build_records()`: a conic must be the complete `[CONIC, WEIGHT, ON]` with a finite control and
  end point, otherwise the function returns `INVALID_GEOMETRY`. It becomes one quad record, and the weight is never
  read.
* `d3d12flatten_p.h`: the doc comment is updated.
* `d3d12readback.cpp` `bl_d3d12_render_target_init()`: `BL_FORMAT_A8` returns `NOT_IMPLEMENTED`. `BL_FORMAT_NONE`
  and unknown formats still return `INVALID_VALUE`.
* No shader, record-format or reservation change.

**Tests**

| Check | Result |
|---|---|
| Host records of conic paths (w 0.25, 0.7071, 1, 4 and NaN, as after a transform) vs the same quads | identical records, segment bounds and variation |
| GPU segments of a conic vs its quad | identical (sorted) |
| Broken conics (missing `WEIGHT`, wrong order, no current point, non-finite control or end point) | `INVALID_GEOMETRY` |
| Conic fills vs the CPU, w 0.25..4 | max 3 (limit 5) |
| Transformed (rotate, scale), non-zero and even-odd | max 2 |
| Mixed segments, partly outside the target, `fill_geometry(PATH)`, `fill_path` with origin | max 3 |
| D3D12 conic (w=3) vs D3D12 quad | 0 |
| Merged group vs a flush after each draw | 0 |
| `stroke_path()` on a conic | `INVALID_GEOMETRY` on both contexts, images identical |
| `begin()` on an A8 image | `NOT_IMPLEMENTED` |
| `bl_d3d12_render_target_init()` with A8 / NONE | `NOT_IMPLEMENTED` / `INVALID_VALUE` |

* **Mutation check:** with the control and end points swapped in the quad record, the section fails (max diff 157).
  The code was restored, and grep confirms no marker is left.
* **Suites:** all pass.
  * Flag ON: `bl_test_runner`, `bl_test_context_d3d12` (18/0/0), `bl_test_d3d12_device`, and
    `bl_test_context_simple`/`jit` (324)/`mt`.
  * Flag OFF: `bl_test_runner`.

**Bench**
* **Standard runs:** `docs/bench/task-6.13-run1..3.csv`. Segment counts and max diffs are the same as in the 6.14 runs
  on every workload. Against those runs, glyph-paths recording looked 14% slower.
* **Same-session A/B to check that:** 6 interleaved rounds of this build against a temporary baseline whose conic
  case refused as before. It was built with the Edit tool and restored, and grep confirms no marker is left.
  * glyph-paths recording: 0.555-0.572 ms with this build; the baseline runs from 0.556 to 1.005 ms.
  * The difference against the 6.14 runs was noise.
  * Medians of every workload are within ±3%. The larger gaps (circles-small, rects-fractional) favour the new build
    and come from noise spikes in the baseline's runs.
  * The A/B CSVs stay in the scratchpad, not in the repository.
