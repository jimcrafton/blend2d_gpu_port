// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12GLYPHCACHE_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12GLYPHCACHE_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/font.h>
#include <blend2d/core/geometry.h>
#include <blend2d/core/glyphrun.h>
#include <blend2d/core/matrix.h>
#include <blend2d/core/path.h>
#include <blend2d/d3d12/d3d12flatten_p.h>
#include <blend2d/d3d12/d3d12transient_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

// Glyph cache (Task 6.10, docs/design-proposal-glyph-cache.md)
// =============================================================
//
// `bl_font_get_glyph_run_outlines()` decodes every glyph of a run with the same 2x2 matrix (the font matrix times the
// 2x2 part of the user transform) and only moves it by a translation (the run's origin plus the glyph's placement). So
// the curve records of a glyph under one 2x2 matrix are the same wherever it is drawn, and so are their bounds (a
// translation changes neither the second differences nor the `|dx| + |dy|` sums). The cache keeps, per glyph:
//
//   * its records in glyph-local float coordinates (the 36 byte format of the flatten step),
//   * its segment bound and variation (`BLD3D12FlattenBounds`) and its local bounding box,
//
// keyed by the font face's `unique_id` (never reused), the 2x2 outline matrix, the flatten tolerance and the glyph id.
// A text draw then copies the records of its glyphs into the upload ring with each glyph's translation added: no
// decoding, no square roots and no bounding box walk for a glyph drawn before.
//
// It lives in the surface (newui creates a rendering context per paint, a context's cache would be empty every frame).
// Its memory is allocated once when the surface is created; when it is full it is cleared as a whole (a generation
// counter) and fills up again.
//
// Exactness. A vertex becomes `float(local) + float(translation)` instead of `float(local + translation)` in double:
// at most ~1.5 float ulp of the final coordinate instead of 0.5. The bounds still hold, as long as every translated
// vertex is within +-`BL_D3D12_GLYPH_CACHE_MAX_COORD` (other runs are drawn uncached):
//
//   * Segments: a translated point is `l + t' + e` with `t'` the float translation (common to all points of the glyph)
//     and `|e|` at most half an ulp, <= 2^-10 below 32768. A second difference (1, -2, 1) changes by at most 4 * 2^-10
//     per axis, ~0.0055 in length. The cached bound is computed for every second difference plus
//     `BL_D3D12_GLYPH_CACHE_MARGIN` (1/64), so it is never below the count of the translated points; the shader's
//     own float evaluation is covered by the +1 per curve as before.
//   * Variation: an edge's `|dx| + |dy|` changes by at most 4 * 2^-10 px, far inside the slack of four bin entries per
//     segment of `bin_entry_capacity()` (one entry is 16 px of variation).
//   * Box: the local box plus the translation; the tile box has one tile of margin for float rounding.

//! Records the cache can hold (8 MB).
static constexpr uint32_t BL_D3D12_GLYPH_CACHE_RECORDS = (8u * 1024u * 1024u) / BL_D3D12_FLATTEN_RECORD_SIZE;
//! Slots of the hash table (a power of two); at most 3/4 of them are used.
static constexpr uint32_t BL_D3D12_GLYPH_CACHE_SLOTS = 16384u;
static constexpr uint32_t BL_D3D12_GLYPH_CACHE_MAX_ENTRIES = BL_D3D12_GLYPH_CACHE_SLOTS / 4u * 3u;
//! Distinct (face, 2x2 matrix, tolerance) combinations held at once.
static constexpr uint32_t BL_D3D12_GLYPH_CACHE_STYLES = 64u;
//! Translated vertices must be inside +-this for the cached bounds to hold (see above).
static constexpr double BL_D3D12_GLYPH_CACHE_MAX_COORD = 32768.0;
//! Added to every second difference of a cached glyph before its segment bound is computed (see above).
static constexpr double BL_D3D12_GLYPH_CACHE_MARGIN = 1.0 / 64.0;

static_assert((BL_D3D12_GLYPH_CACHE_SLOTS & (BL_D3D12_GLYPH_CACHE_SLOTS - 1u)) == 0, "Slots must be a power of two");

//! A cached glyph. Valid when `generation` is the cache's.
struct BLD3D12GlyphCacheSlot {
  uint32_t generation;
  uint32_t glyph_id;
  uint32_t style;
  //! First record in the pool and record count (zero for a glyph without outline, such as a space).
  uint32_t first;
  uint32_t count;
  //! Segment bound of the records (with `BL_D3D12_GLYPH_CACHE_MARGIN`), and their variation.
  uint32_t segments;
  double variation;
  //! Bounding box of the outline's vertices in glyph-local coordinates.
  float box[4];
};

//! What a glyph is decoded with, besides its id.
struct BLD3D12GlyphCacheStyle {
  uint64_t face_id;
  double m[4];
  float tolerance;
};

//! Counters for the tests and the bench (see `BLD3D12SurfaceProfile`).
struct BLD3D12GlyphCacheStats {
  //! Glyphs found in the cache and glyphs decoded into it.
  uint64_t hits;
  uint64_t misses;
  //! Times the whole cache was cleared because it was full.
  uint64_t clears;
  //! Text draws that bypassed the cache (glyph too large, coordinates too large, run larger than the cache).
  uint64_t uncached_runs;
};

struct BLD3D12GlyphCache {
  //! Record pool (`record_capacity` records) and hash table (`BL_D3D12_GLYPH_CACHE_SLOTS` slots), allocated by
  //! `bl_d3d12_glyph_cache_init()`.
  uint8_t* records = nullptr;
  BLD3D12GlyphCacheSlot* slots = nullptr;
  uint32_t record_capacity = 0;

  //! Usable records and entries: the capacity by default, lower for the tests
  //! (`bl_d3d12_surface_set_glyph_cache_limit()`).
  uint32_t record_limit = 0;
  uint32_t entry_limit = 0;

  uint32_t records_used = 0;
  uint32_t entries_used = 0;
  uint32_t generation = 1;

  uint32_t style_count = 0;
  BLD3D12GlyphCacheStyle styles[BL_D3D12_GLYPH_CACHE_STYLES];

  BLD3D12GlyphCacheStats stats {};

  BLD3D12GlyphCache() noexcept = default;
  BL_NONCOPYABLE(BLD3D12GlyphCache)
  ~BLD3D12GlyphCache() noexcept { reset(); }

  //! Releases the memory.
  void reset() noexcept;
};

//! What a prepared run needs to be drawn: its bounds, box and record count, and the cache state its records were
//! found in (`bl_d3d12_glyph_cache_upload()` checks it).
struct BLD3D12GlyphRunPrepared {
  uint32_t style;
  uint32_t generation;
  uint32_t record_count;
  BLD3D12FlattenBounds bounds;
  //! Bounding box of the translated vertices (device pixels); empty when no glyph has an outline.
  BLBox bbox;
};

//! Allocates the pool (`record_capacity` records, 0 = `BL_D3D12_GLYPH_CACHE_RECORDS`) and the table. Creation time
//! only (heap memory). `BL_ERROR_OUT_OF_MEMORY` when the allocation fails.
BL_HIDDEN BLResult bl_d3d12_glyph_cache_init(BLD3D12GlyphCache* self, uint32_t record_capacity) noexcept;

//! Forgets every cached glyph (the memory stays).
BL_HIDDEN void bl_d3d12_glyph_cache_clear(BLD3D12GlyphCache* self) noexcept;

//! Limits the records and entries the cache uses (0 = all of them). Clears it.
BL_HIDDEN void bl_d3d12_glyph_cache_set_limit(BLD3D12GlyphCache* self, uint32_t record_limit, uint32_t entry_limit) noexcept;

//! Looks up (and decodes into the cache when missing) every glyph of `glyph_run` drawn with `font` under `transform`
//! (device transform including the run's origin, as passed to `bl_font_get_glyph_run_outlines()`), and sums what the
//! run needs into `out`. `tmp` is a path the caller owns (its capacity is reused).
//!
//! Sets `*cached` to false when the run has to be drawn without the cache: a glyph too large for it (more than 1/8 of
//! the records), a translated vertex outside +-`BL_D3D12_GLYPH_CACHE_MAX_COORD`, or a run that doesn't fit even an
//! empty cache. Errors of the font (outline decoding) are returned.
BL_HIDDEN BLResult bl_d3d12_glyph_cache_prepare(
  BLD3D12GlyphCache* self,
  const BLFontCore* font,
  const BLGlyphRun* glyph_run,
  const BLMatrix2D* transform,
  float tolerance,
  BLPathCore* tmp,
  BLD3D12GlyphRunPrepared* out,
  bool* cached) noexcept;

//! Copies the records of a run prepared by `bl_d3d12_glyph_cache_prepare()` (same font, run and transform; nothing
//! inserted into the cache since) into the upload ring of `mem` with every glyph's translation added. `records`
//! receives the block of `prepared->record_count` records. Returns `BL_ERROR_OUT_OF_MEMORY` when the ring is exhausted
//! and `BL_ERROR_INVALID_STATE` when the cache changed since the run was prepared.
BL_HIDDEN BLResult bl_d3d12_glyph_cache_upload(
  const BLD3D12GlyphCache* self,
  const BLD3D12GlyphRunPrepared* prepared,
  const BLFontCore* font,
  const BLGlyphRun* glyph_run,
  const BLMatrix2D* transform,
  BLD3D12TransientMemory* mem,
  BLD3D12TransientBlock* records) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12GLYPHCACHE_P_H_INCLUDED
