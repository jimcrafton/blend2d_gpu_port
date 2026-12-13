# Design proposal: image cache (blits and pattern styles)

Status: **approved 2026-12-12 (option B, all recommendations), built as task 6.11 on 2026-12-13.** Results:
`docs/benchmark-task-6.9.md` section 11. Deviations from this proposal are listed in section 7; the hash strength
review, the prototypes and the decision (verify by default, opt-in tracking) in sections 8 and 9.

## 1. What an image draw costs today

`bl_d3d12_raster_upload_source()` (`d3d12raster.cpp`) copies the sampled area of the image into the upload ring for
**every** draw, and the fine pass reads it from there (`g_image`, t0, a root SRV over the whole upload ring). The
upload ring is an UPLOAD heap: system memory, write-combined for the CPU. The backend picks the high-performance
adapter, on this machine a discrete GPU (RTX 4070 Ti SUPER), so **every image sample crosses PCIe**.

Measured (bench, 60 frames, 3 runs, medians, ms per frame). "No copy" is a temporary experiment that skipped the pixel
copy (wrong pictures, right timing); it was reverted.

| Workload | rec 6.10 | rec, no copy | frame 6.10 | frame, no copy | GPU batch | raster pass | upload KB/frame |
| :-- | --: | --: | --: | --: | --: | --: | --: |
| icons-32 (400 x 32x32 blits) | 0.36 | 0.16 | 0.49 | 0.36 | 0.18 | 0.10 | 1832 |
| icons-scaled (400, bilinear) | 0.38 | 0.16 | 0.50 | 0.36 | 0.18 | 0.10 | 1832 |
| panels-256 (15 x 256x256) | 0.13 | 0.01 | 0.45 | 0.33 | 0.24 | 0.19 | 3871 |

* **CPU:** the copy is 55-60% of the recording time of the icon frames (0.20 ms of 0.36), 90% for the panels.
* **GPU:** the panels' raster pass reads 3.9 MB of pixels per frame from system memory. At the ~25 GB/s of PCIe 4.0 x16
  that alone is ~0.16 ms of the 0.19 ms raster pass; from video memory it would be a few microseconds. Not measured
  yet (it needs the cache); step 1 of the build measures it.
* Without the copy, both frame types become GPU-bound (wait grows), so the frame gains are smaller than the recording
  gains unless the GPU reads also get cheaper.

## 2. The hard part: knowing that a cached image hasn't changed

A Blend2D image has no version counter or change notification (`BLImageImpl`: pixels, stride, size, format, flags).
newui blits both kinds of image (see `src/`):

* **Unchanging:** icons (`items.cpp`), decoded images wrapped in patterns (`graphics.cpp`, `viewstyle.cpp`), the
  underlay source.
* **Redrawn every paint:** the text image (`text.cpp`), masks (`shapes.cpp`), the popup buffer (`popuptool.cpp`) and
  the themed image (`viewstyle.cpp`), which GDI's `DrawThemeBackground` writes behind Blend2D's back (an external-data
  image).

A cache must never return stale pixels for the second kind and should cost them little.

### Option A - identity with copy-on-write pinning
Key the cache by the image impl pointer and keep a strong reference to the image. While the cache holds that reference
the image is shared, so Blend2D's own writers (`make_mutable()`, a `BLContext` on the image) copy instead of writing in
place, and the cached pixels stay correct. Lookup costs nothing.

* External-data images (GDI DIBs) must be excluded: they are written without Blend2D.
* **Trap:** an image that the app keeps and redraws every paint (a member `BLImage`) gets a full CPU copy on every
  redraw because of our reference: an app-side slowdown outside the backend, the opposite of the goal. No admission
  rule can tell "redrawn" from "unchanged" without looking at the pixels.
* A pointer the app took from an earlier `make_mutable()` and keeps writing through would be missed (misuse, but
  silent).

### Option B - content hash (recommended)
Hash the sampled area's pixels on every image draw; the key is (128-bit hash, width, height, format). A hit uses the
cached copy in video memory: no upload, no PCIe reads by the GPU. Correct for every kind of image, including external
ones, with no API change and no effect on the app.

* **Cost:** the CPU still reads the pixels once per draw. A 4-lane 64-bit multiply-xor hash reads well above the speed
  of a write-combined copy, and repeated small images are in the CPU cache: estimate 0.02-0.05 ms for icons-32 (vs
  0.20 for the copy). For large images the hash costs about what the copy costs; the gain is then the GPU side and the
  upload ring space.
* **Correctness is probabilistic:** two different images with the same 128-bit hash and the same size would collide.
  At ~2^-128 per pair this is far below hardware error rates, but it is not the exact kind of guarantee the rest of the
  backend gives. Your call (question 2).
* **Redrawn images:** their content changes, so their hash never repeats. Admission on the **second sighting** of a
  hash (a small table of recently seen hashes) keeps them out of the cache: they pay the hash only.

### Option D - opt-in API
`bl_d3d12_surface_retain_image(surface, image)` or similar, which the app calls for images it promises not to change.
Exact and cheap, but needs newui changes and is easy to get wrong in the app. Could be added later on top of B for the
rare large image whose hash cost matters.

## 3. Proposed design (option B)

* **Owner:** `BLD3D12SurfaceImpl`, like the glyph cache (newui creates a context per paint).
* **GPU memory:** a fixed 64 MB DEFAULT-heap buffer (video memory), bound as a second root SRV `g_image_cache` (t1) of
  the merged pipeline. The style record gets a flag bit: pixels are in `g_image_cache` at `image_base` instead of
  `g_image`. The flag is the same for every pixel of a draw, so the branch is cheap.
* **Table:** open addressing on the hash (4096 slots), entry = hash, size, format, offset, generation. Plus a 4096-slot
  "seen once" table of hashes for admission.
* **Draw:** hash the area; on a hit, write only the style record (offset in the cache). On a miss, upload as today
  (the draw reads from the upload ring); if the hash was seen before and the image is at most 1/8 of the cache,
  allocate space in the cache and record a `CopyBufferRegion` from the upload ring to the cache so the next draws hit.
* **Ordering:** the pending copies of a group are recorded when the group closes, before its passes, with one barrier
  pair (COPY_DEST -> NON_PIXEL_SHADER_RESOURCE). A draw never reads a cache region its own group writes.
* **Full cache:** bump allocation; when it doesn't fit, submit the open batch, wait for the batches in flight (their
  draws may read the cache), and clear everything (generation counter), like the glyph cache. Counted in the profile.
* **Scope:** blits and pattern styles, PRGB32/XRGB32 (what the shader supports). Gradient tables (1-8 KB per draw)
  could use the same path later; not included.
* **Debug interface:** profile counters `image_hits`, `image_misses`, `image_inserts`, `image_cache_clears`; a limit
  API like `bl_d3d12_surface_set_glyph_cache_limit()` for the tests.
* **Allocation:** the buffer and tables are created once with the surface; nothing is allocated per draw.

## 4. Tests

* Hits and misses: the same image drawn twice in a frame and across contexts; inserted on the second sighting only.
* Changed pixels are never served stale: redraw an image in place between blits (same impl), also an external-data
  image written directly through its pointer; compare with the CPU context each time.
* Same pixels in different `BLImage` objects share an entry; a different size or format with the same bytes doesn't.
* Sub-areas (pattern area, blit with a source rect) hash only the area.
* Full cache: a small limit forces clears while batches are in flight; the pictures stay identical to the CPU context.
* Cached vs uncached pictures are **byte-identical** (same pixels, same sampling, only where they are read from).
* Bench: icons-32, icons-scaled, panels-256, ui-frame; all frames byte-identical to the previous output.

## 5. Expected result

| Workload | rec now | rec expected | frame now | frame expected |
| :-- | --: | --: | --: | --: |
| icons-32 | 0.36 | ~0.19 | 0.49 | ~0.34 (GPU-bound) |
| panels-256 | 0.13 | ~0.10 (hash ~ copy) | 0.45 | ~0.20-0.30 if the PCIe reads were the raster cost |

## 6. Questions

1. **Option B (content hash, automatic)**, A (identity pinning) or D (opt-in API)? I recommend B.
2. Is a 128-bit content hash acceptable as the equality test (section 2, option B)?
3. Cache size: fixed 64 MB of video memory (like the glyph cache's fixed size) or a `BLD3D12SurfaceCreateInfo` field?
4. Gradient tables: leave out for now (recommended) or include?
5. Tracker row 6.11?

Answered 2026-12-12: "agreed with your recommendations, go ahead with option B as 6.11" (B; the 128-bit hash;
fixed 64 MB; gradient tables later; row 6.11).

## 7. As built (2026-12-13): deviations

* **Hash strength.** Section 2 said ~2^-128 per pair of images. The first hash had that property (two independent
  families of multiply rounds on every word) but ran at ~9 GB/s, no faster than the copy it replaces: no CPU gain on
  icons-32 and panels-256 recording 0.13 -> 0.44 ms. The hash in use is an SSE2 accumulation in the style of XXH3
  (~40 GB/s), still with a 128-bit result, but its eight 64-bit lanes can each collide on their own: the bound per
  pair of same-size images is about **2^-64** (the construction of XXH128). The scalar two-family hash remains as the
  fallback for non-x86-64 builds. If you want the stronger bound back on x86-64, it costs the CPU gain (see the bench).
* **Full cache.** No wait for the GPU: when the cache fills up, lookups stop and it is cleared at the first batch
  opened after the GPU completed the batch that was open at that time (fence value). Draws in between upload as before.
* **Test scene change.** The `d3d12_surface` scene "upload ring exhaustion" blitted one 4 MB image 48 times; the cache
  now catches the repeats, so each blit samples another area of the image to keep exhausting the upload ring.

## 8. Prototypes compared (2026-12-13): verify vs tracked images

The review of the hash strength looked at what others do. 2D rasterizers don't hash pixels: Skia keys GPU copies by a
generation ID bumped by `notifyPixelsChanged()`, Cairo requires `cairo_surface_flush()` / `cairo_surface_mark_dirty()`
around direct pixel writes, Vello keys its atlas by the image data's id and is adding `mark_override_image_dirty()`,
Qt uses `QImage::cacheKey()`. Content hashing is what emulators do (Dolphin: xxhash64 over every byte since 2015;
PPSSPP: address + palette hash + data hash, 96 bits), where nothing reports changes. ZFS deduplication (`verify`)
compares the bytes when two hashes match, which makes a weak hash safe. Two prototypes were built from that, both
switchable at run time (debug interface, d3d12profile_p.h; nothing committed as API):

* **Verify** (`bl_d3d12_surface_set_image_cache_match(surface, 1)`): a copy of every inserted image in system memory
  (64 MB reserved and committed with the cache; Windows backs the pages only as they are written, so the RAM used is
  what the cache holds). A hash hit is taken only when the sampled pixels equal the copy (`memcmp` per row); otherwise
  it's a miss, counted in `image_verify_failures`. A collision can never draw a wrong image.
* **Tracked images** (`bl_d3d12_surface_track_image()`, `bl_d3d12_surface_image_changed()`): the Cairo / Skia model. The
  draws of a tracked image are keyed by the address of the sampled pixels and a version (from a counter of the cache,
  never reused, so an image allocated where a removed one was can't find its entries), without hashing, and are
  inserted on their first draw. The caller must report every change; a change not reported draws the old pixels (the
  unit test shows this). Untracked images are hashed as before.

**Measured** (`bl_bench_d3d12 --image-cache=off|hash|verify|tracked --frames=200 --warmup=10`, 3 runs each, medians of
the 3 run medians; `docs/bench/task-6.11-proto-compare.csv`). Recording (draw calls on the host) / whole frame, ms:

| Workload | off | hash (6.11) | verify | tracked |
|---|---|---|---|---|
| icons-32 (400 x 32x32) | 0.410 / 0.535 | 0.222 / 0.352 | 0.239 / 0.373 | 0.167 / 0.328 |
| icons-scaled (400, bilinear) | 0.404 / 0.531 | 0.216 / 0.358 | 0.244 / 0.373 | 0.182 / 0.335 |
| panels-256 (15 x 256x256) | 0.133 / 0.458 | 0.096 / 0.287 | 0.143 / 0.334 | 0.009 / 0.198 |
| ui-frame (40 small icons) | 0.227 / 0.502 | 0.221 / 0.504 | 0.221 / 0.504 | 0.218 / 0.501 |

* GPU time is the same in the three cached modes (raster pass 0.054 ms on panels-256 vs 0.185 off): the difference is
  host time only. Hit counts are identical (400, 400, 15, 40 per frame), no verify failures, pictures unchanged.
* **Verify costs** +0.02 ms on 400 icons (1.6 MB compared) and +0.05 ms on panels-256 (3.9 MB): about one more read of
  the pixels. On panels-256 its recording is slower than no cache at all (0.143 vs 0.133), the frame still 27% faster.
* **Tracked saves** the hash: -0.055 ms on 400 icons, -0.087 ms on panels-256 (recording 0.096 -> 0.009). It needs the
  application to report changes (newui: after each GDI paint into a blitted image) and makes a missed report a stale
  picture, the bug class the Skia and Cairo reports show.
* ui-frame doesn't notice any of them (40 icons of 16x16).

## 9. Decision (2026-12-13): verify by default, tracking opt-in

Chosen by the user: **verify plus opt-in tracking**.

* **Verify is the default** for every untracked image: the hash finds the candidate, the pixels decide. The 2^-64 bound
  of section 7 no longer matters for correctness (a collision costs one upload). The hash alone
  (`bl_d3d12_surface_set_image_cache_match(surface, 0)`) stays in the debug interface for measurements.
* **Tracking is public API** in `context.h`: `BLD3D12Surface::track_image(image, tracked = true)` and
  `BLD3D12Surface::image_changed(image)` (C: `bl_d3d12_surface_track_image()`, `bl_d3d12_surface_image_changed()`;
  `BL_ERROR_NOT_IMPLEMENTED` without `BL_BUILD_OPT_GPU_D3D12`). The contract is the Cairo one: report every change,
  and stop tracking an image before destroying it (an image created later at the same address would be taken for it;
  nothing can detect this without a hook in `BLImage`). At most 768 tracked images per surface.
* **Costs:** 64 MB of system memory is reserved and committed with every surface for the copies; Windows backs pages
  only when the cache writes them, so the RAM in use is what the cache holds (at most 64 MB), but the commit charge is
  the full 64 MB.
* **For newui:** tracking pays off for large images blitted every paint (panels-256: recording 0.143 -> 0.009 ms).
  The GDI-painted themed buffer needs an `image_changed()` after each `DrawThemeBackground`; images newui never tracks
  stay correct through verify.
