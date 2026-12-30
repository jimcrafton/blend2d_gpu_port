# Upstream bug reports

Status: **drafts, nothing has been sent.** Written 2026-12-27 for https://github.com/blend2d/blend2d/issues.

These are bugs in upstream Blend2D that we fixed: B1 to B12, B15, B16, B18 to B23, and two `fill_mask()` bugs that were fixed earlier (`6b4f04a`
and task F3). Each one was reproduced with a small program on unmodified upstream code, and the same
program is clean on our branch.

| Bug | Subject | `master` 58ca946 (v0.21.3) | `dev` f4ac0ed (2026-12-26) | Report |
|---|---|---|---|---|
| B1 | Counter-clockwise polygons, box and rectangle arrays | broken | fixed | 4 (optional) |
| B2 | Gradient stops lost | broken | fixed | 4 (optional) |
| B3 | `BLGradient::reserve()` heap overflow | broken | **broken** | 1 |
| B4 | `create_from_data()` with different access | broken | fixed | 4 (optional) |
| B5 | Scaling A8 images to a narrow width | broken | **broken** | 2 |
| B6 | Unaligned reads when scaling A8 images | broken | **broken** | 2 |
| B7 | Large reductions of 8-bit images | broken | **broken** | 3 |
| B8 | `replace_stop()` removes the stop although it fails | broken | **broken** | 6 |
| B8 | Wrong results of comparing gradients (two causes) | broken | fixed | 4 (optional) |
| B9 | `PIN_LIGHT` crashes with AVX-512 | broken | **broken** | 7 (Blend2D), 8 (asmjit) |
| B10 | `MINUS` skips the interior of shapes with AVX-512 | broken | **broken** | 9 |
| B11 | Opaque fills of A8 images without AVX2 | broken | fixed | none, already reported as #277 |
| B12 | `SRC_IN` and `SRC_OUT` at the right edge with SSE | broken | **broken** | 10 |
| B15 | `MINUS` with solid colors gets the wrong alpha | broken | **broken** | 11 |
| B16 | Rotated and skewed radial gradients are shifted | broken | **broken** | 12 |
| B18 | The unused byte of XRGB32 is used as alpha | broken | **broken** | 13 |
| B19 | `SRC_OUT` and `XOR` ignore global alpha on A8 images | broken | **broken** | 14 |
| B20 | Rotated and stretched conic gradients have wrong angles | broken | **broken** | 15 |
| B21 | Conic gradients with a fractional repeat start at the wrong angle | broken | **broken** | 16 |
| B22 | Radial gradients with a larger focal circle | broken | **broken** | 17 |
| B23 | Conic gradients with a negative repeat | broken | **broken** | 18 |
| - | `fill_mask()` ignores global alpha with threads | broken | **broken** | 5 |
| - | `fill_mask()` leaks the mask with threads | broken | fixed | 4 (optional) |

**Before posting**

* Reports 1, 2, 3, 5, 6, 7 and 9 to 18 matter most, as upstream's next version still has these bugs. Report 4 is only useful if
  there will be another 0.21.x release.
* Report 8 is about the cause of report 7 in asmjit: post it at https://github.com/asmjit/asmjit/issues.
* `dev` changes often: check that the bugs are still there.
* Searches of the existing issues (open and closed) from 2026-12-27 to 2026-12-30 found no report of these bugs, except B11
  (issue #277). The searches can miss issues with other words: look through the titles of the newest issues before posting.
* The suggested fixes were tested on `dev` only with the programs below, not with its test suite.
* We also fixed issue #267 (B13, crash with nearly horizontal edges at some image widths), which `dev` already fixes. The
  issue only mentions images and patterns. We also saw crashes with gradients on `PRGB32` (SSE and AVX), and wrong pixels
  with solid colors and gradients on `A8` (AVX2). This could be added there as a comment.
* We also fixed issues #274 (four `blit_image()` bugs) and #284 (B14), which `dev` already fixes. Issue #274 only mentions
  `SRC_COPY` for the two `A8` bugs. The one with global alpha (AVX2, AVX-512) also affects `SRC_OUT` and `DST_ATOP`, the one
  that uses blue instead of alpha (AVX-512 with VBMI) also affects `DST_ATOP` and `PLUS`. This could be added there as a
  comment.
* We also fixed issue #238 (B17, radial gradients with a small radius and a large scale), which `dev` already fixes. No
  report is needed.

The text below each line "Title" is meant to be pasted as it is.

---

## Report 1: gradient reserve (B3)

**Title:** `BLGradient::reserve()` writes past the end of the new allocation if the gradient is shared

If a gradient shares its data with another one, `bl_gradient_reserve(self, n)` always makes a copy. The copy has room for
`n` stops, but all existing stops are copied, even if there are more than `n`. This corrupts the heap.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed).

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLGradient a;
  for (int i = 0; i < 100; i++)
    a.add_stop(i / 99.0, BLRgba32(0xFF000000u + unsigned(i)));

  BLGradient b(a);
  BLResult r = b.reserve(1);
  printf("result=%u size=%zu capacity=%zu\n", unsigned(r), b.size(), b.capacity());
}
```

AddressSanitizer on `master`:

```
ERROR: AddressSanitizer: heap-buffer-overflow
WRITE of size 16
    #0 copy_stops blend2d/core/gradient.cpp:126
    #1 bl_gradient_reserve blend2d/core/gradient.cpp:573
    #2 BLGradient::reserve(unsigned long) blend2d/core/gradient.h:606
0 bytes after 208-byte region
```

On `dev` it is reported in `gradient_copy_stops()`, called by `gradient_alloc_copy_impl()` and `bl_gradient_reserve()`.

**Suggested fix:** never allocate less than the current size. In `bl_gradient_reserve()`, before `impl_size` is calculated:

```cpp
n = bl_max(n, self_impl->size);              // master
n = bl_max(n, ObjectLayer::get_size(self));  // dev
```

With this change the program prints `result=0 size=100 capacity=100` on both branches.

Environment: Linux x86-64, GCC 15.2, `BLEND2D_NO_JIT=ON`, `-fsanitize=address,undefined`.

---

## Report 2: scaling A8 images (B5, B6)

**Title:** `BLImage::scale()` writes out of bounds when scaling A8 images to a narrow width

`bl_image_scale_vert_bytes()` first processes single pixels until the destination is aligned. It doesn't check that the
row has that many pixels. If it has fewer, `x -= i` wraps around and the loop continues far past the end of the image.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed).

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLImage src(16, 16, BL_FORMAT_A8);
  BLContext ctx(src);
  ctx.fill_all(BLRgba32(0xFFFFFFFFu));
  ctx.end();

  BLImage dst;
  BLResult r = BLImage::scale(dst, src, BLSizeI(1, 8), BL_IMAGE_SCALE_FILTER_BILINEAR);
  printf("result=%u\n", unsigned(r));
}
```

AddressSanitizer reports a heap-buffer-overflow in `bl_image_scale_vert_bytes()`: first a read on `master`
(`imagescale.cpp:679`), first a write on `dev` (`image_scale.cpp:694`). In my tests with output widths up to 17, the
bilinear filter failed for widths 1, 2, 3 and 5, and Lanczos for width 1.

**Suggested fix:** limit the count in both places, for filters without and with negative weights:

```cpp
i = bl_min(8u - uint32_t((uintptr_t)dp & 0x7u), x);
...
i = bl_min(4u - uint32_t((uintptr_t)dp & 0x3u), x);
```

**A second problem in the same function:** only the destination is aligned, but the source is read with an aligned 32-bit
load, three times (`readU32a` on `master`, `loada_u32` on `dev`). This is harmless on x86, but it is undefined behavior,
and UndefinedBehaviorSanitizer reports it for ordinary sizes too:

```
runtime error: load of misaligned address 0x7a2d08be0089 for type 'const U32AlignedToN', which requires 4 byte alignment
```

`readU32u` / `loadu_u32` fixes it. With both changes the sanitizers report nothing for this program, or when a 37x37 A8
image is scaled to all widths from 8 to 37 (bilinear and Lanczos), on both branches.

Environment: Linux x86-64, GCC 15.2, `BLEND2D_NO_JIT=ON`, `-fsanitize=address,undefined`.

---

## Report 3: large reductions (B7)

**Title:** `BLImage::scale()` gives wrong colors for large reductions, and a transparent image with the nearest filter

`image_scale_weights()` cuts each weight down to a multiple of 1/256 and adds everything that is missing to the strongest
weight. If many source pixels contribute to one output pixel, most of the weight is cut off, so a single source pixel
dominates the result. If 256 or more pixels contribute equally (nearest filter), all weights become zero, and the result
is transparent black.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>
#include <initializer_list>

static uint32_t scale_to_1x1(int n, uint32_t color_a, uint32_t color_b, BLImageScaleFilter filter) {
  BLImage src(n, n, BL_FORMAT_PRGB32), dst;
  BLImageData d;

  src.make_mutable(&d);
  for (int y = 0; y < n; y++)
    for (int x = 0; x < n; x++)
      reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(d.pixel_data) + y * d.stride)[x] = (x < n / 2) ? color_a : color_b;

  BLImage::scale(dst, src, BLSizeI(1, 1), filter);
  dst.get_data(&d);
  return *static_cast<const uint32_t*>(d.pixel_data);
}

int main() {
  static const char* names[] = { "nearest", "bilinear", "bicubic", "lanczos" };
  static const BLImageScaleFilter filters[] = {
    BL_IMAGE_SCALE_FILTER_NEAREST, BL_IMAGE_SCALE_FILTER_BILINEAR, BL_IMAGE_SCALE_FILTER_BICUBIC, BL_IMAGE_SCALE_FILTER_LANCZOS
  };

  for (int n : { 64, 200, 256, 400 })
    for (int f = 0; f < 4; f++)
      printf("%dx%d to 1x1, %-8s  white: %08X  half white, half black: %08X\n", n, n, names[f],
        scale_to_1x1(n, 0xFFFFFFFFu, 0xFFFFFFFFu, filters[f]),
        scale_to_1x1(n, 0xFFFFFFFFu, 0xFF000000u, filters[f]));
}
```

A white image should stay `FFFFFFFF`, and an image that is half white and half black should become about `FF808080`:

| Source | Filter | White image | Half white, half black |
|---|---|---|---|
| 64x64 | nearest | `FFFFFFFF` | `FF9F9F9F` |
| 64x64 | bilinear | `FFFFFFFF` | `FF8F8F8F` |
| 64x64 | bicubic | `FFFFFFFF` | `FF8D8D8D` |
| 64x64 | Lanczos | `FFFFFFFF` | `FF949494` |
| 200x200 | nearest | `FFFFFFFF` | `FF9B9B9B` |
| 200x200 | bilinear | `FFFFFFFF` | `FFB3B3B3` |
| 200x200 | bicubic | `FFFFFFFF` | `FFCCCCCC` |
| 200x200 | Lanczos | `FFFFFFFF` | `FFA7A7A7` |
| 256x256 | nearest | **`00000000`** | **`00000000`** |
| 256x256 | bilinear | `FFFFFFFF` | `FFDFDFDF` |
| 256x256 | bicubic | `FFFFFFFF` | `FFCCCCCC` |
| 256x256 | Lanczos | `FFFFFFFF` | `FFEAEAEA` |

400x400 gives the same values as 256x256.

**Suggested fix:** round the running total instead of each weight. The sum is then always 256 and rounding errors don't
accumulate, so the strongest weight doesn't have to be corrected:

```cpp
double wTotal = 0.0;
int32_t iTotal = 0;

for (j = wIndex; j < wCount; j++) {
  wTotal += wData[j];

  int32_t iPrevious = iTotal;
  iTotal = Math::round_to_int(wTotal / wSum * 256.0);
  int32_t w = iTotal - iPrevious;

  // Remove zero weight from the beginning of the list.
  if (w == 0 && wIndex == j) {
    wIndex++;
    left++;
    continue;
  }

  weight_list[j - wIndex] = w;
  is_unbound |= w;
}
```

`iStrongest`, `iSum`, `iMax`, `wScale` and the correction after the loop are no longer needed. With this change all
"half white, half black" results above become `FF808080` and white stays white, on both branches.

Things to consider:

* The output changes a little at ordinary sizes too. For a smooth 512 pixel wide image scaled to 768 and to 256 pixels, 9
  to 48% of the color values changed, by at most 2 of 255.
* The mean error on random noise reduced 64x in both directions is 0.3 to 0.4 of 255. Before it was 4.6 (bilinear) to 26
  (Lanczos).
* Weights are still multiples of 1/256, so some pixels get no weight if more than 256 contribute in one direction. Noise
  reduced 400x in one direction only has a mean error of 1.1 to 1.5 (before: 81 to 128). More precise weights would fix
  this, but all pixel loops would have to change.
* Bicubic enlargement from 960x540 to 1920x1080 took 9.5 ms instead of 7.4, because small weights are no longer dropped.
  Other cases took about the same time.

Environment: Linux x86-64, GCC 15.2, `BLEND2D_NO_JIT=ON`; timings on Windows with MSVC.

---

## Report 4: bugs in v0.21.3 that `dev` already fixes (B1, B2, B4, part of B8, mask leak) - optional

**Title:** Bugs in v0.21.3 that are already fixed in `dev` (CCW polygons, gradients, `create_from_data()`, mask leak)

The `dev` branch (f4ac0ed) doesn't have these bugs, so this is only relevant if there will be another 0.21.x release. All
were found on `master` (58ca946).

### 1. Counter-clockwise polygons, box arrays and rectangle arrays read out of bounds

`bl_path_add_geometry()` reads arrays backwards if the direction is not clockwise. It starts at `src + n - 1`, but here `n`
is the number of path commands (`count + 1` for polygons, `count * 5` for boxes and rectangles), not the number of items.
Polygons get one garbage point and lose their first one:

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  // Only the first three points are passed to Blend2D.
  BLPoint pts[5] = {{10, 10}, {90, 10}, {50, 80}, {-1, -1}, {-2, -2}};
  BLPath path;
  path.add_polygon(pts, 3, BL_GEOMETRY_DIRECTION_CCW);
  for (size_t i = 0; i + 1 < path.size(); i++)
    printf("(%g, %g)\n", path.vertex_data()[i].x, path.vertex_data()[i].y);
}
```

Prints `(-1, -1) (50, 80) (90, 10)` instead of `(50, 80) (90, 10) (10, 10)`. AddressSanitizer reports a
heap-buffer-overflow for `add_polygon()`, `add_box_array()` and `add_rect_array()`, both int and double.

**Fix:** `src += array->size - 1` in these six places of `path.cpp`. Polylines are right, as `n` is the number of points.

### 2. Gradient stops are lost

* **Removing a stop from a shared gradient removes all of them.** `bl_gradient_remove_stops_by_index()` doesn't set the
  size of the new copy. Fix: `new_impl->size = after_count;` before `replace_instance()`.
* **The last stop is dropped if stops are not sorted.** The final loop in `copy_unsafe_stops()` ends at `n - 1`. Fix:
  `i < n`.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLGradient a(BLLinearGradientValues(0, 0, 100, 0));
  a.add_stop(0.0, BLRgba32(0xFFFF0000u));
  a.add_stop(0.5, BLRgba32(0xFF00FF00u));
  a.add_stop(1.0, BLRgba32(0xFF0000FFu));

  BLGradient b(a);
  b.remove_stop(1);
  printf("%zu stops (expected 2)\n", b.size()); // Prints 0.

  BLGradientStop stops[3] = {
    BLGradientStop(1.0, BLRgba32(0xFF0000FFu)),
    BLGradientStop(0.0, BLRgba32(0xFFFF0000u)),
    BLGradientStop(0.5, BLRgba32(0xFF00FF00u))
  };
  BLGradient c(BLLinearGradientValues(0, 0, 100, 0));
  c.assign_stops(stops, 3);
  printf("%zu stops (expected 3)\n", c.size()); // Prints 2.
}
```

### 3. `BLImage::create_from_data()` called again with different access

If the image already uses external data that is not shared, its impl is reused. `init_ref_count_to_base()` updates the
immutable flag, but not the reference count, which is 1 for mutable and 3 for immutable data. If the access changes:

* The impl leaks (96 bytes) and the destroy function of the second buffer is never called.
* Read-write, then read-only: the image is still writable, so drawing writes to the read-only buffer.
* Read-only, then read-write: drawing goes to a copy and never reaches the buffer.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

static void BL_CDECL on_destroy(void* impl, void* external_data, void* user_data) noexcept {
  printf("  destroyed: %s\n", static_cast<const char*>(user_data));
}

static void test(BLDataAccessFlags first, BLDataAccessFlags second) {
  static uint32_t buf1[16], buf2[16];
  buf2[0] = 0;
  {
    BLImage img;
    img.create_from_data(4, 4, BL_FORMAT_PRGB32, buf1, 16, first, on_destroy, (void*)"first");
    img.create_from_data(4, 4, BL_FORMAT_PRGB32, buf2, 16, second, on_destroy, (void*)"second");
    BLContext ctx(img);
    ctx.fill_all(BLRgba32(0xFFFFFFFFu));
    ctx.end();
  }
  printf("  pixel in the second buffer: %08X\n", buf2[0]);
}

int main() {
  printf("read-write, then read-only (the buffer must stay 00000000):\n");
  test(BL_DATA_ACCESS_RW, BL_DATA_ACCESS_READ);
  printf("read-only, then read-write (the buffer must become FFFFFFFF):\n");
  test(BL_DATA_ACCESS_READ, BL_DATA_ACCESS_RW);
}
```

Prints `FFFFFFFF` in the first case and `00000000` in the second. "destroyed: second" is never printed.

**Fix:** `header->ref_count = header->base_ref_count_value();` at the end of `init_ref_count_to_base()`.

### 4. `BLContext::fill_mask()` leaks the mask image if the context uses threads

`fill_clipped_box_masked_a<kAsync>()` retains the mask image, but `kRetainsMaskImageData` is never set, so
`release_batch_fetch_data()` doesn't release it. LeakSanitizer reports the mask of this program as leaked:

```cpp
#include <blend2d/blend2d.h>

int main() {
  BLImage mask(64, 64, BL_FORMAT_A8);
  BLImage img(64, 64, BL_FORMAT_PRGB32);

  BLContextCreateInfo info {};
  info.thread_count = 2;

  BLContext ctx(img, info);
  ctx.fill_mask(BLPointI(0, 0), mask, BLRgba32(0xFFFFFFFFu));
  ctx.end();
}
```

**Fix:** after `retain_impl()`, set the flag and mark the command, as only marked commands are checked:

```cpp
command->add_flags(RenderCommandFlags::kRetainsMaskImageData);
ctx_impl->worker_mgr().command_appender().mark_fetch_data();
```

### 5. Comparing gradients gives wrong results

* **Different gradients are equal.** `bl_gradient_equals()` compares stops and the matrix, but not the values (points, radii,
  angle).
* **An empty gradient is not equal to a default constructed one**, because the whole `info` is compared, which includes flags
  that depend on how the impl was allocated.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLGradient a(BLLinearGradientValues(0, 0, 100, 0));
  BLGradient b(BLLinearGradientValues(0, 0, 200, 0));
  printf("different points: %d (expected 0)\n", a == b); // Prints 1.

  BLGradient c;
  BLGradient d;
  d.add_stop(0.5, BLRgba32(0xFFFFFFFFu));
  d.reset_stops();
  printf("both empty: %d (expected 1)\n", c == d); // Prints 0.
}
```

**Fix:** compare `_d.fields()` instead of `_d.info`, and compare the values that the gradient type uses.

Environment: Linux x86-64, GCC 15.2, `BLEND2D_NO_JIT=ON`, `-fsanitize=address,undefined`.

---

## Report 5: fill_mask and global alpha

**Title:** `BLContext::fill_mask()` ignores global alpha if the context uses threads

If a pixel aligned A8 mask is filled by a context with one or more threads, global alpha has no effect. Without threads
the result is right.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>
#include <string.h>

static void test(uint32_t thread_count, double alpha) {
  BLImage mask(64, 64, BL_FORMAT_A8);
  BLImageData d;
  mask.make_mutable(&d);
  for (int y = 0; y < 64; y++)
    memset(static_cast<uint8_t*>(d.pixel_data) + y * d.stride, 0x80, 64);

  BLContextCreateInfo info {};
  info.thread_count = thread_count;

  BLImage img(64, 64, BL_FORMAT_PRGB32);
  BLContext ctx(img, info);
  ctx.clear_all();
  ctx.set_global_alpha(alpha);
  ctx.fill_mask(BLPointI(0, 0), mask, BLRgba32(0xFFFFFFFFu));
  ctx.end();

  img.get_data(&d);
  printf("threads=%u alpha=%g: %08X\n", thread_count, alpha, *static_cast<const uint32_t*>(d.pixel_data));
}

int main() {
  for (uint32_t thread_count = 0; thread_count <= 2; thread_count++) {
    test(thread_count, 1.0);
    test(thread_count, 0.5);
  }
}
```

| Threads | Alpha 1.0 | Alpha 0.5 | Expected with alpha 0.5 |
|---|---|---|---|
| 0 | `80808080` | `40404040` | `40404040` |
| 1 | `80808080` | **`80808080`** | `40404040` |
| 2 | `80808080` | **`80808080`** | `40404040` |

**Cause:** the asynchronous `fillBoxMaskA()` (`rendercommandprocasync_p.h`, on `dev` `render_command_proc_async_p.h`)
chooses the two mask commands the wrong way round. `kVMaskA8WithGA` means that the mask is already multiplied with global
alpha, so it's only right if alpha is 255. The synchronous version does this correctly.

**Suggested fix:**

```cpp
command.alpha() >= 255 ? Pipeline::MaskCommandType::kVMaskA8WithGA : Pipeline::MaskCommandType::kVMaskA8WithoutGA
```

With this change the results with and without threads are the same on both branches.

Environment: Linux x86-64, GCC 15.2, `BLEND2D_NO_JIT=ON`, `-fsanitize=address,undefined`.

---

## Report 6: gradient replace_stop (B8)

**Title:** `BLGradient::replace_stop()` removes the stop if it fails because of an invalid offset

If the offset is outside of 0 to 1 or NaN, `replace_stop()` returns `BL_ERROR_INVALID_VALUE`, but the stop is already gone.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLGradient g(BLLinearGradientValues(0, 0, 100, 0));
  g.add_stop(0.0, BLRgba32(0xFFFF0000u));
  g.add_stop(1.0, BLRgba32(0xFF0000FFu));

  BLResult r = g.replace_stop(0, 2.0, BLRgba32(0xFFFFFFFFu));
  printf("failed=%d stops=%zu (expected 2)\n", r != BL_SUCCESS, g.size()); // Prints failed=1 stops=1.
}
```

**Cause:** if the offset changes, `bl_gradient_replace_stop_rgba64()` removes the stop and then calls
`bl_gradient_add_stop_rgba64()`, which is the first function that checks the offset.

**Suggested fix:** check it at the start of `bl_gradient_replace_stop_rgba64()`, next to the check of the index:

```cpp
if (BL_UNLIKELY(!(offset >= 0.0 && offset <= 1.0)))
  return bl_make_error(BL_ERROR_INVALID_VALUE);
```

With this change the gradient keeps both stops on both branches.

Environment: Linux x86-64, GCC 15.2, `BLEND2D_NO_JIT=ON`, `-fsanitize=address,undefined`.

---

## Report 7: PIN_LIGHT with AVX-512 (B9)

**Title:** `BL_COMP_OP_PIN_LIGHT` crashes with an illegal instruction on AVX-512 (XRGB32 target, opaque source)

Drawing with `PIN_LIGHT` on an `XRGB32` image crashes in the JIT compiled pipeline if the source is opaque, there is no
global alpha, and the CPU supports AVX-512. Solid colors, gradients and image blits are affected.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLImage image(64, 64, BL_FORMAT_XRGB32);
  BLContext ctx(image);
  ctx.fill_all(BLRgba32(0xFF406090u));

  ctx.set_comp_op(BL_COMP_OP_PIN_LIGHT);
  ctx.fill_all(BLRgba32(0xFFC04020u)); // Crashes here.
  ctx.end();

  BLImageData data;
  image.get_data(&data);
  printf("%08X (expected FF816040)\n", static_cast<const uint32_t*>(data.pixel_data)[0]);
}
```

**Cause:** the variant without source and destination alpha uses `v_blendv_u8()`. With AVX-512 the vectors are 512-bit,
but asmjit always emits `vpblendvb`, which only exists for 128-bit and 256-bit vectors.

**Suggested fix:** no blend is needed, because `max(min(Dc, 2.Sc), 2.Sc - 1)` gives the same result in both cases. In
`compoppart.cpp` (on `dev` `comp_op_part.cpp`), replace everything after the first `v_slli_i16()` of that variant:

```cpp
pc->v_slli_i16(sv, sv, 1);                                                    // 2.Sc
pc->v_min_i16(dv, dv, sv);                                                    // min(Dc, 2.Sc)
pc->v_sub_i16(sv, sv, pc->simd_const(&ct.p_00FF00FF00FF00FF, Bcst::kNA, sv)); // 2.Sc - 1
pc->v_max_i16(dv, dv, sv);                                                    // max(min(Dc, 2.Sc), 2.Sc - 1)

out.uc.init(dv);
```

With this change the program prints the expected color on both branches. It's also faster than before with SSE2, SSE4.1
and AVX2.

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.

---

## Report 8: asmjit v_blendv_u8 with 512-bit vectors (cause of B9)

**Title:** `UniCompiler::v_blendv_u8()` emits an invalid instruction if the vectors are 512-bit

`UniOpVVVV::kBlendV_U8` always emits `vpblendvb` if AVX is available (`uni_compiler_x86.cpp`). This instruction has no
EVEX form, so 512-bit vectors cannot be used, but there is no error: the generated code fails with an illegal instruction.

The assembler accepts the operands as well:

```cpp
#include <asmjit/ujit.h>
#include <stdio.h>

using namespace asmjit;

int main() {
  JitRuntime rt;
  CodeHolder code;
  code.init(rt.environment(), rt.cpu_features());

  x86::Assembler a(&code);
  Error err = a.vpblendvb(x86::zmm0, x86::zmm1, x86::zmm2, x86::zmm3);
  printf("error=%u size=%zu\n", unsigned(err), code.code_size()); // Prints error=0 size=7.
}
```

**Possible fix:** for 512-bit vectors, move the mask to a K register (`vpmovb2m`) and use `vpblendmb`, or use
`vpternlogd` if the mask is always all zeros or all ones per byte.

Tested on c5e044a. Blend2D runs into this with `BL_COMP_OP_PIN_LIGHT`.

Environment: Linux x86-64, GCC 15.2, AMD Zen 5 CPU.

---

## Report 9: MINUS with AVX-512 (B10)

**Title:** `BL_COMP_OP_MINUS` doesn't draw the interior of circles and paths on AVX-512

If the CPU supports AVX-512, filling a circle or a path with `MINUS` only draws its edges and a few pixels next to them.
The interior stays unchanged. This affects solid colors and gradients, on `PRGB32` and `XRGB32` images. Rectangles are fine,
and so are CPUs without AVX-512.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLImage image(64, 64, BL_FORMAT_PRGB32);
  BLContext ctx(image);
  ctx.fill_all(BLRgba32(0xFFC0C0C0u));

  ctx.set_comp_op(BL_COMP_OP_MINUS);
  ctx.fill_circle(32, 32, 30, BLRgba32(0xFF204060u));
  ctx.end();

  BLImageData data;
  image.get_data(&data);
  const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + 32 * data.stride);
  printf("%08X (expected FFA08060)\n", row[32]); // Prints FFC0C0C0.
}
```

**Cause:** the `MINUS` variant with mask and destination alpha changes `vm`, even if the coverage is immutable, and
restores it with 256-bit instructions. `FillAnalyticPart` keeps the coverage of 8 pixels in a 512-bit register, and the
restore clears its upper half. The pixels that follow then look like they are not covered, so they are skipped.

**Suggested fix:** don't change `vm`. In `compoppart.cpp` (on `dev` `comp_op_part.cpp`), use `xv`, which is free at that
point, and remove the code that restores `vm[0]`:

```cpp
pc->vZeroAlphaW(xv, vm);
pc->v_inv255_u16(xv, xv);
pc->v_mul_u16(yv, yv, xv);
```

With this change the program prints the expected color on both branches.

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.

---

## Report 10: SRC_IN and SRC_OUT at the right edge with SSE (B12)

**Title:** `SRC_IN` and `SRC_OUT` draw wrong pixels at the right edge of `PRGB32` images without AVX

If a circle or path crosses the right edge of a `PRGB32` image and the image width modulo 4 is 2 or 3, the last one or two
pixels of each row get wrong colors. This needs a JIT pipeline without AVX. `SRC_ATOP` and `XOR` are affected as well if the
source is opaque. It happens with solid colors, gradients and patterns.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLImage image(63, 64, BL_FORMAT_PRGB32);

  BLContextCreateInfo info {};
  info.flags = BL_CONTEXT_CREATE_FLAG_ISOLATED_JIT_RUNTIME | BL_CONTEXT_CREATE_FLAG_OVERRIDE_CPU_FEATURES;
  info.cpu_features = BL_RUNTIME_CPU_FEATURE_X86_SSE4_1;

  BLContext ctx(image, info);
  ctx.fill_all(BLRgba32(0xFF808080u));

  ctx.set_comp_op(BL_COMP_OP_SRC_IN);
  ctx.fill_circle(50, 32, 30, BLRgba32(0xFF305020u));
  ctx.end();

  BLImageData data;
  image.get_data(&data);
  const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + 32 * data.stride);

  // Prints FF305020 00FF0030 000000FF.
  printf("%08X %08X %08X (expected FF305020 three times)\n", row[60], row[61], row[62]);
}
```

**Cause:** the last pixels of a row are drawn one by one from `_partial_pixel`. For an immutable unpacked pixel,
`CompOpPart::src_fetch()` returns the packed register of `_partial_pixel`, and `satisfy_pixels()` then unpacks it. Without
AVX this is done in place, so `_partial_pixel` is destroyed for the pixels that follow.

**Suggested fix:** in the partial mode of `CompOpPart::src_fetch()`, always unpack to a new register:

```cpp
if (bl_test_flag(flags, PixelFlags::kUC)) {
  pc->new_vec128_array(p.uc, 1, "uc");
  pc->v_cvt_u8_lo_to_u16(p.uc[0], _partial_pixel.pc[0]);
}
else if (!bl_test_flag(flags, PixelFlags::kImmutable)) {
  pc->new_vec128_array(p.pc, 1, "pc");
  pc->v_mov(p.pc[0], _partial_pixel.pc[0]);
}
else {
  p.pc.init(_partial_pixel.pc[0]);
}
```

With this change the program prints the expected colors on both branches.

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.

---

## Report 11: MINUS with solid colors gets the wrong alpha (B15)

**Title:** `BL_COMP_OP_MINUS` ignores global alpha and coverage in the alpha channel of solid colors

If a solid color is drawn with `MINUS` to a `PRGB32` image, the alpha channel is calculated without the mask
(global alpha and coverage): `Da' = Da + Sa.(1 - Da)` instead of `Da' = Da + Sa.m.(1 - Da)`. This happens with global or fill alpha
below 1, and also at full alpha in rows that are partly covered, such as the top or bottom row of a rectangle with
fractional coordinates. The color channels are correct, and so are gradients and patterns. All x86 CPU feature levels are
affected.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLImage image(16, 16, BL_FORMAT_PRGB32);

  BLContext ctx(image);
  ctx.clear_all();
  ctx.set_comp_op(BL_COMP_OP_MINUS);

  ctx.set_global_alpha(0.2);
  ctx.fill_rect(BLRect(0, 0, 16, 8), BLRgba32(0xFFFFFFFFu));

  ctx.set_global_alpha(1.0);
  ctx.fill_rect(BLRect(0, 8, 16, 0.5), BLRgba32(0xFFFFFFFFu));
  ctx.end();

  BLImageData data;
  image.get_data(&data);
  const uint8_t* pixels = static_cast<const uint8_t*>(data.pixel_data);

  // Prints FF333333 FF7F7F7F.
  printf("%08X (expected 33333333)\n", *reinterpret_cast<const uint32_t*>(pixels));
  printf("%08X (expected 7F7F7F7F)\n", *reinterpret_cast<const uint32_t*>(pixels + 8 * data.stride));
}
```

**Cause:** the solid `MINUS` path for constant masks sets the alpha channel of `vm` to 255 and of `vn` to 0. The path for
variable masks and the comments in `compopsimplifyimpl_p.h` use the formula with `m`.

**Suggested fix:** remove these three lines from the `MINUS` part of the constant mask initialization in `compoppart.cpp`
(on `dev` `comp_op_part.cpp`):

```cpp
pc->vZeroAlphaW(o.vm, o.vm);
pc->vZeroAlphaW(o.vn, o.vn);
pc->vFillAlpha255W(o.vm, o.vm);
```

With this change the program prints the expected colors on both branches.

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.

---

## Report 12: rotated and skewed radial gradients are shifted (B16)

**Title:** Radial gradients are shifted by up to 1.4 pixels if they are rotated or skewed

If a radial gradient is rotated or skewed, it is not drawn at the right position. A rotation by an angle shifts it by
`sqrt(2) * |sin(angle)|` pixels. This is best visible with small gradients and hard color stops. It happens with and without
JIT. Gradients that are only translated or scaled are correct, and so are linear and conic gradients.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLImage image(64, 64, BL_FORMAT_PRGB32);
  BLContext ctx(image);

  // The gradient has the same color in all directions, so its rotation must have no effect.
  BLGradient gradient(BLRadialGradientValues(0, 0, 0, 0, 12));
  gradient.add_stop(0.0, BLRgba32(0xFFFFFFFFu));
  gradient.add_stop(1.0, BLRgba32(0xFF000000u));

  ctx.translate(32, 32);
  ctx.rotate(1.5707963267948966);
  ctx.fill_all(gradient);
  ctx.end();

  BLImageData data;
  image.get_data(&data);

  // Prints 210 222 222 240, these are the 4 pixels around the center.
  for (int y = 31; y < 33; y++)
    for (int x = 31; x < 33; x++)
      printf("%u ", static_cast<const uint8_t*>(data.pixel_data)[y * data.stride + x * 4]);
  printf("(expected 4 equal values)\n");
}
```

**Cause:** `init_radial_gradient()` in `pipedefs.cpp` (on `dev` `pipe_defs.cpp`) adds half a pixel in both directions, but
uses the wrong elements of the inverted matrix: `xy` and `yx` are swapped.

**Suggested fix:**

```cpp
BLPoint tp = BLPoint(inv.m20 + (xx + yx) * 0.5, inv.m21 + (xy + yy) * 0.5) - fp;
```

With this change the program prints 240 four times on both branches.

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.

---

## Report 13: the unused byte of XRGB32 is used as alpha (B18)

**Title:** JIT uses the unused byte of XRGB32 pixels as alpha

The unused byte of `BL_FORMAT_XRGB32` pixels should be ignored, but the JIT pipelines use it as alpha in some cases. This is
not visible if the byte is 255, but images from other sources often have 0 there:

* **XRGB32 patterns:** nearly all composition operators are affected, including `SRC_OVER` and `SRC_COPY`. An opaque image
  becomes transparent on a `PRGB32` target.
* **XRGB32 targets:** `COLOR_BURN`, `COLOR_DODGE`, `DIFFERENCE`, `HARD_LIGHT`, `LINEAR_LIGHT`, `SOFT_LIGHT` and `MINUS` give
  wrong colors.

It happens at all CPU feature levels from SSE2 to AVX-512, and not without JIT.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>
#include <initializer_list>

static void fill(BLImage& image, uint32_t pixel) {
  BLImageData data;
  image.make_mutable(&data);
  for (int i = 0; i < 4; i++)
    static_cast<uint32_t*>(data.pixel_data)[i] = pixel;
}

static void print(const char* name, const BLImage& image, uint32_t mask) {
  BLImageData data;
  image.get_data(&data);
  printf("%s: %08X\n", name, static_cast<const uint32_t*>(data.pixel_data)[0] & mask);
}

int main() {
  // The most significant byte of XRGB32 pixels is not used, so its value must have no effect.
  for (uint32_t unused : { 0xFF000000u, 0x00000000u }) {
    BLImage src(4, 1, BL_FORMAT_XRGB32);
    fill(src, unused | 0x204060u);

    // XRGB32 as a source.
    BLImage a(4, 1, BL_FORMAT_PRGB32);
    BLContext ctx(a);
    ctx.clear_all();
    ctx.fill_all(BLPattern(src, BL_EXTEND_MODE_REFLECT));
    ctx.end();
    print("SRC_OVER", a, 0xFFFFFFFFu);

    // XRGB32 as a destination.
    BLImage b(4, 1, BL_FORMAT_XRGB32);
    fill(b, unused | 0x8090A0u);
    ctx.begin(b);
    ctx.set_comp_op(BL_COMP_OP_MINUS);
    ctx.fill_all(BLRgba32(0x80402010u));
    ctx.end();
    print("MINUS", b, 0x00FFFFFFu);
  }
}
```

The results should be the same for both values of the byte:

| Unused byte | `SRC_OVER` | `MINUS` |
|---|---|---|
| FF | `FF204060` | `00608098` |
| 00 | `00204060` (wrong) | `008090A0` (wrong) |

**Causes and suggested fix** (file names of `master`):

1. `fetch_pixel()` in `fetchutilspixelaccess.cpp` doesn't set the alpha channel when it loads a single XRGB32 pixel.
   `fetch_pixels()` does it for more pixels. Add this after `pc->v_loada32(p.pc[0], s_mem);` in the case
   "RGBA32 <- PRGB32 | XRGB32":

   ```cpp
   if (f_info.format() == FormatExt::kXRGB32) {
     fill_alpha_channel(pc, p);
   }
   ```

2. The simple and affine pattern parts in `fetchpatternpart.cpp` don't set it if they load RGBA32 pixels without
   `fetch_pixel()` or `fetch_pixels()`. Add this before each `FetchUtils::satisfy_pixels(pc, p, flags);`, except those
   directly after `fetch_pixel()` or `x_assign_unpacked_alpha_values()` (11 places):

   ```cpp
   if (format() == FormatExt::kXRGB32) {
     FetchUtils::fill_alpha_channel(pc, p);
   }
   ```

3. `minus()` in `compopsimplifyimpl_p.h` replaces an XRGB32 destination with PRGB32, so the destination alpha is used.
   `compoppart.cpp` already has the code for destinations without alpha. Remove the line for XRGB32 and PRGB32, and keep
   XRGB32 in the other two:

   ```cpp
   d == Fmt::kXRGB32 && s == Fmt::kFRGB32 ? minus(Fmt::kXRGB32, Fmt::kPRGB32) :
   d == Fmt::kXRGB32 && s == Fmt::kXRGB32 ? minus(Fmt::kXRGB32, Fmt::kPRGB32) :
   ```

With these changes the program prints the values of the first row twice on both branches.

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.

---

## Report 14: SRC_OUT and XOR ignore global alpha on A8 images (B19)

**Title:** SRC_OUT and XOR ignore global alpha when an opaque source is drawn to an A8 image

If the source is opaque (solid color, gradient or `XRGB32` image) and the target is `BL_FORMAT_A8`, `SRC_OUT` and `XOR`
ignore the coverage of rectangles and image blits. This affects global alpha, and also the partly covered first and last row
of rectangles at fractional positions. The result can be wrong by up to 254 levels. It happens with JIT at all CPU feature
levels from SSE2 to AVX-512. Paths and `fill_mask()` are correct.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>
#include <string.h>

int main() {
  BLImage image(35, 1, BL_FORMAT_A8);
  BLImageData data;
  image.make_mutable(&data);
  memset(data.pixel_data, 100, 35);

  BLContext ctx(image);
  ctx.set_comp_op(BL_COMP_OP_XOR);
  ctx.set_global_alpha(0.6);
  ctx.fill_all(BLRgba32(0xFFFFFFFFu));
  ctx.end();

  // Prints 155, expected is 133: 100 * (1 - 0.6) + (255 - 100) * 0.6.
  image.get_data(&data);
  for (int i = 0; i < 35; i++)
    printf("%u ", static_cast<const uint8_t*>(data.pixel_data)[i]);
  printf("\n");
}
```

**Cause:** these operators are simplified to `CompOpExt::kAlphaInv`. `c_mask_init_a8()` in `compoppart.cpp` (on `dev`
`comp_op_part.cpp`) only creates the vector mask `_mask->vm` if the source is not solid. `kAlphaInv` has no optimized path
for solid sources, so `v_mask_proc_a8_vec()` is called without a mask and inverts the destination completely.

**Suggested fix:** in `c_mask_init_a8()`, replace the `else` before `if (sm.is_valid() && !vm.is_valid() && max_pixels() > 1)`
with:

```cpp
if (!src_part()->is_solid() || is_alpha_inv()) {
```

With this change the program prints 133 on both branches.

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.

---

## Report 15: conic gradients get wrong angles when rotated and stretched (B20)

**Title:** Conic gradients have wrong angles if a rotation is combined with non-uniform scaling or mirroring

If the transformation of a conic gradient combines a rotation with non-uniform scaling or with mirroring, its colors are
drawn at wrong angles. It happens with and without JIT. Gradients that are only translated, scaled, rotated, skewed or
mirrored are correct.

Tested on `master` (58ca946, v0.21.3) and `dev` (f4ac0ed), with identical results.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>
#include <initializer_list>

int main() {
  BLImage image(64, 64, BL_FORMAT_PRGB32);
  BLContext ctx(image);

  // Black at the angle of 0 degrees, white at 180 degrees.
  BLGradient gradient(BLConicGradientValues(0, 0, 0));
  gradient.add_stop(0.0, BLRgba32(0xFF000000u));
  gradient.add_stop(0.5, BLRgba32(0xFFFFFFFFu));
  gradient.add_stop(1.0, BLRgba32(0xFF000000u));

  BLMatrix2D m = BLMatrix2D::make_translation(32, 32);
  m.rotate(0.5);
  m.scale(2.0, 0.5);

  ctx.apply_transform(m);
  ctx.fill_all(gradient);
  ctx.end();

  BLImageData data;
  image.get_data(&data);

  // These points have angles of 0, 90, and 180 degrees before the transformation.
  for (BLPoint pt : { BLPoint(12, 0), BLPoint(0, 48), BLPoint(-12, 0) }) {
    BLPoint p = m.map_point(pt);
    printf("%u ", static_cast<const uint8_t*>(data.pixel_data)[int(p.y) * data.stride + int(p.x) * 4]);
  }

  // Prints 64 119 208.
  printf("(expected about 0 128 255)\n");
}
```

**Cause:** `init_conic_gradient()` in `pipedefs.cpp` (on `dev` `pipe_defs.cpp`) rotates the transformation so that `inv.m01`
is zero, because the fetchers don't use `inv.m01`. The angle is calculated from the transformed X axis, but it must be the
angle of the inverted matrix. These angles are only the same if there is no non-uniform scaling or mirroring.

**Suggested fix:** replace the calculation of `v` and `matrix_angle` with:

```cpp
double sign = transform.determinant() < 0.0 ? -1.0 : 1.0;
double matrix_angle = atan2(transform.m01 * sign, transform.m11 * sign);
```

With this change the program prints 2 127 253 on both branches.

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.

---

## Report 16: conic gradients with a fractional repeat start at the wrong angle (B21)

**Title:** Conic gradients with a fractional repeat have wrong colors before the start angle

If the repeat of a conic gradient isn't a whole number, pixels between the angle of zero and the start angle of the
gradient have wrong colors. It affects the JIT and the reference pipeline. A start angle of zero is right.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>
#include <initializer_list>

int main() {
  BLImage image(64, 64, BL_FORMAT_PRGB32);
  BLContext ctx(image);

  // Goes from black to white 1.5 times, starts at the angle of 90 degrees.
  BLGradient gradient(BLConicGradientValues(32, 32, 1.5707963267948966, 1.5));
  gradient.add_stop(0.0, BLRgba32(0xFF000000u));
  gradient.add_stop(1.0, BLRgba32(0xFFFFFFFFu));

  ctx.fill_all(gradient);
  ctx.end();

  BLImageData data;
  image.get_data(&data);

  // These points are 45, 135, 225, and 315 degrees after the start angle.
  for (BLPointI p : { BLPointI(12, 51), BLPointI(12, 12), BLPointI(51, 12), BLPointI(51, 51) }) {
    printf("%u ", static_cast<const uint8_t*>(data.pixel_data)[p.y * data.stride + p.x * 4]);
  }

  // Prints 47 144 239 208.
  printf("(expected about 48 143 239 80)\n");
}
```

**Cause:** the fetchers calculate the table index as `angle * lut_size * repeat + offset`, which is negative for pixels
before the start angle. Masking the index by `rori` only wraps it properly if `repeat` is a whole number.

**Suggested fix:** add `lut_size * repeat` to negative indexes before masking. `conic.maxi` is always `INT32_MAX` and
clamping by it has no effect, so it can be replaced by the value to add. In `init_conic_gradient()`:

```cpp
fetch_data.conic.wrap = Math::frac(repeat) != 0.0 ? float(repeated_lut_size) : 0.0f;
```

In the reference pipeline (`FetchConicGradient::fetch()`):

```cpp
if (Math::nearby_to_int(v) < 0)
  v += _wrap;

uint32_t idx = uint32_t(Math::nearby_to_int(v)) & uint32_t(_rori);
```

In the JIT pipeline (`FetchConicGradientPart::fetch()`, the same with `s_add_f32` for a single pixel):

```cpp
pc->v_cvt_round_f32_to_i32(t0, t1);
pc->v_srai_i32(t0, t0, 31);
pc->v_and_f32(t0, t0, f->wrap.clone_as(t0));
pc->v_add_f32(t1, t1, t0);

pc->v_cvt_round_f32_to_i32(t1, t1);
pc->v_and_i32(t1, t1, f->rori.clone_as(t1));
```

With this change the program prints 47 144 239 80 on both branches. The output of gradients with a whole number of repeats
didn't change in our tests on 0.21.x. Filling with conic gradients was up to 9% slower (AVX2, AVX-512).

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.

---

## Report 17: radial gradients with a larger focal circle (B22)

**Title:** Radial gradients are wrong if the focal radius is greater than the outer radius

If the outer circle of a radial gradient is inside of its focal circle, most pixels have a wrong color, often all of them
the same one. It affects the JIT and the reference pipeline.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLImage image(100, 1, BL_FORMAT_PRGB32);
  BLContext ctx(image);

  // Goes from white at the radius of 50 to black at the radius of 10.
  BLGradient gradient(BLRadialGradientValues(0.0, 0.5, 0.0, 0.5, 10.0, 50.0));
  gradient.add_stop(0.0, BLRgba32(0xFFFFFFFFu));
  gradient.add_stop(1.0, BLRgba32(0xFF000000u));

  ctx.fill_all(gradient);
  ctx.end();

  BLImageData data;
  image.get_data(&data);

  for (int x = 5; x < 60; x += 10) {
    printf("%u ", static_cast<const uint8_t*>(data.pixel_data)[x * 4]);
  }

  // Prints 0 0 0 0 0 0.
  printf("(expected about 0 35 99 163 226 255)\n");
}
```

**Cause:** two circles of the gradient cross each point, and the fetchers always use the one that has the greater position
(`-b / 2a + sqrt(d) * |1 / 2a|`). If the outer circle is inside of the focal circle, that one has a negative radius, so the
other one must be used. `init_radial_gradient()` also doesn't handle circles that touch each other in this case, because it
compares the distance of their centers with `dr`, which is negative. `a` is then zero, or nearly zero.

**Suggested fix:** store a sign and multiply the square root by it. In `init_radial_gradient()`, also use `bl_abs(dr)` to
calculate `dist_from_border`, `dp0`, and `dp1`:

```cpp
fetch_data.radial.f32_sign = a > 0.0 && dr < 0.0 ? -1.0f : 1.0f;
```

In the reference pipeline (`FetchRadialGradient::fetch()`):

```cpp
float v = Math::madd(a, _sign, Math::madd(_x, _bd, _b));
```

In the JIT pipeline (`FetchRadialGradientPart::fetch()`), replace the addition of the square root, for example:

```cpp
pc->v_madd_f32(v_idx, v0, f->sign, v_idx);
```

With this change the program prints 0 35 99 163 227 255 on both branches. The output of other radial gradients didn't
change in our tests on 0.21.x. Filling with radial gradients was up to 3% slower with AVX2 and AVX-512, and 4 to 6% with SSE2
and without the JIT.

**Also in `FetchRadialGradientPart::fetch()`:** the code that fetches 8 pixels with 128-bit vectors doesn't add
`f->bd * x + f->b` to the second half (`vIdx1`). It's never used at the moment, because radial gradients are limited to 4
pixels in this case.

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.

---

## Report 18: conic gradients with a negative repeat (B23)

**Title:** Conic gradients are wrong if the repeat is negative

If the repeat of a conic gradient is negative, a large part of the circle has wrong colors (38% of the pixels with -1, almost
all of them with some fractional values). It affects the JIT and the reference pipeline. The documentation doesn't say
whether a negative repeat is allowed. We expected the stops to run in the opposite direction from the start angle.

```cpp
#include <blend2d/blend2d.h>
#include <stdio.h>

int main() {
  BLImage image(100, 100, BL_FORMAT_PRGB32);
  BLContext ctx(image);

  // Goes from white to black in the opposite direction than with a repeat of 1.
  BLGradient gradient(BLConicGradientValues(50.0, 50.0, 0.0, -1.0));
  gradient.add_stop(0.0, BLRgba32(0xFFFFFFFFu));
  gradient.add_stop(1.0, BLRgba32(0xFF000000u));

  ctx.fill_all(gradient);
  ctx.end();

  BLImageData data;
  image.get_data(&data);

  // Pixels at about 45, 135, 225, and 315 degrees.
  static const int points[4][2] = { { 80, 80 }, { 19, 80 }, { 19, 19 }, { 80, 19 } };
  for (const int* p : points) {
    printf("%u ", static_cast<const uint8_t*>(data.pixel_data)[p[1] * data.stride + p[0] * 4]);
  }

  // Prints 223 95 95 223.
  printf("(expected about 32 96 159 223)\n");
}
```

**Cause:** `init_conic_gradient()` multiplies all angle constants (`q_coeff`, `n_div_1_2_4`, `offset`) by the repeat, so they
are negative. The fetchers move the angle to the right quadrant by subtracting these constants and using `abs()`, which only
works if they are positive.

**Suggested fix:** use the absolute value of the repeat in `init_conic_gradient()`, and store a mask that reverses the index:

```cpp
double repeated_lut_size = lut_size_d * bl_abs(repeat);
...
fetch_data.conic.reverse = repeat < 0.0 ? 0xFFFFFFFFu : 0u;
```

In the reference pipeline (`FetchConicGradient::fetch()`):

```cpp
uint32_t idx = (uint32_t(bl_min<int32_t>(Math::nearby_to_int(v), _maxi)) ^ _reverse) & uint32_t(_rori);
```

In the JIT pipeline (`FetchConicGradientPart::fetch()`), before both places that apply `f->rori`:

```cpp
pc->v_xor_i32(t1, t1, f->reverse.clone_as(t1));
```

With this change the program prints 32 95 160 223 on both branches. The output of gradients with a positive repeat didn't
change in our tests on 0.21.x. Filling with conic gradients was 1 to 3% slower with the JIT. If negative repeats are not
meant to be supported, a note in the documentation would be enough.

Environment: Linux x86-64, GCC 15.2, JIT enabled, asmjit c5e044a, AMD Zen 5 CPU.
