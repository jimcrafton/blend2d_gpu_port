# Design proposal: blend modes after PLUS (task 6.12)

Status: **done, confirmed 2026-12-13** (built with all five recommendations; antialiased limits accepted) (results in section 9). Proposed 2026-12-13 from the audit (`docs/audit-missing-features.md`, section 2).
Sections 1-8 are the proposal as approved; section 9 records what was built and measured.

## 1. What is missing

The D3D12 context refuses the 16 composition operators after `BL_COMP_OP_PLUS` with `BL_ERROR_NOT_IMPLEMENTED`:
`d3d12context.cpp:819` (`render_geometry`) and `d3d12merge.cpp:184`, both through `bl_d3d12_comp_op_supported()`
(`d3d12composition_p.h:21`, `BL_D3D12_COMP_OP_LAST_SUPPORTED = BL_COMP_OP_PLUS`).

| Group | Operators | CPU arithmetic (JIT, `pipeline/jit/compoppart.cpp`) |
|---|---|---|
| Integer, mask scales the source | MULTIPLY, SCREEN, OVERLAY, DARKEN, LIGHTEN, LINEAR_BURN, LINEAR_LIGHT, PIN_LIGHT, HARD_LIGHT, DIFFERENCE, EXCLUSION | 16-bit lanes, `div255`, saturating subtracts, signed compares |
| Integer, mask blends with the destination | MINUS, MODULATE | `Op(D, S).m + D.(1 - m)` |
| Float | COLOR_DODGE, COLOR_BURN, SOFT_LIGHT | 32-bit float: division, `sqrt` (soft light), truncation or rounding back to 8 bits |

newui reaches all of them: its style `compositingOp()` goes to `set_comp_op()` in controls, shapes, overlay and underlay,
and the sketch demo blends layers with them.

## 2. Where the GPU composites today

The merged raster shader (`shaders/merged.hlsl:461-471`) composites each covered pixel of each draw in draw order,
with the destination held in a register: `dst = bl_composite_masked(comp_op, src, dst, mask, opaque_dst)`.
`composition.hlsl` implements the 13 Porter-Duff operators as factor pairs, and applies coverage as
`D + (R - D).m` (PLUS masks the source instead). Every draw already has its destination value at hand, so blend modes
need no new passes, no new resources and no change to binning or merging: they are new arithmetic in
`composition.hlsl` plus a few bits of per-draw data.

## 3. How to match the CPU

### 3.1 The CPU first rewrites the operator per format

Before compositing, the CPU context looks the operator up in Blend2D's simplification table
(`comp_op_simplify_info(op, dst_format, src_format)`, `core/compopsimplifyimpl_p.h`). The source format is not just
the image format: a solid color is `ZERO32` when fully transparent, `FRGB32` when opaque, `PRGB32` otherwise
(`rastercontext.cpp:91`). The table can:

* change the operator: MULTIPLY on an XRGB32 target with an opaque source becomes MODULATE; MINUS and MULTIPLY with a
  transparent source become DST_COPY (nothing drawn);
* replace the source with a constant: MODULATE with a transparent source becomes SRC_COPY of transparent black
  (PRGB32 target) or opaque black (XRGB32 target);
* choose a variant without `Sa` or without `Da`. The JIT has a separate instruction sequence for each, and the
  variants do not always round the same way as the general formula (for example MULTIPLY on XRGB32 uses one
  `div255`, the general form two).

The D3D12 backend ignores this table today. To match the CPU, the host should run the **same table** for every draw
(it is internal Blend2D code in `core/compop_p.h`, available to the backend) and send the shader its result: the
rewritten operator, whether `Sa` and `Da` are used, and a constant-source override.

### 3.2 Transcribe the JIT, operator by operator

Each operator in `composition.hlsl` is written as a transcription of the JIT's sequence for the same variant: the same
order of multiplications, the same `div255` (identical to `bl_div255`), the same saturations and the same compare
thresholds (for example `2.Dca < Da` in OVERLAY and `2.Sca <= Sa` in PIN_LIGHT). With identical inputs, the
integer operators then give **identical** bytes.

The float operators use the JIT's formulas with the 0.001 clamps, truncation and rounding. GPU division and `sqrt` are
not correctly rounded (D3D allows 2.5 ulp for division), so a result that lands on a rounding boundary can come out one
level apart. Expected: within 1 level.

The alternative, the textbook W3C formulas in float for all 16, is shorter to write but differs from the CPU by
1 to 3 levels in many pixels, and gives up on matching XRGB32 and the operator rewrites. **Recommended: transcribe.**

### 3.3 XRGB32 targets: read the destination alpha as 255

The GPU reads the destination's alpha byte from the target. On an XRGB32 target that byte is garbage when the image
came from the CPU (the audit found 00, 80 and F2). The CPU never reads it (`Da = 1`). Blend modes use `Da` heavily,
so the shader must treat it as 255 on XRGB32 targets. The same is true for the Porter-Duff operators that read `Da`
(SRC_IN, SRC_ATOP, DST_OVER, XOR, ...): today they would see the garbage on the first draw that touches a pixel.
**Recommended: apply the fix to every operator** (one `|` on the loaded pixel). This changes existing output only for
XRGB32 targets whose alpha bytes are not FF, where today's result is wrong.

## 4. Changes

1. **Host** (`d3d12context.cpp`, `d3d12merge.cpp`, `d3d12composition_p.h`, `d3d12raster_p.h`):
   * lift the limit to `BL_COMP_OP_MAX_VALUE`;
   * per draw, compute the source format (solid: ZERO / FRGB / PRGB; image: its format; gradient: PRGB, as the CPU) and
     run the simplification table; a result of DST_COPY drops the draw as a no-op;
   * pack the rewritten operator (5 bits), `use_sa`, `use_da` and the constant-source override (transparent or
     opaque black) into the byte that holds `comp_op` today plus spare bits of `kDrawRaster` (fill rule 8 bits,
     operator 8, alpha 8: there are 8 bits free).
   * The Porter-Duff operators keep their current path unless the table rewrites them; I don't plan to route them
     through the table (their results are verified and match within 4). Open to doing so if you prefer one path.
2. **Shader** (`composition.hlsl`): `bl_blend_masked(op, flags, s, d, m)` with one case per operator (16 operators and
   their `Sa`/`Da` variants), called from `bl_composite_masked()` for operators after PLUS. `merged.hlsl` reads the
   new bits and applies the XRGB32 alpha fix when it loads the destination.
3. **Shader cost check:** a larger `switch` in the one merged shader can raise register use and slow every draw,
   including SRC_OVER. The bench is run before and after on ui-frame, buttons, text-labels and icons. If any workload
   slows by more than the noise (about 2%), plan B: compile a second variant of the merged shader with blend modes and
   pick it per group when a draw in the group uses one. I'd start without the variant.

## 5. Tests

* **Exact table test** (new, `d3d12context_test.cpp`; both contexts through the public API). A 256x256 destination image
  holding a spread of premultiplied pixels (all corner values 0, 1, 127, 128, 254, 255 for alpha and color, the rest
  random) and a source image holding another spread. Each case: copy the destination in, blit the source at an
  integer position with the operator, compare. Integer coverage only, so the rasterizers cannot differ.
  * 16 operators x masks {none, global alpha 128, global alpha 51} x targets {PRGB32, XRGB32} x sources
    {PRGB32 image, XRGB32 image, opaque solid, translucent solid, transparent solid}: 480 cases.
  * Limits: **0 for the integer operators, 1 for COLOR_DODGE, COLOR_BURN and SOFT_LIGHT.** A failure prints the
    operator, variant, `S`, `D`, `m` and both results.
* **Antialiased geometry** (extend the Porter-Duff test in `d3d12raster_test.cpp`): stars over a translucent background
  with each operator. The rasterizers differ by up to 5 levels of coverage at edges, and nonlinear operators amplify
  that (COLOR_DODGE divides by `Sa - Sca`). Limit 5 for the operators whose result moves at most one level per level of
  source; for the others I'd measure the edges and set per-operator limits with the reason written next to them, and
  tell you the numbers before accepting them.
* **Merging:** a group mixing all 29 operators, merged against the one-draw-per-group reference (`d3d12merge_test_p.h`).
* **XRGB32 fix:** a target image whose alpha bytes are 00, drawn with SRC_ATOP and MULTIPLY, compared with the CPU.
* **Suites:** `bl_test_runner`, `bl_test_context_d3d12` (unchanged count expected; the upstream harness only knows
  SRC_OVER and SRC_COPY, so it adds nothing here), `bl_test_d3d12_device`, simple, jit, mt.
* **Mutation check:** break one threshold (OVERLAY's `<` to `<=`) and confirm the table test fails.

## 6. Bench

A new workload `blend-layers`: a 1280x720 frame of a dozen layer-sized rects and gradient shapes drawn with
MULTIPLY, SCREEN, OVERLAY and SOFT_LIGHT over a picture, like the sketch demo. It gives a number for the operators and
a CPU comparison. Plus the before/after runs of section 4.3.

## 7. Size and order

M, about 3 days: host packing and the table (0.5), shader transcription (1.5), tests (1), bench and documents (0.5).
Order: host and the integer operators first with the table test; then the float operators; then the shader cost check
and the bench.

## 8. Decisions for you

1. **Match the CPU by transcribing the JIT** and applying Blend2D's simplification table on the host (recommended),
   or the textbook formulas in float.
2. **XRGB32 destination alpha read as 255 for every operator** (recommended), or only for the new ones.
3. **Single merged shader, with the variant as plan B** if the bench shows a slowdown (recommended), or the variant
   from the start.
4. **Limits:** 0 for integer operators and 1 for the float ones on the exact test; antialiased limits set from
   measurement and shown to you.
5. **New bench workload `blend-layers`** (recommended).

## 9. Built and measured (2026-12-13)

Approved with all five recommendations ("yes, build 6.12 with all five recommendations").

**Code.**

* `shaders/composition.hlsl`: `bl_blend_masked()` with 16-bit lane helpers that mirror the x86 JIT (`div255`, low-16
  multiplies, signed compares, `packuswb` saturation), every operator with its Sa/Da variants, the solid c_mask
  variants of MINUS and SCREEN, and float COLOR_DODGE / COLOR_BURN / SOFT_LIGHT with `precise`.
* `merged.hlsl`: comp flags in bits 24-31 of the draw dword. XRGB32 alpha is read as 255 for every operator, and solid
  ids use constant sources.
* `d3d12composition_p.h`: `bl_d3d12_resolve_comp_op()` runs `comp_op_simplify_info()` per draw. `d3d12merge.cpp`
  drops nop draws.
* `BLD3D12GradientSource::opaque` gives gradients their FRGB32/PRGB32 source format.

**Deviation found by the test.** The CPU runs a solid source's constant-mask loop as a variable mask even at full alpha
(`is_loop_c_mask()`), so it uses the Sa variant. The GPU now does the same for solid sources; before that, OVERLAY of an
opaque color on XRGB32 was off by 1.

**Tests.** They are in a new unit, `d3d12composition_test.cpp`, instead of `d3d12context_test.cpp`.

| Test | Result | Limit |
|---|---|---|
| Exact table, 480 cases | 0 on the 13 integer operators, 1 on COLOR_DODGE, COLOR_BURN, SOFT_LIGHT | 0 / 1 |
| Antialiased geometry, PRGB32 and XRGB32 | max 4 on 14 operators | 5 |
| ... COLOR_DODGE | max 13 (PRGB32, 1 pixel above 5), 25 (XRGB32, 8 pixels) | 5, at most 16 pixels above |
| ... COLOR_BURN | max 9 (1 and 2 pixels above 5) | 5, at most 4 pixels above |
| All 29 operators merged in one group | 0 | 0 |
| XRGB32 alpha byte 00 vs FF | identical RGB | 0 |
| Resolved ops (MULTIPLY / MODULATE, transparent source) | exact | 0 |

The COLOR_DODGE and COLOR_BURN allowances are twice the measured pixel count. Those operators divide by `Sa - Sca` and
`Sca`, so near those points one level of edge coverage moves the result by many levels. **These limits were accepted
2026-12-13.**

Mutation check: OVERLAY's compare shifted by one fails the table test (800-1100 pixels per case). It was reverted, and
grep confirms nothing is left.

**Upstream CPU bugs found.** Both are worked around in the tests and not fixed, since the code is upstream Blend2D:

1. PIN_LIGHT on an XRGB32 target with an opaque source and no global alpha crashes the JIT pipeline with an illegal
   instruction. A scan of all 320 combinations found only this one. The tests draw its reference on PRGB32.
   (Fixed by B9 on 2026-12-27, the tests now use the real CPU result.)
2. MINUS leaves the fully covered interior of an antialiased solid fill unchanged; its edges, and rect fills, are
   composited. The antialiasing test draws MINUS one shape per scene and skips those pixels. The exact table covers
   the interior.
   (Fixed by B10 on 2026-12-28. It only happened with AVX-512; the test now draws all shapes in one scene and compares
   every pixel.)

**Suites.**

* `bl_test_runner` passes with the flag ON and OFF.
* `bl_test_context_d3d12` passes 18/0/0.
* `bl_test_d3d12_device`, `bl_test_context_simple`, `bl_test_context_jit` and `bl_test_context_mt` pass.

**Bench.**

* **Shader cost.** I compared A (this build) with B (a temporary build whose shader skipped the blend branch), in one
  session, 3 runs each, `--frames=60 --warmup=10`. Raster time differs by -1.0% to +1.1% on all 15 workloads, which is
  under the 2% threshold. **The single shader is kept, and no variant is needed.**
* **`blend-layers`.** 1280x720, 66 draws: 15 blits, then MULTIPLY, SCREEN, OVERLAY and SOFT_LIGHT layers with
  gradients, solids and global alpha.

  | Measure | Value |
  |---|---|
  | CPU | 2.09 ms |
  | GPU frame | 0.40 ms (5.3x) |
  | GPU time | 0.16 ms |
  | max diff | 18 (edges) |

  Data: `docs/bench/task-6.12-run1..3.csv`.
