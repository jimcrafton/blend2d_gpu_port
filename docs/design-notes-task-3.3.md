# Task 3.3 design notes: `raster.hlsl` + `composition.hlsl`

Status: implemented and verified 2026-10-31. This file records **what changed relative to `plan.md`, why, and which
sources influenced the decisions**, so the reasoning survives beyond the session log.

## 1. Summary of changes relative to the plan

| # | `plan.md` said | What was built | Why |
| :-- | :-- | :-- | :-- |
| 1 | Pass 3 `raster.hlsl` emits an unsigned-byte alpha mask to a temporary texture; Pass 4 `composition.hlsl` is a separate 1-thread-per-pixel dispatch that reads the mask (section 4 table). | **Fused.** `raster.hlsl` computes coverage in registers and composites straight into the render target. `composition.hlsl` is a resource-free include (Porter-Duff library). No mask texture or buffer. | Both reference designs fuse the two stages (section 4). It removes a full-target write + read (about 8 MB each way at 1080p) and the scratch-ring pressure of a mask buffer. The plan's 4-pass table is kept as the logical model only. |
| 2 | Pass 3 reads "the segments matching the tile ID" and computes coverage from them. | An extra **backdrop** stage (3 additional compute entry points: `raster_clear`, `raster_delta`, `raster_scan`) runs before the fine pass, and the fine pass **clips each segment to its tile** before accumulating. | A tile's own segment list is not enough: a segment in tile column 2 changes the winding of every pixel to its right (tile column 5). Without a per-tile starting winding the fill is wrong (this was demonstrated: the first test run produced blank tiles). Section 3 has the derivation. |
| 3 | (implicit) horizontal segments contribute nothing. | Horizontal segments contribute **no area** but **do** change the winding along a tile's left edge (new term in `build_piece`). | Found by test: a rectangle's top and bottom edges carry its winding into the next tile column. See 3.4. |
| 4 | `binning.hlsl` (Task 3.2) treated tiles as half-open: a segment ending exactly on a band or column border was not listed in the next tile. | Binning now treats tiles as **closed boxes** (`floor` instead of `ceil - 1` for the upper bounds, and a segment ending exactly at y = 0 is kept). | Raster needs the tile whose top-left corner a segment touches or enters. With integer vertex coordinates (very common) the half-open rule dropped the left-edge term and made whole tiles wrong. Listing a few extra tiles is harmless (the 3.2 test only forbids tiles farther than 0.01 px away). |
| 5 | Fill rule not specified. | Same arithmetic as Blend2D's reference pipeline (`calc_mask`): non-zero = clamp of \|winding\|, even-odd = triangle wave of period 2, coverage scale 0..256, mask = `(m * 255) >> 8`. | Pixel-exact conformance is the goal (plan section 2.4); this keeps the GPU on the CPU's integer scale. |
| 6 | Porter-Duff "equation trees". | A factor table (Fa, Fb selected from {0, 1, Da, Sa, 1-Da, 1-Sa}) with 8-bit integer math and Blend2D's `div255`. Operators `SRC_OVER` .. `PLUS` (BLCompOp 0..12). The separable blend modes (MULTIPLY etc.) return `BL_ERROR_NOT_IMPLEMENTED`. | Keeps the scope of this task to the Porter-Duff family the plan named; the rest is a later task. |

## 2. Pipeline as implemented

```
flatten.hlsl      segments (a -> b, original direction kept)
binning.hlsl      per-tile lists of segment indexes (closed tiles)
raster.hlsl       raster_clear  zero the per-tile backdrop
                  raster_delta  1 thread / segment: +-1 into the tile right of each tile-top-edge crossing
                  raster_scan   1 group / tile row: inclusive prefix sum (64 tile chunks with carry)
                  raster        1 group / tile, 1 thread / pixel: clip, accumulate, fill rule, composite
composition.hlsl  included by raster.hlsl (bl_composite_masked)
```

Host side: `d3d12raster_p.h/.cpp` (`BLD3D12RasterPipeline`, `bl_d3d12_raster_tiles`) and `d3d12composition_p.h`
(`bl_d3d12_comp_op_supported`). Unit test: `d3d12raster_test.cpp` (`d3d12_raster`, runs inside `bl_test_runner`).

## 3. The winding model (why the backdrop exists and how it stays consistent)

### 3.1 Definition
For a point `(x, y)`:

```
W(x, y) = sum over segments S of dir(S) * [S spans y] * [S is left of x at y]
```

`dir` is +1 for a segment that runs down (b.y > a.y) and -1 for one that runs up. Pixel coverage is the integral of
`W` over the pixel, then the fill rule is applied to that per-pixel value. This is the same order of operations as the
CPU rasterizer (accumulate area, then fold/clamp), so overlapping shapes behave identically.

### 3.2 Decomposition per tile
For a pixel in tile `T` with left edge `L` and top edge `Y0`:

```
W = backdrop(T)                 winding just above the top-left corner of T
  + left-edge crossings         segments that cross the line x = L between Y0 and y  (the "y_edge" term)
  + pieces inside the tile      the part of each segment with x >= L, clipped to the tile's rows
```

This is exact because the winding number of a closed curve only changes when the probe point crosses the curve.
Walking from the top-left corner down the line `x = L` changes `W` only at crossings of that line; walking along
`y = Y0` changes `W` only at crossings of that line (those are the backdrop deltas).

### 3.3 Conventions that make the discrete decisions consistent
Everything uses "a point exactly on a grid line belongs to the right / lower side". The one decision that can disagree
between two shaders is whether a segment passes left or right of a tile corner. It is made by a single function,
`orient()`, evaluated with **identical operands and `precise` arithmetic** by `raster_delta` (which column does the
top-edge crossing bump) and by `raster` (does the left-edge crossing belong to this tile). A segment that passes
exactly through a corner is resolved by the sign of its x direction, which is the result of placing the grid lines an
infinitesimal amount above and left of their nominal positions.

### 3.4 Horizontal segments
A horizontal segment has no y extent, so it adds no area, but it still crosses vertical grid lines and changes the
winding there. Going down, crossing a horizontal segment that runs right lowers the winding by one, running left
raises it. Missing this term was the first bug found by the unit test (pixel (16,2) of a rectangle was blank).

### 3.5 Why binning had to become closed
The left-edge term of tile `T` is only applied if `T` lists the segment. A segment that ends exactly at the corner
(L, Y0) is listed by the half-open rule in the tile above/left only, so `T` kept the backdrop bump but lost the
matching left-edge term. Closed upper bounds fix that at the cost of a few redundant entries.

## 4. Sources that influenced the design

| Source | What was taken from it |
| :-- | :-- |
| Vello, `research/vello_shaders/shader/backdrop.wgsl` (https://github.com/linebender/vello, `research/` directory of the `main` branch) | One workgroup per tile row, Hillis-Steele inclusive scan in shared memory, result written back to the tile backdrop. Our `raster_scan` is the same idea, extended with a carry so rows wider than 64 tiles work (Vello's version spans one workgroup). |
| Vello, `.../path_count.wgsl` | Which crossings feed the backdrop: only segments entering a tile from the top edge, added to the tile one column to the right; segments left of the grid go to the leftmost column; horizontal segments on integer y are dropped; sign convention (down = -1 there, +1 here, only consistency matters). Our `raster_delta` follows this with the corner test added. |
| Vello, `.../path_tiling.wgsl` | Segments are clipped to their tile, nothing is written for the tile to the right, and the only left-edge handling is the `y_edge` field and clamping to `x = 0`. This answered the question of whether extra entries were needed (they are not). |
| Vello, `.../fine.wgsl` | Accumulator seeded with the tile backdrop; per-segment `area += a * dy` plus the `y_edge` term `sign * clamp(y - y_edge + 1, 0, 1)`; fill rules `min(abs(a), 1)` and `abs(a - 2 * round(0.5 * a))`; **blending fused into the fine pass with no intermediate coverage buffer** (basis for change #1). |
| Pathfinder (https://github.com/pcwalton/pathfinder) and the GPU-tiled-rasterizer write-ups found by web search (nical.github.io "a look at pathfinder", dotat.at "Fast 2D rendering on GPU") | Confirms the scheme of atomic backdrop adds on tile-boundary crossings followed by a prefix sum along each tile row, and exact fractional trapezoid area for coverage. |
| Nehab & Hoppe (cited in the same write-ups) | Per-tile winding increment as an alternative formulation; used only as a cross-check that tile-local winding is derivable independently per tile. |
| Blend2D, `blend2d/pipeline/reference/fillgeneric_p.h` (`calc_mask`, `fill_func`) and `pipeline/pipedefs_p.h` (`FillRuleMask`) | Exact fill rule arithmetic, the 256-offset trick for even-odd, 0..256 coverage scale, `(m * global_alpha) >> 8`, and that Blend2D itself composites inside the same loop that produces the mask. |
| Blend2D, `blend2d/core/compopsimplifyimpl_p.h` | Documented per-operator formulas with a mask (`Dca' = Sca.m + Dca.(1 - m)` for SRC_COPY, `Dca.(1 - m)` for CLEAR). |
| Blend2D presentation, Helsinki 2023 (https://blend2d.com/research/blend2d_presentation_helsinki_2023.pdf) | Analytic rasterization by accumulating area and cover per cell. |

Notes on source quality: the Vello shader files were fetched from raw GitHub with the web-fetch tool, which returns a
summary produced by a small model plus quoted code, not the verbatim file. The code excerpts quoted in those summaries
were used, but the design was verified by tests rather than trusting the summaries. The first attempts used the paths
of an older layout and returned 404; the shaders now live under `research/`. The Pathfinder/Nehab-Hoppe items come from
web-search result summaries, not from reading their code, so they were only used as corroboration, never as the sole
basis for a decision.

## 5. Findings about Blend2D itself (recorded, not changed)

1. **CPU `CLEAR` on a solid path fill.** `compopsimplifyimpl_p.h` documents `CLEAR` as `Dca' = Dca.(1 - m)`, but in
   this checkout `ctx.set_comp_op(BL_COMP_OP_CLEAR); ctx.fill_path(path, color)` produced the style color in the covered
   area (it behaved like `SRC_COPY`). The GPU implements the documented formula. The unit test therefore builds the CPU
   reference for `CLEAR` as `SRC_COPY` with transparent black, which is the documented formula. Worth reporting
   upstream if it reproduces outside this tree.
2. **`PLUS` ordering.** Blend2D masks the source first (`min(Dca + Sca.m, 1)`); blending the saturated result by the
   mask gives a different alpha when `Da + Sa > 255`. The shader follows Blend2D.

## 6. Verification (2026-10-31)

* `d3d12_raster` (in `bl_test_runner`): analytic fractional rectangles (<= 2 levels), tile-aligned rectangle (exact),
  shapes through tile corners/borders, 5- and 7-point stars in both fill rules, ring (flattened curves), random
  polygons non-zero + even-odd on 7 target sizes including 1100x200 and 2000x100 (69 / 125 tiles wide, exercising the
  multi-chunk scan), integer-corner polygons, all 13 Porter-Duff operators against the CPU context, XRGB32 opacity,
  invalid arguments. Geometry tolerance 3 levels per channel, operators 4.
* Whole flag-ON unit suite and `bl_test_d3d12_device` pass; flag-OFF `bl_test_runner`, `bl_test_context_simple`,
  `bl_test_context_jit` (324) and `bl_test_context_mt` pass.

## 7. Known limitations / follow-ups

* Solid colors only; gradients and patterns are a later task. Blend modes after `PLUS` are `NOT_IMPLEMENTED`.
* Float coverage is not bit-exact with the CPU's fixed-point cells (24.8 coordinates, 8-bit cells). The measured
  budget is <= 3 levels; Task 4.2 owns closing the remaining gap.
* Tested on one GPU (Wave size of that device only); no Wave64 hardware run. The raster pass itself uses no wave
  intrinsics, so it has no wave-size dependence, but this has not been run on other vendors.
* Tile corner decisions rely on `precise` float arithmetic being identical in two entry points compiled from the same
  source. This held on the test GPU/driver; it is the first thing to check if a vendor shows tile-sized errors.
* `raster_scan` runs one 64-thread group per tile row (about 68 serial chunks for a 16384 px wide target).
* The segment count is still only known on the GPU, so `raster_delta` dispatches over the flatten capacity.
