# Design proposal: 32-bit float backend for final render / VFX

Status: **proposal, nothing built.** Written 2026-12-25 against `jimcrafton/blend2d_gpu_port`, branch `float_backend`,
commit `7785673` (the same commit as `master`, so there is no float work on the branch yet).

Suggested location in the repo: `docs/design-proposal-float-backend.md`.

**For the Claude that implements this.** Read `CLAUDE.md` first; its rules win over this file. In particular: the
engineer does all source control, one task at a time, show changes before writing, register new files in
`CMakeLists.txt`, and update `plan.md` section 7 and `docs/project-tracker.xlsx` after each task. Line numbers below are
from commit `7785673` and will drift, so search by name. Section 3 needs the engineer's answers before task F1.

---

## 1. Goal and recommendation

Render with the normal `BLContext` API into a 32-bit float RGBA image on the CPU, without 8-bit rounding anywhere
between the caller's color and the stored pixel. Correctness comes before speed. No JIT.

**Recommendation:** add a public pixel format, `BL_FORMAT_PRGB128F`, and let the existing raster context target it. When
the target is float, the context uses a new C++ (non-JIT) float pipeline. Paths, strokes, text, clipping, state and
multithreading are reused.

The alternative is a separate context type, as the D3D12 backend has. That repeats about 110 virtual functions and all
of the state handling to reach the same rasterizer, so it is not recommended.

**The pixel format is only half of the job.** Two geometry settings lose more accuracy than 8-bit color does (section 2),
so they are part of this plan (task F7).

## 2. What was measured

Measured on Linux with GCC 13, JIT off, on scratch copies of this commit. The measuring code is not in the repo.

### 2.1 Color

| Case | Today (8-bit) | Exact |
| --- | --- | --- |
| 200 white layers at alpha 0.001 | 0.000 | 0.181 |
| 200 white layers at alpha 0.002 | 0.502 | 0.330 |
| 200 white layers at alpha 0.010 | 0.835 | 0.866 |
| Gradient from 0 to 0.1 across 4096 px | 26 distinct levels | 4096 |
| `set_fill_style(BLRgba(4, 0.5, -0.2, 1))` | stored as `(1, 0.5, 0, 1)`, returns success | kept as given |

### 2.2 Edge coverage

Error against the exact pixel area, in coverage units (1/255 = 0.0039).

| Shape and method | Mean error | Max error |
| --- | --- | --- |
| Triangles, today's 8-bit mask | 0.0029 | 0.0123 |
| Triangles, same rasterizer, cells read at full 17-bit precision | 0.0015 | 0.0079 |
| Triangles, rasterizer at 12 subpixel bits (today 8), cells at full precision | 0.00009 | 0.0005 |
| **Circles, default flatten tolerance 0.2 px** | **0.037** | **0.16** |
| Circles, tolerance 0.01 px (the lowest allowed today), 8 subpixel bits | 0.0022 | 0.011 |
| Circles, tolerance 0.01 px, 12 subpixel bits | 0.0020 | 0.0062 |

What this means:

1. **Curve flattening dominates.** At the default tolerance a curved edge is wrong by up to 16% coverage. A float
   framebuffer would store that error very precisely.
2. **The rasterizer already carries more than 8 bits.** A cell holds area in units of 1/131072. Only `calc_mask()`
   throws that away, so the first float version gets about twice the accuracy with no rasterizer change.
3. **12 subpixel bits are worth it** once the tolerance is lowered: 16 times better than option 2.

### 2.3 Other facts the plan depends on

* **The non-JIT pipeline is small.** With JIT off, only 4 of the 29 composition operators work (`SRC_OVER`, `SRC_COPY`,
  `DST_COPY`, `CLEAR`). The other 25 return `BL_ERROR_NOT_IMPLEMENTED`. There is no C++ reference to port for them; the
  formulas are in the comments of `core/compopsimplifyimpl_p.h`.
* **Upstream left hooks.** `RenderTargetInfo` has a `kPixelComponentFloat32` row and `DispatchData` has a two-stage
  design (`fill_func` + `fetch_func`). Neither is used. `attach()` in `raster/rastercontext.cpp` hard-codes
  `kPixelComponentUInt8` under "TODO: Hardcoded for 8bpc".

## 3. Decisions for the engineer

Every row has a default the plan is written for. Change any of them before F1.

| # | Question | Default in this plan | Effect of choosing otherwise |
| --- | --- | --- | --- |
| D1 | CPU, GPU or both? | CPU only | The D3D12 target is packed 8-bit `R32_UINT` in every shader. Float there is a separate project, and this CPU version would be its reference. |
| D2 | 32-bit or 16-bit float? | Render in 32-bit; add a 16-bit half *export* in F8 | A half render target adds a load/store variant; blending would still be done in 32-bit. |
| D3 | Colors above 1 and below 0? | RGB kept as given; alpha clamped to 0..1; NaN and infinity rejected in styles | Clamping to 0..1 is simpler but loses highlights and out-of-gamut colors. |
| D4 | Color space? | None: blend the numbers given. The caller supplies scene-linear values. | Automatic sRGB decoding of 8-bit images needs a per-image flag and API. |
| D5 | Component order | R, G, B, A in memory, premultiplied, native-endian | BGRA would match PRGB32 but not `BLRgba`, OpenEXR RGBA or `DXGI_FORMAT_R32G32B32A32_FLOAT`. |
| D6 | HDR gradient stops? | Later (F8). `BLGradientStop` is a public 16-byte struct holding a 16-bit-per-channel `BLRgba64`. | Doing it early means a new stop type and API before gradients can be finished. |
| D7 | Default flatten tolerance for float targets | 0.01 px, minimum lowered to 0.0005 px | Keeping 0.2 px makes curve edges look like today's. |

## 4. Design

### 4.1 Format

`BL_FORMAT_PRGB128F = 4`, depth 128, four 32-bit floats, premultiplied. `BL_FORMAT_MAX_VALUE` becomes 4.

* The internal `FormatExt` values are defined relative to `BL_FORMAT_MAX_VALUE`, so they all move up by one. Add
  `kFRGB128F` and `kZERO128F` at the end. The highest value becomes 11; the signature has 4 bits, so 15 is the limit.
* `BLFormatInfo` cannot say "float". Add `BL_FORMAT_FLAG_FLOAT` (informative; for example `0x00040000`) and set sizes to
  32 and shifts to 0, 32, 64, 96. `bl_format_info_sanitize()` should keep rejecting it: it uses 64-bit masks and accepts
  depths up to 32.

### 4.2 Pipeline: two stages, new files

Do not extend the templates in `pipeline/reference/`. They pass masks as `uint32_t`, use `div255()`, and fold operator,
fill and fetch into one function. Repeating that for 3 fill types x 29 operators x 25 fetch types x 4 source formats
gives about 8,700 functions.

Use the two-stage `DispatchData` instead, which adds rather than multiplies:

```cpp
struct F32Pixel { float r, g, b, a; };   // premultiplied, 16 bytes

// Stage 1: writes n source pixels for (x..x+n, y). One per fetch type and source format, about 100 at most.
using FetchSpanF32 = void (BL_CDECL*)(const ContextData*, const void* fetch_data,
                                      F32Pixel* out, int x, int y, size_t n) noexcept;

// Stage 2: one per fill type and operator (3 x 29). Calls stage 1 for up to 64 pixels at a time, then composites.
```

* `FetchFunc` has no implementation today, so its typedef in `pipedefs_p.h` is free to change.
* The fill function gets the fetch function through a new last member of `ContextData`. That struct is per worker, so
  it is thread safe, and the JIT reads members by `BL_OFFSET_OF`, so appending is safe. Set it immediately before each
  fill call.
* The call sites do not support two stages yet. In `rendercommandprocsync_p.h` and `rendercommandprocasync_p.h`, box A,
  box U, masked box (async) and analytic (async) have `if (fetch_func == nullptr) ... else { // TODO: }`, which
  **silently draws nothing**. Masked box and analytic in the sync file never look at `fetch_func`. Replace all of them
  with one shared helper.
* **The fetch must be a pure function of (x, y).** Compute the position from scratch at every span start, never by
  accumulating steps across scanlines. Then single-threaded and multi-threaded output can be bit-identical, whatever
  the band layout.
* The 64-pixel buffer lives on the stack (1 KB), which respects the "no heap in render loops" rule.

New files in `blend2d/pipeline/float/`: `f32pixel_p.h`, `f32compop_p.h`, `f32fetch_p.h`, `f32fill_p.h`,
`f32piperuntime_p.h`, `f32piperuntime.cpp`. The last holds a `PipeFloatRuntime` with the same `test`/`get` interface as
`PipeStaticRuntime`; register its init beside `bl_static_pipeline_rt_init`.

`attach()` selects this runtime whenever the target is float and ignores the JIT flags. An unsupported combination
returns `BL_ERROR_NOT_IMPLEMENTED` from the draw call, never a silent skip.

### 4.3 Alpha and masks

* **Global alpha** travels as `uint32_t` through `styleAlphaI`, `global_alpha_i`, `DispatchInfo` and `RenderCommand`.
  For a float target, store the float's bits in it (`PipeValue32.f` already exists). `+0.0f` has all bits zero, so the
  existing "is alpha zero" tests still work.
* Add one helper, `encode_alpha(double)`, and use it in `set_style_alpha_impl`, `set_global_alpha_impl`, the defaults in
  `attach()` and the clear operation. `fullAlphaI` is a `uint16_t` and cannot hold `1.0f` bits (`0x3F800000`), so add a
  32-bit `full_alpha_bits` to `RenderTargetInfo`.
* **Analytic coverage**, replacing `calc_mask()`, with `S` subpixel bits (8 until F7):

```cpp
// one = 1 << (2*S + 1); cov starts at `one`, as in the reference filler.
uint32_t rule = non_zero ? 0xFFFFFFFFu : (one << 1) - 1;
int32_t  v    = int32_t((cov & rule) - one);
float    m    = float(min(abs(v), int32_t(one))) / float(one) * alpha;
```

  This was checked for non-zero fills at S = 8 and S = 12 (section 2.2). Even-odd is derived, not measured, so test it.
* **Skip runs on `v == 0`**, not on an 8-bit mask being 0. Today coverage below 1/256 is dropped.
* **Fractional rectangles** go through `init_box_u_8bpc_24x8()`, which builds 8-bit masks. Add
  `init_box_u_f32()`, with the float's bits in the constant mask command and a new
  `MaskCommandType::kVMaskF32 = 4` for the edges (the type field has 3 bits).
* **A8 mask images** stay 8-bit input: `m = a8 / 255.0f * alpha`.

### 4.4 Solid colors

`FetchData::Solid` is 8 bytes and a float color needs 16. Sizes today: `RenderCommand` 64 bytes (one cache line),
`RenderFetchDataSolid` 24, `StyleData` 56.

* Widen the solid data in the style and fetch structs to 16 bytes.
* **Do not widen `RenderCommandSource`.** It would push `RenderCommand` past 64 bytes and slow the 8-bit path. For float
  targets, allocate the 16 bytes from the worker manager's `_allocator`, as text jobs already do, and store a pointer.
  Give the command its own flag for this, so batch cleanup does not treat the pointer as fetch data.
* `solid_override_fill_u8/u16` are cast to `RenderFetchDataSolid*` and indexed, so their wrappers must change size with
  it. Add `solid_override_fill_f32`.
* These places convert a color to 8-bit and each needs a float branch: `set_style_rgba32_impl`,
  `set_style_rgba64_impl`, `set_style_rgba_impl`, `resolve_explicit_solid_op`, `resolve_explicit_style_op`, and the
  "solid gradient" case in `init_non_solid_fetch_data`.
* Classify in float: `kZERO128F` only if all four components are 0, `kFRGB128F` only if alpha is exactly 1.

### 4.5 Operator simplification

`CompOpSimplifyInfoImpl` tests `kPRGB32`, `kXRGB32` and `kA8` by name and rewrites operators on that basis. Some
rewrites change results for float (section 6, I6). For a float destination, start with an early branch that keeps every
operator as it is and only handles the exact cases:

* `DST_COPY` is a no-op; `CLEAR` becomes `SRC_COPY` of transparent black.
* `SRC_OVER` with a `kZERO128F` source is a no-op, and with a `kFRGB128F` source becomes `SRC_COPY`.
* Solid sources report `kPRGB128F`. Image sources keep their own format so stage 1 can convert.

`comp_op_simplify_info_table` needs a fifth record set; a `static_assert` marks the place.

### 4.6 Images and gradients

* **Images.** Sources can be PRGB128F, PRGB32, XRGB32 or A8; 8-bit ones are divided by 255. Recompute bilinear weights
  in float: today's are 8-bit fractions. `init_pattern_fx_fy()` and the near-identity test in `init_pattern_affine()`
  round translation to 1/256 px, so for float keep the inverse matrix in doubles and use it for every non-integer case.
* **Drawing a float image into an 8-bit target** is a separate direction. It was refused with
  `BL_ERROR_NOT_IMPLEMENTED` at first and is implemented by F8-F, except for float images used as masks (`fill_mask`).
* **Gradients.** Do not use the lookup table: it has at most 1024 entries. Evaluate the position in double per pixel,
  apply pad, repeat or reflect, find the stop pair and interpolate. Interpolate unpremultiplied and then premultiply,
  as `interpolate_prgb32()` does. Use `atan2` for conic gradients instead of the polynomial.
* Skip `gradient_info.solid` and `.format` for float. They compare only the top 8 bits of each stop, so a very subtle
  gradient is treated as one flat color.
* No dithering on float targets.

## 5. Tasks

Each task ends with the existing suites passing unchanged: `bl_test_runner`, `bl_test_context_simple`,
`bl_test_context_jit`, `bl_test_context_mt`, with `BL_BUILD_OPT_GPU_D3D12` OFF, plus one build with it ON.

### F0. Clean baseline
* Fix the three stray carriage returns in `blend2d/core/context.h` (I1).
* Decide on the `fill_mask` alpha bug (I2). If accepted, fix it with a regression test.
* **Done when:** the tree builds with MSVC and, if available, GCC or Clang, and all suites pass.

### F1. Format and image plumbing
* `core/format.h`, `format_p.h`, `format.cpp` (info table, `static_assert` on 8), `compopinfo.cpp` (table and
  `static_assert` on 3), `compopsimplifyimpl_p.h` (4.5).
* `core/image.cpp`: `create`, `create_from_data`, copy and equality should work from the depth alone; test them.
  `bl_image_convert()`: add direct loops between PRGB128F and PRGB32, XRGB32 and A8, before the pixel converter is
  called. To 8-bit: clamp, then round.
* `core/imagescale.cpp`: the function table is sized by the format count, so the new slot is **null and would crash**.
  Return `BL_ERROR_NOT_IMPLEMENTED` until a float scaler exists (done by F8-G).
* Codecs: check that PNG, BMP, QOI and JPEG encoders return an error for the new format.
* `attach()`: return `BL_ERROR_NOT_IMPLEMENTED` for float targets until F2. The D3D12 context already refuses formats
  other than PRGB32 and XRGB32.
* Check everything that loops up to `BL_FORMAT_MAX_VALUE`, including `bl_test_context_utilities.h`.
* **Done when:** unit tests cover create, external data, copy, equality, convert both ways, and every refusal above.

### F2. Solid fills, single-threaded
* Float runtime, `SRC_OVER`, `SRC_COPY`, `CLEAR`, solid fetch, box A and analytic fills, alpha encoding (4.3) and solid
  colors (4.4).
* `attach()`: choose the `Float32` component type. **Change that table row from 16 to 8 fixed-point bits first** (I3).
* Refuse `thread_count > 0` for float until F3.
* **Done when:** the layering cases in 2.1 match the exact values within 1e-5; `(4, 0.5, -0.2, 1)` reads back unchanged;
  triangle coverage matches row 2 of table 2.2; a float render converted to 8-bit is within 2 levels of the 8-bit
  context for solid fills.

### F3. Rectangles, masks and multithreading
* `init_box_u_f32()`, `kVMaskF32`, A8 masks, async solid storage, and the shared helper for all call sites (4.2).
* Replace the `alpha >= 255` test in both `fill_box_masked_a` (sync) and `fillBoxMaskA` (async).
* **Done when:** renders with 0, 1, 2, 4 and 8 threads are **bit-identical** for random scenes, and `fill_mask` at global
  alpha 0.5 gives 0.5 at every thread count.

### F4. Image patterns
* All 14 pattern fetch types map onto three float fetchers: aligned, nearest and bilinear, times 4 source formats.
* **Done when:** a float image blitted 1:1 is bit-identical; bilinear matches a double-precision reference within 1e-5;
  all extend modes match the 8-bit context's geometry; float into an 8-bit target is refused.

### F5. Gradients
* Linear, radial and conic, with all extend modes, evaluated per pixel (4.6).
* **Done when:** the 0 to 0.1 ramp over 4096 px has 4096 levels; each type matches a double-precision reference within
  1e-5 away from hard stops; two stops at one offset and degenerate radial gradients are covered.

### F6. The other operators
* Write each as `op(d, s)` on premultiplied floats, then apply the mask by its class in `comp_op_info_table`: type A
  multiplies the source by the mask; types B and C use `d*(1-m) + op(d,s)*m`.
* Compute a scalar double version in the test directly from the formulas, not by sharing the implementation.
* **Done when:** all 29 operators pass against that reference for values in 0..1, agree with the 8-bit JIT within 2
  levels, and produce no NaN or infinity for the edge cases in I7.

### F7. Geometry accuracy
Two independent parts. Part A is small and gives the largest visible gain, so **it can be moved to right after F2**.
* **A. Flattening.** For float targets default to 0.01 px and allow 0.0005 px. `kMinimumTolerance` is in
  `core/context_p.h`. Look at the `offset_parameter` for strokes the same way.
* **B. 12 subpixel bits, float targets only.** The 8 is a compile-time constant in many places: `A8Info` (87 uses in
  `analyticrasterizer_p.h`), **five bare `9`s in `IntOps::shl(..., 9)` in the same file** (they mean `kShift + 1`),
  `edgestorage_p.h`, `band_height_fixed()`, the `+ 8` in `workdata.cpp`, `fp_scale = 256` in `workerproc.cpp`,
  `y_start`/`y_end` in `rendercommandprocsync_p.h`, `isBoxAligned24x8` and the `>> 8` beside it, and `kDeltaLimit` in
  `edgebuilder_p.h`. Make the rasterizer a template on the shift and keep the 8-bit instantiation identical.
* **Done when:** triangles reach a max coverage error of 0.001 or less, 8-bit output is byte-identical to before, and
  thread-count tests still pass.

### F8. Output and optional work
* Half-float export, HDR gradient stops (D6), a float image scaler, and float to 8-bit drawing.
* OpenEXR: keep it outside the library. The memory layout is already interleaved RGBA float, so a caller can hand the
  buffer to OpenEXR or OpenImageIO directly. EXR expects premultiplied alpha, which matches.
* Half-float export (F8-C): `BLImage::export_half(dst_data, dst_stride)` writes a PRGB128F image to a buffer of the
  caller as 16-bit R, G, B, A, premultiplied and native-endian. There is no public half format and no half target (D2).
  * Rounds to nearest, ties to even. Subnormals, signed zeros, infinity and NaN are kept. Finite values from 65520 up
    become infinity (65504 is the greatest finite half).
  * Uses F16C if the CPU has it (only builds with JIT detect CPU features), with the same result as the portable version.
  * For OpenEXR, use a `HALF` slice for each channel with an x stride of 8 and the y stride passed to `export_half()`;
    R, G, B, A are at byte offsets 0, 2, 4, 6.
* Speed: profile first. The baseline against 8-bit Blend2D and the D3D12 context is in `docs/benchmark-float-backend.md`;
  repeat it after each speed change. Blend modes and scaled images were the slowest compared with 8-bit.
  * Done first (F8-A): operators, gradients and image fetchers process whole pixels in SSE2 registers (`f32simd_p.h`,
    with a portable version for other targets), without changing the output.
  * Scaled images (F8-D): a fast path for pixels inside of the image, and the period of repeated and reflected patterns
    is remembered instead of being calculated for each pixel. The output did not change. Interpolating in single
    precision would be about 1.7x faster again, but it changes the output (up to 1.8e-7 for colors in 0..1, up to 0.002
    for a dark pixel next to one that has a value of 10000), so it was not done.
* HDR gradient stops (F8-B): `add_stop()` and `replace_stop()` accept `BLRgba`, `stop_rgba_at()` reads it back.
  * RGB is not clamped, alpha is clamped to 0..1, NaN and infinity are refused and leave the gradient unchanged (D3).
  * `BLGradientStop` keeps its layout. Colors that 16 bits cannot represent exactly are stored in a `BLRgba` array behind
    the stops, in the same memory block. It is only used while at least one stop needs it, so other gradients render
    exactly as before.
  * `stops()`, `stop_at()` and `stops_view()` return colors clamped to 0..1 and rounded to 16 bits. 8-bit and D3D12
    contexts draw these. Copying stops through these functions, or with `assign_stops()`, loses the HDR values.
* AVX2 pipelines (F8-E): the same code is compiled twice, `f32piperuntime.cpp` for the baseline and
  `f32piperuntime_avx2.cpp` for AVX2, and one of them is selected when Blend2D initializes.
  * Operators are templates over the vector type, so each formula is written once. AVX2 composites and fetches two pixels
    at a time, calculates four positions of linear and radial gradients at a time, and interpolates a whole pixel of a
    scaled image at once. Conic gradients are only compiled with AVX2.
  * The output is bit-identical to the baseline, so it doesn't depend on the CPU. This is why FMA is not used.
  * Only builds with JIT detect CPU features, so builds without JIT always use the baseline (unless the compiler targets
    AVX2 itself).
  * All pipelines are in anonymous namespaces. Keep it that way: otherwise the linker could use a function compiled for
    AVX2 on a CPU that doesn't have it.
* Float images on 8-bit targets (F8-F): `blit_image` and patterns accept PRGB128F images if the target is PRGB32, XRGB32
  or A8. All operators, extend modes and thread counts work, with and without JIT.
  * Each pixel of the target is converted to float, composited by the same operators as float targets use, and rounded
    once. Clamping matches `BLImage::convert()`, so an unscaled `SRC_COPY` gives the same pixels. There is no tone
    mapping, sRGB conversion or dithering. Pixels that are not covered don't change.
  * Converting the image to 8 bits first was rejected: about 28% of components miss the nearest value with `SRC_OVER`,
    color with zero alpha disappears, and colors above 1 are clamped before opacity is applied.
  * `f32fill8bpc_p.h` has the fill functions. Geometry is shared with float targets and pixel conversion by all operators,
    so only one small function is compiled for each operator (34 kB in total, GCC). Alpha and masks are integers, as in
    other 8-bit pipelines.
  * A rendering context that has an 8-bit target asks `PipeFloatRuntime` for a pipeline only if the source is PRGB128F.
    Two-stage pipelines are therefore not limited to float targets, use `WorkData::is_8bpc()` to test the target.
  * Still refused: float images as masks, and float images in the D3D12 context. HDR gradients are still clamped to
    0..1 on 8-bit targets.
* Float image scaler (F8-G): `BLImage::scale()` accepts PRGB128F images. Filters, positions and edges are the same as with
  8-bit images, but the weights are not quantized.
  * Weights and sums are `double`, so areas that have a constant color don't change at all. `float` sums were rejected
    because opaque images could become slightly transparent.
  * Color is not clamped. Alpha is limited to 0..1 by the last pass, which only matters for Lanczos, the only filter with
    negative weights. Color is divided by alpha if alpha is above 1, and negative color becomes 0 if alpha is below 0.
    Clamping only alpha leaves visible rings.
  * Pixels that have a zero weight are skipped, so an infinite pixel doesn't turn its neighbors into NaN.
  * Lanczos still overshoots next to very bright pixels: an edge from 0.1 to 50 gives values from -3.9 to 54. Limiting
    results to the range of the source pixels was rejected, because it removes the sharpening. Use another filter for HDR.
* Possible next step: a NEON version of `f32simd_p.h`. **JIT is not ruled out later**, since the runtime is chosen per
  context and signatures stay the same.

**Order:** F0, F1, F2, F7-A, F3, F4, F5, F6, F7-B, F8. A usable vector and text renderer exists after F3.

## 6. Issues to expect

### Already in the repo, found while reading

* **I1. The branch does not compile with GCC.** `core/context.h` has three raw carriage-return bytes, on lines 157 (two)
  and 378, where `\ref` was meant; something turned `\r` into a control character. GCC ends the comment there and fails
  with "'ef' does not name a type". MSVC evidently accepts it. Replacing each with the two characters `\r` fixed the
  build, and the runner, simple and mt suites then passed on Linux with JIT off.
* **I2. `fill_mask` ignores global alpha when multithreaded.** With a full A8 mask at global alpha 0.5, the result is 128
  with 0 threads but 255 with 1, 2 or 4 (measured with JIT off). In `rendercommandprocasync_p.h`, `fillBoxMaskA` has
  `kVMaskA8WithoutGA` and `kVMaskA8WithGA` swapped compared with the sync version. The same line is in upstream Blend2D
  0.21.3, so consider reporting it there.

### Traps in the implementation

* **I3. The ready-made float row is wrong for this rasterizer.** It says 16 fixed-point bits, but the rasterizer is
  hard-coded to 8, so selecting it as is would scale all geometry by 256.
* **I4. Silent no-ops.** The `// TODO:` branches in 4.2 draw nothing and return success. Expect "nothing appears" bugs,
  mostly in multithreaded mode.
* **I5. Public API and ABI.** `BL_FORMAT_MAX_VALUE` changes and `FormatExt` values shift. Rebuild everything that links
  Blend2D, including newui, and look for `switch` statements or tables over formats there.

### Behavior that differs from 8-bit

* **I6. Alpha 0 with color above 0.** Premultiplied VFX elements such as fire use this for additive light. Never treat
  alpha 0 as "nothing to draw", never unpremultiply such pixels, and decide "fully transparent" on all four components.
* **I7. Some operators have no agreed meaning above 1.** Screen can darken, color dodge and burn divide by zero, and soft
  light takes a square root that fails for negatives. Proposed rule: use the published formula, remove the upper clamp
  on `PLUS`, keep the lower clamp at 0 for `MINUS`, clamp alpha to 1, guard divisions, and document that the blend modes
  from `MULTIPLY` onward are only defined for 0..1. `PLUS` and the Porter-Duff operators are safe for HDR.
* **I8. NaN spreads.** One NaN pixel in a source image contaminates everything composited over it. Styles can reject it
  cheaply. Checking image pixels costs time, so the plan does not, but a debug-only check is worth having.
* **I9. Linear values look different.** Antialiased edges and fades blended in linear light look lighter or heavier than
  Blend2D's usual 8-bit result, text most of all. That is expected and not a bug. An 8-bit sRGB image drawn into a
  linear target will look washed out unless the caller linearizes it first.
* **I10. Seams between adjacent shapes remain.** Coverage-based antialiasing lets the background show through where two
  shapes share an edge (0.5 over 0.5 gives 0.75). More precision does not fix this. For final frames, render at a
  higher resolution and downsample, or draw overlapping shapes.
* **I11. Conic path segments ignore their weight.** The CPU rasterizer draws a conic as a plain quadratic (documented in
  `docs/design-proposal-conics.md`). Only direct `conic_to()` calls are affected, but it is a real shape error.

### Limits and cost

* **I12. Image size.** Pixels take 16 bytes: 3840 x 2160 is 133 MB and 7680 x 4320 is 531 MB. Blend2D caps one image at
  2^31 - 1 bytes, so 16384 x 8192 fails **by one byte**. The cap exists for SIMD fetchers with 32-bit offsets. The float
  pipeline could lift it if it uses pointer-size offsets throughout; otherwise render in tiles.
* **I13. Winding overflow at 12 subpixel bits.** Cells are 32-bit. The nesting limit for overlapping non-zero shapes in
  one path drops from about 16,000 to about 64. Going past it wraps and leaves holes. Use 11 bits (about 256) if dense
  strokes or merged text hit this, or 64-bit cells.
* **I14. Very fine flattening costs time.** Segment count grows roughly with one over the square root of the tolerance,
  so 0.2 to 0.01 px is about 4.5 times more segments. Measure on real scenes.
* **I15. Reproducibility.** Bit-identical output across thread counts is a goal. Across compilers or CPUs it is not,
  because of fused multiply-add. Use tolerances in tests and avoid fast-math flags, which would also break the NaN
  checks.
* **I16. The existing test apps cannot judge float.** They compare 8-bit images. `imagediff.h` needs a float version, and
  the reference must be independent math: comparing with the 8-bit context can only catch errors above 1/255.

## 7. New test program

Add `bl_test_context_float` beside the other `bl_test_context_*` targets, with three checks:

1. **Exact cases:** the tables in section 2, with expected values computed in double.
2. **Cross-check:** random scenes from the existing generator, float converted to 8-bit against the 8-bit context. Use
   the same flatten tolerance in both, or curve edges will differ by design.
3. **Threads:** random float scenes at 0, 1, 2, 4 and 8 threads, compared byte for byte.

For coverage tests, clip the polygon to each pixel in double and compare areas. That is how table 2.2 was made.

## 8. First prompt for the local session

```text
Read CLAUDE.md, then docs/design-proposal-float-backend.md.
We are on branch float_backend. Go through the decisions in section 3 with me first.
Then do task F0 only: show me the proposed changes before writing, build, run the suites, and stop.
```
