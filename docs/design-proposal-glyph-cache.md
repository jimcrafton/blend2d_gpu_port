# Design proposal: glyph cache for the D3D12 context

Status: proposal, 2026-12-12. No code yet. Follows Task 6.9c (`docs/benchmark-task-6.9.md` section 9), which found
that text frames are host bound. The open questions for review are in section 8.

## 1. Where text recording goes today

Measured with temporary rdtsc probes in `fill_text_op_d_impl()` and `record_draw()` (removed again). The numbers
are ms per frame, 60 frames + 10 warmup, on the current build.

| Workload | glyphs | records | shaping | outlines | bbox walk | records + bounds | rest | recording total |
| :-- | --: | --: | --: | --: | --: | --: | --: | --: |
| text-labels (400 labels, 11 px) | 5,490 | 107k | 0.10 | 0.34 | 0.17 | 1.00 | 0.08 | 1.69 |
| text-paragraph (50 lines, 11 px) | 7,050 | 131k | 0.09 | 0.41 | 0.21 | 1.25 | -- | 1.96 |
| ui-frame (window, 167 labels) | 1,970 | 38k | 0.04 | 0.13 | 0.07 | 0.38 | -- | 0.64 |

* Each glyph is decoded, transformed, converted to records and bounded again in every frame, although a UI draws
  the same few hundred glyphs over and over.
* Caching only the outlines (the "outlines" column) would save at most 0.34 ms of 1.69. The expensive part is what
  comes after: the records and their bounds (1.00 ms), which need the two square roots per curve.

## 2. Key observation: a placed glyph is the cached glyph plus a translation

`bl_font_get_glyph_run_outlines()` (core/font.cpp) decodes every glyph with the same 2x2 matrix (the font matrix
times the 2x2 part of the user transform). Only the translation changes per glyph: the run's origin plus the
glyph's placement, as computed in its `ADVANCE_OFFSET` loop. All placement types are translations.

So the records of a glyph under one 2x2 matrix are the same for every position, apart from the added translation.
This also holds for the bounds:
* The segment count depends on second differences, which a translation doesn't change.
* The variation is a sum of `|dx| + |dy|`, which a translation doesn't change either.
* The bounding box moves with the translation.

## 3. Proposed design (option B: host-side record cache)

**What is cached, per glyph:**
* its records in glyph-local float coordinates (36 bytes each, the format the flatten step reads);
* its record count, segment bound and variation;
* its local bounding box.

**Key:** font face `unique_id` (never reused), the 2x2 outline matrix (font size and matrix times the user 2x2),
the flatten tolerance, and the glyph id.

**Where it lives:** in `BLD3D12SurfaceImpl`, so it survives between paints. newui creates a `BLContext` per paint,
so a cache in the context would be empty every frame. The private surface of an image-based `begin()` gets one
too, for the life of that context.

**Memory (CLAUDE.md: no heap allocation in the render loop):**
* A fixed arena, allocated once when the surface is created: a record pool (proposed 8 MB, ~233k records,
  ~10k glyphs of this font) and an open-addressing hash table (proposed 16k slots, ~0.4 MB).
* When the pool or the table is full, the whole cache is cleared (a generation counter) and filling starts again.
  That is simple and deterministic. LRU bookkeeping isn't worth it at this size; a UI's working set fits many
  times over.

**Per text draw (fill only):**
1. Shape as today (0.1 ms; not cached, the raster context shapes every call too).
2. For each glyph, compute its translation with the same double expressions as `bl_font_get_glyph_run_outlines()`.
3. Look the glyph up.
   * On a miss: `bl_font_get_glyph_outlines()` with the 2x2 matrix and no translation. Its records are built into
     the pool and its bounds computed (the current writer code, run once per glyph).
   * On a hit (and after a miss): copy its records into the upload ring with the translation added, add its bounds,
     and extend the run's box.
4. The run is still one draw. The tile box comes from the union of the glyph boxes, so the 0.17 ms bbox walk goes.

**Not cached:**
* Stroked text: the CPU stroker needs the outline path, and stroking costs much more than the lookups. A later
  step could cache its outlines.
* Text under a projective transform: none exists here, the context only takes affine transforms.

## 4. Exactness

* **Coordinates:** a vertex becomes `float(local) + float(translation)` instead of `float(local + translation)`
  computed in double. It differs by at most ~1.5 ulp of the final coordinate instead of 0.5 (at x = 1280 one ulp is
  0.000122 px).
  * Text output is therefore **no longer byte-identical** to the frames before the cache (it is still compared
    against the CPU context, whose limits stay as they are).
  * All non-text draws stay byte-identical.
* **Segment bound:** the cached bound comes from local coordinates, while the GPU counts from translated floats.
  Their second differences differ by rounding: at most ~3 ulp of the largest coordinate, below 0.016 px for any
  position within ±32768.
  * The cached bound is computed for `m + 0.016`, so the GPU's count can never exceed it at any tolerance.
  * At the default tolerance this adds no segments in practice.
* **Variation:** rounding differences of 1e-3 px per edge are far inside the slack of 4 entries per segment
  (6.9c).

## 5. Expected effect (estimate, to be measured)

| Workload | recording now | with cache (estimate) | what remains |
| :-- | --: | --: | :-- |
| text-labels | 1.69 | 0.5-0.6 | shaping 0.1, copying 3.9 MB of records per frame ~0.3, lookups |
| text-paragraph | 1.96 | 0.6-0.7 | as above, 4.7 MB |
| ui-frame | 0.64 | 0.35-0.4 | non-text draws unchanged |

The copy of the records into the upload ring is the new floor. That leads to option C.

## 6. Option C (not proposed now): glyph records resident on the GPU

* Each glyph's records are uploaded once into a persistent GPU buffer. A text draw then uploads only one small
  instance per glyph (record range + translation, 16 bytes) instead of its records (~700 bytes per glyph here).
* The flatten step maps each record thread to its instance and adds the translation itself.
* Estimate: text-labels ~0.25 ms of recording. However, it changes `merged.hlsl` and `d3d12merge.cpp` (instances,
  a prefix over the instances' record counts) and needs a persistent GPU buffer. Its eviction must wait for the
  batches still in flight.
* Proposal: build B first, measure, and decide on C from the numbers. B's cache (key, pool, bounds) is what C
  would upload, so nothing is thrown away.

## 7. Tests

* **New unit test `d3d12_glyph_cache`:**
  * hit/miss counts;
  * a new key for a new size, 2x2 transform, tolerance or face;
  * clearing when the pool or the table is full;
  * a glyph larger than the whole pool, which is drawn uncached rather than failing;
  * the output of cached and uncached draws, compared against the CPU context.
* **Bound safety:** the same glyphs drawn at many fractional origins up to ±16000 px at tolerances from 0.001 to 10.
  The test harness compares the cached segment bound with the GPU's count and checks that no overflow occurs.
* **Regression suites:** `bl_test_context_d3d12` with its text commands at 4 seeds, the surface scenes, and
  simple/jit/mt.
* **Benchmark:** three runs. Non-text frames must stay byte-identical; text frames are checked against the CPU
  context (max_diff).

## 8. Questions for review

1. **Option B now, C later only if the numbers ask for it?** (recommended)
2. **Cache size and policy:** 8 MB record pool + 16k slots, cleared as a whole when full. Should the size be
   fixed, or a field of `BLD3D12SurfaceCreateInfo` (0 = default)?
3. **Text no longer byte-identical** to the GPU's previous output (differences of about one float ulp; still
   within the CPU comparison limits): acceptable?
4. **Tracker:** a new row **6.10 Glyph cache** (and later 6.11 Image cache), with row 6.9 closed as Done after
   6.9c? Or keep both under 6.9 as 6.9d/6.9e?
