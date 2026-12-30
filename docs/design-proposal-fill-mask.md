# Design proposal: `fill_mask` and A8 image sources (task 6.15)

Status: **done 2026-12-13, limit 2 accepted ("limit 2 accepted, 6.15 confirmed"); built with the six recommendations** ("yes, build 6.15 with all six recommendations")
Results in section 10. Comes from the audit (`docs/audit-missing-features.md`, row 6.15).

## 1. What is missing

* **`fill_mask`**, all 6 entries (`_i` / `_d`, each with the current style, an `rgba32` value or a style object). They
  are the last stubs in the D3D12 context's function table (`not_implemented_impl`, `d3d12context.cpp`).
* **A8 images as a source.** `blit_image` and patterns refuse A8 images with `NOT_IMPLEMENTED`
  (`make_image_source()`, `d3d12context.cpp:303`; `d3d12raster.cpp:59`).

A8 targets stay out of scope; 6.13 made them return `NOT_IMPLEMENTED` (implemented later, in Task 6.19).

newui uses neither feature (a search of `d:\code\newui` finds them only in its third-party copies of Blend2D). The
task completes the API rather than serving a current consumer.

## 2. What the CPU does (read and measured)

The probe fills an A8 mask 16x16 whose column `x` holds `x * 17`, over a white target. Error code `0x10007` is
`NOT_IMPLEMENTED` and `0x10001` is `INVALID_VALUE`.

| Call | CPU result |
|---|---|
| `fill_mask(BLPointI(16, 20), a8, red)` | drawn, coverage = mask value |
| Same with `BLPoint(16, 20)`, or with an integer `translate(3, 0)` | drawn, the same pixels |
| Origin `(16.5, 20)`, or `translate(0.25, 0)` | **`NOT_IMPLEMENTED`**, nothing drawn |
| `scale(2)` | **`NOT_IMPLEMENTED`** |
| Integer clip | drawn, clipped |
| Fractional clip, `BLPointI` origin | drawn, but **the fractional edge is ignored** (the integer fast path, as for `fill_rect(BLRectI)` in 6.14) |
| Fractional clip, `BLPoint` origin | **`NOT_IMPLEMENTED`** |
| `mask_area` inside the mask | drawn from that area |
| `mask_area` outside the mask | `INVALID_VALUE` |
| Global alpha 0.5 | coverage = mask x 0.5 |
| Partly outside the target, gradient style, MULTIPLY | drawn |
| **PRGB32 mask** | **drawn from the raw bytes**: the A8 fill reads one byte per pixel from 32-bit data, so the result is nonsense (F7F7 in both sampled pixels) |

Where this comes from in the code:
* `fill_unclipped_mask_d()` (`rastercontext.cpp:3594`) handles only a pixel-aligned origin under a translate-only
  transform with an aligned clip box. The other cases are commented-out "TODO: Masking support" blocks that end in
  `NOT_IMPLEMENTED`.
* `fill_box_masked_a()` (`rendercommandprocsync_p.h:65`) runs the A8 vmask pipeline, with or without global alpha,
  without checking the mask's format.

**A8 as a source** (blit and pattern, over black and over 0xFF4080C0): every A8 texel `a` behaves as premultiplied
white, `0xaaaaaaaa`. That is exactly what `BLImage::convert(BL_FORMAT_PRGB32)` produces. The source works with
fractional positions, scaling, bilinear sampling, rotation and every extend mode, like any other image.

## 3. Options for `fill_mask`

| | Scope | Matches the CPU | Cost |
|---|---|---|---|
| **A (recommended)** | The CPU's set: A8 mask, pixel-aligned origin, translate-only integral transform. `NOT_IMPLEMENTED` where the CPU returns it | Yes, everywhere the CPU draws | M: one mask per draw, read in the fine pass (section 4) |
| B | A plus fractional origins and scaled or rotated masks (bilinear mask sampling, as for patterns) | No reference: the CPU refuses those calls | A + S: the image sampler exists, but tests could only compare the GPU against itself |
| C | Draw the mask as a pattern of premultiplied `color x mask` (host conversion) | Solid colours only; no gradient or pattern styles | S, but a host conversion per draw and no style support |

**Why A.** The CPU is the reference, and A covers every case it draws. B adds behaviour nobody can check against
Blend2D; it can follow if upstream finishes masking.

## 4. Design for option A

**Draw.** A `fill_mask` is a box fill of the mask's destination rectangle (whole pixels). Its coverage inside the box
is exactly 1, multiplied per pixel by the mask value. It uses the normal merged-draw path: style, comp op, global
alpha, clip and the group logic are unchanged.

**Mask record.** A 16-byte record in the upload ring holds:
* `mask_base`: the byte offset of the packed mask rows in `g_image`, or in `g_image_cache` when cached;
* the mask's width, used as the row length in bytes;
* the device origin `x0 | y0 << 16`;
* flags (bit 0: in the image cache).

Dword 14 of the 64-byte draw record, which is free, holds the record's byte offset; 0 means no mask. The draw record
does not grow.

**Fine pass.** When the draw has a mask, the pixel's coverage is multiplied by `mask[y - y0][x - x0]`. The byte comes
from a 4-byte-aligned `Load` and a shift. The multiply and rounding are those of the CPU's `kVMaskA8WithGA` /
`kVMaskA8WithoutGA` commands, measured before the limit is fixed. Draws without a mask skip this through a uniform
branch, like the clip fractions in 6.14.

**Host, in order:**
1. Validate `mask_area` like the CPU's `check_image_area()` (`INVALID_VALUE` outside the mask).
2. Return `NOT_IMPLEMENTED` for a mask that is not A8 (decision 3).
3. Return `NOT_IMPLEMENTED` for a non-integral origin or a transform that isn't an integral translation, like the CPU.
4. Build the destination box.
5. Upload the mask rows: packed A8 bytes, padded to 4 at the end, or a cache hit (decision 5).

**Fractional clip edges** (decision 2). A mask draw is a box fill, so the 6.14 clip integration applies to it as to
any other draw: the D3D12 context honours the fractional edges. The CPU's `BLPointI` fast path ignores them, and its
`BLPoint` path refuses the call.

## 5. Design for A8 sources

* **Upload:** rows of `width` bytes, packed, with the total padded to 4 bytes. `make_image_source()` and
  `d3d12raster.cpp` use bytes per pixel (1 or 4) instead of the fixed `* 4u`.
* **Shader:** bit 2 of the style flags marks A8. `load_texel()` reads the byte at `base + y * width + x` and returns
  `a * 0x01010101`, the CPU's premultiplied white. Bilinear sampling, the extend modes and transforms are unchanged,
  because they work on the returned texel.
* **Comp op:** `bl_d3d12_resolve_comp_op()` receives `FormatExt::kA8` as the source format, as the CPU does. The
  simplified source format that comes back is handled like PRGB32.
* **Image cache:** the key already includes the format. Row length, verify and hash use bytes per pixel (6 places in
  `d3d12imagecache.cpp`), so A8 images and masks can be cached like other images.

## 6. Tests

New section "fill_mask and A8 sources (Task 6.15)" in `d3d12context_test.cpp`, comparing D3D12 with the CPU.

**`fill_mask` cases** (limit 0 expected, because the box coverage is exact; to be measured):
* the six entry points;
* solid, gradient and pattern styles;
* global alpha;
* SRC_OVER, SRC_COPY, MULTIPLY and one more blend mode;
* `mask_area`;
* a mask partly outside the target;
* an integer clip;
* an integral `translate()`;
* a merged group compared with a flush after each draw.

**`fill_mask` errors:**
* a fractional origin, `translate(0.25)` and `scale(2)` return `NOT_IMPLEMENTED`, like the CPU;
* a bad `mask_area` returns `INVALID_VALUE`;
* a PRGB32 mask returns `NOT_IMPLEMENTED` (CPU: undefined bytes, so it isn't compared).

**Fractional clip:** compared GPU against GPU, against a pattern fill of the equivalent premultiplied image under the
same clip. The CPU reference doesn't honour the clip.

**A8 sources:**
* blits at whole and fractional positions;
* a scaled blit;
* patterns with REPEAT, REFLECT and rotation, nearest and bilinear;
* SRC_COPY.

These use the existing blit and bilinear limits (2 and 3).

**Image cache:** an A8 image blitted repeatedly is cached, verified and gives the same pixels. The existing
`d3d12_image_cache` cases are extended with this.

**Mutation check:** the mask byte read from the wrong row offset must fail the section.

**Suites:** as always, with the flag ON and OFF.

## 7. Bench

A new workload `mask-icons`: 400 A8 masks of 24x24, drawn with solid colours and some with a gradient. This is the
icon-font or glyph-mask pattern. It is compared against the CPU. The other workloads have no masks, so an A/B
(6 interleaved rounds, like 6.14) checks that the uniform branch costs nothing measurable.

## 8. Size and risk

* **Size:** M. Host about a day; shader and record half a day; tests and bench a day.
* **Risk:** the CPU's exact vmask rounding. It is measured first; the limit is reported before you accept it, as in
  6.12 and 6.14.

## 9. Decisions

1. **Option A for `fill_mask`:** draw what the CPU draws, and return `NOT_IMPLEMENTED` where it does (fractional
   origin, non-integral transform). B (scaled or fractional masks) stays written down for later.
2. **Fractional clips:** honour the fractional edges for `fill_mask`, as 6.14 does for every other draw. Record the
   CPU's fast path, which ignores them, as an upstream difference.
3. **Non-A8 masks:** return `NOT_IMPLEMENTED`. The CPU reads their raw bytes as A8, which gives no defined result.
   (Alternative: use the alpha channel of PRGB32 masks, which the CPU doesn't do.)
4. **A8 sources:** read them as premultiplied white in the shader (bit 2 of the style flags), the CPU's semantics, and
   don't expand them on the host.
5. **Image cache:** let A8 images and masks use it (bytes per pixel in 6 places).
6. **Bench:** new `mask-icons` workload plus a 6-round A/B for the other workloads. Limits to be measured and shown
   before you accept them.

## 10. Results (built 2026-12-13)

**Code.**
* `fill_mask` (all 6 entries, `d3d12context.cpp`): the area is checked first (`INVALID_VALUE`, also when nothing would
  be drawn). Then come the style, the transform (more than a translation is `NOT_IMPLEMENTED`) and the clip-out test
  (`SUCCESS`, whatever the position). A non-A8 mask is `NOT_IMPLEMENTED`, as is a position off the 24.8 pixel grid, like
  the CPU (20.001 is aligned, 20.999 not). The visible part of the mask is drawn as a box path with a `MaskSource`
  passed down to `record_draw()`. `not_implemented_impl` is gone: no entry of the function table is a stub any more.
* The mask record (base, `width | height << 16`, x, y, flags) is written at byte 192 of the style record. Draw dword 14
  points to it (0 = no mask). The fine pass multiplies the coverage by the mask byte with `udiv255` before the alpha.
* A8 sources: style flag bit 2; `load_byte()` / `load_texel()` in rastercommon.hlsl return `a * 0x01010101`. Uploads
  are packed rows padded to whole dwords (`place_pixels()`, `d3d12raster.cpp`, shared by images and masks).
  `bl_d3d12_resolve_comp_op()` treats a simplified A8 source as having alpha (USE_SA).
* Image cache: bytes per pixel in `image_bytes()`, row lengths, the mirror copy and both hashes. The scalar hash's row
  tail is now zero-extended, which is identical for 32-bit pixels.

**Tests** (`d3d12context_test.cpp` "fill_mask and A8 sources", `d3d12imagecache_test.cpp` A8 case), against the CPU:

| Scene | Max diff | Limit |
|---|---|---|
| fill_mask, six entry points, every style kind | 2 | 2 |
| area, global / style alpha, partly outside, empty | 1 | 2 |
| composition operators (SRC_COPY, MULTIPLY, SCREEN, DIFFERENCE, PLUS, DST_OUT) | 1 | 2 |
| integer clip, integral translations | 1 | 2 |
| XRGB32 target (incl. OVERLAY + gradient) | 0 | 2 |
| fractional clip (vs the CPU's A8 pattern box) | 0 | 0 |
| A8 blits, aligned | 1 | 2 (blit limit) |
| A8 blits, fractional and scaled | 2 | 3 (bilinear limit) |
| A8 patterns, extend modes, rotation | 3 | 3 (bilinear limit) |
| refused calls (D3D12 vs CPU, same codes, same pixels) | 0 | 0 |
| merged vs one flush per draw (24 masks) | 0 | 0 |
| image cache: A8 blits + masks, cached vs CPU and vs uncached | 0 | 0 |

**The limit of 2, not the proposed 0.** Opaque sources, global alpha and a mask of 255 with any source are exact
(probe: `fill_mask` with an all-255 mask equals `fill_rect` on both contexts, and GPU equals CPU). A mask byte below 255
with a translucent source differs by 1 level, and by 2 over a translucent destination. The CPU's mask pipeline
multiplies the source by the mask before compositing. The fine pass blends the composited pixel by the mask, as it does
on every antialiased edge. This is the same kind of difference as the CPU's box pipeline in 6.14 (limit 1 accepted).
Matching it exactly would need a separate masked composite per operator.

**Mutation check:** the mask read one row too low fails the section with max diff 208 (and the image cache case).
Restored.

**Suites:** bl_test_runner flag ON and OFF, bl_test_context_d3d12 18/0/0, bl_test_d3d12_device,
bl_test_context_simple / jit (324) / mt all pass.

**Bench.** `mask-icons` (400 x 24x24 A8, 100 with a gradient): CPU 0.10-0.23 ms, GPU frame 0.36 ms, max diff 0. Like
`icons-32`, the CPU is faster on tiny draws (fixed frame cost). Runs: `docs/bench/task-6.15-run1..3.csv` (max diffs
unchanged from 6.13).

A/B, 6 interleaved rounds against a temporary build without the mask branch and the A8 texel branch
(`docs/bench/task-6.15-ab-{baseline,new}-run1..6.csv`), medians:

* GPU raster time of the workloads without masks: +0.5% to +2.3%, typically +1.3%. It is consistent across workloads,
  so it is real. It was first put down to the fine pass loading draw dword 14 for every pixel of every draw; the
  second A/B below shows that load is only a small part of it. panels-256 is +2.3% and large-paths
  +2.0%; the rest are under 2%.
* Frame time (wall clock): -4.2% to +3.3%, within noise.
* Possible reduction (done afterwards, see below): flag "has mask" in a spare bit of the raster dword already loaded, so draws without a
  mask skip the extra load.

**Has-mask bit (2026-12-13, requested after the first A/B).** Bit 7 of the fill rule byte of the raster dword
(`kDrawRasterHasMask`, `d3d12merge.cpp`) now says the draw has a mask; the fine pass reads draw dword 14 only when it
is set. A second A/B, 6 interleaved rounds of three builds (no mask code / dword 14 always loaded / bit), files
`docs/bench/task-6.15-ab2-{baseline,always,maskbit}-run1..6.csv`. Median GPU raster time versus the build without mask
code:

* dword 14 always loaded: +0.8% to +2.2%, typically +1.2%.
* with the bit: +0.6% to +1.9%, typically +1.1%. Largest: icons-scaled and panels-256 +1.9% (they were +2.1% and
  +2.2%), large-paths +1.8%.
* Frame times within noise for all three. Tests unchanged (all suites pass, same max diffs).

So the extra load was only a small part of the cost. The rest comes with the mask and A8 code in the shader itself,
not with any work done for draws without a mask (likely register use or code layout; not investigated). The bit is
kept, since it costs nothing.
