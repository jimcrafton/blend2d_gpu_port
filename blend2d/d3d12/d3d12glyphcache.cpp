// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12glyphcache_p.h>
#include <blend2d/support/math_p.h>

#include <string.h>
#include <windows.h>

namespace bl::D3D12Engine {

// bl::D3D12Engine - Glyph Cache - Glyph Placement
// ===============================================

//! A record as the pool and the upload ring hold it.
struct GlyphRecord {
  uint32_t type;
  float p[8];
};
static_assert(sizeof(GlyphRecord) == BL_D3D12_FLATTEN_RECORD_SIZE, "a record is a type and four points");

//! The 2x2 matrix every glyph of a run is decoded with: the font matrix times the 2x2 part of `user`, the same
//! products as `bl_font_matrix_multiply()` (core/font_p.h) computes for `bl_font_get_glyph_run_outlines()`. Its
//! translation is `user`'s.
static BLMatrix2D outline_transform(const BLFontCore* font, const BLMatrix2D& user) noexcept {
  const BLFontMatrix& a = font->dcast().matrix();
  return BLMatrix2D(a.m00 * user.m00 + a.m01 * user.m10,
                    a.m00 * user.m01 + a.m01 * user.m11,
                    a.m10 * user.m00 + a.m11 * user.m10,
                    a.m10 * user.m01 + a.m11 * user.m11,
                    user.m20,
                    user.m21);
}

//! Calls `fn(glyph_id, tx, ty)` for every glyph of `glyph_run` with the translation `bl_font_get_glyph_run_outlines()`
//! decodes it with (the same double expressions, so the same values). Stops early when `fn` returns false.
template<typename Fn>
static void for_each_glyph(const BLFontCore* font, const BLGlyphRun* glyph_run, const BLMatrix2D& user, Fn&& fn) noexcept {
  const BLMatrix2D final_transform = outline_transform(font, user);
  const uint32_t placement_type = glyph_run->placement_type;
  BLGlyphRunIterator it(*glyph_run);

  if (it.has_placement() && placement_type != BL_GLYPH_PLACEMENT_TYPE_NONE) {
    BLMatrix2D offset_transform(1.0, 0.0, 0.0, 1.0, final_transform.m20, final_transform.m21);

    switch (placement_type) {
      case BL_GLYPH_PLACEMENT_TYPE_ADVANCE_OFFSET:
      case BL_GLYPH_PLACEMENT_TYPE_DESIGN_UNITS:
        offset_transform.m00 = final_transform.m00;
        offset_transform.m01 = final_transform.m01;
        offset_transform.m10 = final_transform.m10;
        offset_transform.m11 = final_transform.m11;
        break;

      case BL_GLYPH_PLACEMENT_TYPE_USER_UNITS:
        offset_transform.m00 = user.m00;
        offset_transform.m01 = user.m01;
        offset_transform.m10 = user.m10;
        offset_transform.m11 = user.m11;
        break;
    }

    if (placement_type == BL_GLYPH_PLACEMENT_TYPE_ADVANCE_OFFSET) {
      double ox = final_transform.m20;
      double oy = final_transform.m21;

      while (!it.at_end()) {
        const BLGlyphPlacement& pos = it.placement<BLGlyphPlacement>();

        double px = pos.placement.x;
        double py = pos.placement.y;
        const double tx = px * offset_transform.m00 + py * offset_transform.m10 + ox;
        const double ty = px * offset_transform.m01 + py * offset_transform.m11 + oy;
        if (!fn(it.glyph_id(), tx, ty))
          return;
        it.advance();

        px = pos.advance.x;
        py = pos.advance.y;
        ox += px * offset_transform.m00 + py * offset_transform.m10;
        oy += px * offset_transform.m01 + py * offset_transform.m11;
      }
    }
    else {
      while (!it.at_end()) {
        const BLPoint& placement = it.placement<BLPoint>();
        const double tx = placement.x * offset_transform.m00 + placement.y * offset_transform.m10 + offset_transform.m20;
        const double ty = placement.x * offset_transform.m01 + placement.y * offset_transform.m11 + offset_transform.m21;
        if (!fn(it.glyph_id(), tx, ty))
          return;
        it.advance();
      }
    }
  }
  else {
    while (!it.at_end()) {
      if (!fn(it.glyph_id(), final_transform.m20, final_transform.m21))
        return;
      it.advance();
    }
  }
}

// bl::D3D12Engine - Glyph Cache - Table
// =====================================

static BL_INLINE uint32_t slot_hash(uint32_t style, uint32_t glyph_id) noexcept {
  uint32_t h = (glyph_id * 0x9E3779B1u) ^ (style * 0x85EBCA77u);
  return h ^ (h >> 15);
}

//! Returns the slot of (`style`, `glyph_id`), or null. `insert_at` (optional) receives the free slot where it would go.
static BLD3D12GlyphCacheSlot* find_slot(const BLD3D12GlyphCache* self, uint32_t style, uint32_t glyph_id, uint32_t* insert_at) noexcept {
  const uint32_t mask = BL_D3D12_GLYPH_CACHE_SLOTS - 1u;
  uint32_t i = slot_hash(style, glyph_id) & mask;

  // At most 3/4 of the slots are used, so a free one is always found.
  for (;;) {
    BLD3D12GlyphCacheSlot* slot = &self->slots[i];
    if (slot->generation != self->generation) {
      if (insert_at)
        *insert_at = i;
      return nullptr;
    }
    if (slot->glyph_id == glyph_id && slot->style == style)
      return slot;
    i = (i + 1u) & mask;
  }
}

//! Index of the style (face, 2x2 matrix, tolerance), added when new. Returns `UINT32_MAX` when the table is full.
static uint32_t find_style(BLD3D12GlyphCache* self, uint64_t face_id, const BLMatrix2D& m, float tolerance) noexcept {
  for (uint32_t i = 0; i < self->style_count; i++) {
    const BLD3D12GlyphCacheStyle& s = self->styles[i];
    if (s.face_id == face_id && s.m[0] == m.m00 && s.m[1] == m.m01 && s.m[2] == m.m10 && s.m[3] == m.m11 && s.tolerance == tolerance)
      return i;
  }

  if (self->style_count >= BL_D3D12_GLYPH_CACHE_STYLES)
    return UINT32_MAX;

  BLD3D12GlyphCacheStyle& s = self->styles[self->style_count];
  s.face_id = face_id;
  s.m[0] = m.m00;
  s.m[1] = m.m01;
  s.m[2] = m.m10;
  s.m[3] = m.m11;
  s.tolerance = tolerance;
  return self->style_count++;
}

//! Bounding box of the vertices of `view`, like `path_bbox()` of the context.
static void local_box(const BLPathView& view, float (&box)[4]) noexcept {
  double x0 = Math::inf<double>(), y0 = Math::inf<double>();
  double x1 = -Math::inf<double>(), y1 = -Math::inf<double>();
  for (size_t i = 0; i < view.size; i++) {
    const BLPoint& p = view.vertex_data[i];
    if (view.command_data[i] != BL_PATH_CMD_CLOSE && Math::is_finite(p.x, p.y)) {
      x0 = bl_min(x0, p.x);
      y0 = bl_min(y0, p.y);
      x1 = bl_max(x1, p.x);
      y1 = bl_max(y1, p.y);
    }
  }
  box[0] = float(x0);
  box[1] = float(y0);
  box[2] = float(x1);
  box[3] = float(y1);
}

} // {bl::D3D12Engine}

// bl::D3D12Engine - Glyph Cache - API
// ===================================

void BLD3D12GlyphCache::reset() noexcept {
  if (records)
    HeapFree(GetProcessHeap(), 0, records);
  if (slots)
    HeapFree(GetProcessHeap(), 0, slots);

  records = nullptr;
  slots = nullptr;
  record_capacity = 0;
  record_limit = 0;
  entry_limit = 0;
  records_used = 0;
  entries_used = 0;
  generation = 1;
  style_count = 0;
  stats = BLD3D12GlyphCacheStats{};
}

BLResult bl_d3d12_glyph_cache_init(BLD3D12GlyphCache* self, uint32_t record_capacity) noexcept {
  self->reset();

  if (!record_capacity)
    record_capacity = BL_D3D12_GLYPH_CACHE_RECORDS;

  self->records = static_cast<uint8_t*>(HeapAlloc(GetProcessHeap(), 0, size_t(record_capacity) * BL_D3D12_FLATTEN_RECORD_SIZE));
  // Zeroed: generation 0 marks every slot free (the cache starts at generation 1).
  self->slots = static_cast<BLD3D12GlyphCacheSlot*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, size_t(BL_D3D12_GLYPH_CACHE_SLOTS) * sizeof(BLD3D12GlyphCacheSlot)));
  if (!self->records || !self->slots) {
    self->reset();
    return bl_make_error(BL_ERROR_OUT_OF_MEMORY);
  }

  self->record_capacity = record_capacity;
  self->record_limit = record_capacity;
  self->entry_limit = BL_D3D12_GLYPH_CACHE_MAX_ENTRIES;
  return BL_SUCCESS;
}

void bl_d3d12_glyph_cache_clear(BLD3D12GlyphCache* self) noexcept {
  if (++self->generation == 0u) {
    // Wrapped: slots of an old generation 0..n could look valid again.
    if (self->slots)
      memset(self->slots, 0, size_t(BL_D3D12_GLYPH_CACHE_SLOTS) * sizeof(BLD3D12GlyphCacheSlot));
    self->generation = 1;
  }
  self->records_used = 0;
  self->entries_used = 0;
  self->style_count = 0;
}

void bl_d3d12_glyph_cache_set_limit(BLD3D12GlyphCache* self, uint32_t record_limit, uint32_t entry_limit) noexcept {
  self->record_limit = (record_limit == 0u || record_limit > self->record_capacity) ? self->record_capacity : record_limit;
  self->entry_limit = (entry_limit == 0u || entry_limit > BL_D3D12_GLYPH_CACHE_MAX_ENTRIES) ? BL_D3D12_GLYPH_CACHE_MAX_ENTRIES : entry_limit;
  bl_d3d12_glyph_cache_clear(self);
}

BLResult bl_d3d12_glyph_cache_prepare(
  BLD3D12GlyphCache* self,
  const BLFontCore* font,
  const BLGlyphRun* glyph_run,
  const BLMatrix2D* transform,
  float tolerance,
  BLPathCore* tmp,
  BLD3D12GlyphRunPrepared* out,
  bool* cached) noexcept {

  using namespace bl::D3D12Engine;

  *out = BLD3D12GlyphRunPrepared{};
  *cached = false;

  if (!self->records || !glyph_run->size)
    return BL_SUCCESS;

  const BLMatrix2D m = outline_transform(font, *transform);
  const BLMatrix2D decode_transform(transform->m00, transform->m01, transform->m10, transform->m11, 0.0, 0.0);
  const uint64_t face_id = font->dcast().face().unique_id();
  BLPath& path = tmp->dcast();

  // A glyph may fill at most 1/8 of the cache, so that a run of many glyphs still fits.
  const uint32_t glyph_limit = bl_max(self->record_limit / 8u, 1u);

  // Inserting into a full cache clears it, which loses the glyphs of the run found before: the run is then prepared
  // again from the start, once. A run that fills even an empty cache is drawn uncached.
  for (uint32_t attempt = 0; attempt < 2; attempt++) {
    uint32_t style = find_style(self, face_id, m, tolerance);
    if (style == UINT32_MAX) {
      bl_d3d12_glyph_cache_clear(self);
      self->stats.clears++;
      style = find_style(self, face_id, m, tolerance);
    }

    BLResult result = BL_SUCCESS;
    bool restart = false;
    bool uncacheable = false;

    uint32_t record_count = 0;
    BLD3D12FlattenBounds bounds {};
    double bx0 = bl::Math::inf<double>(), by0 = bl::Math::inf<double>();
    double bx1 = -bl::Math::inf<double>(), by1 = -bl::Math::inf<double>();

    for_each_glyph(font, glyph_run, *transform, [&](uint32_t glyph_id, double tx, double ty) noexcept -> bool {
      uint32_t insert_at = 0;
      BLD3D12GlyphCacheSlot* slot = find_slot(self, style, glyph_id, &insert_at);

      if (slot) {
        self->stats.hits++;
      }
      else {
        path.clear();
        result = bl_font_get_glyph_outlines(font, glyph_id, &decode_transform, &path, nullptr, nullptr);
        if (result != BL_SUCCESS)
          return false;

        const BLPathView view = path.view();
        const uint64_t max_records = view.size ? uint64_t(view.size) + 1u : 0u;
        if (max_records > glyph_limit) {
          uncacheable = true;
          return false;
        }
        if (uint64_t(self->records_used) + max_records > self->record_limit || self->entries_used >= self->entry_limit) {
          bl_d3d12_glyph_cache_clear(self);
          self->stats.clears++;
          restart = true;
          return false;
        }

        uint32_t count = 0;
        BLD3D12FlattenBounds glyph_bounds {};
        result = bl_d3d12_flatten_build_records(&view, tolerance, BL_D3D12_GLYPH_CACHE_MARGIN,
          self->records + size_t(self->records_used) * BL_D3D12_FLATTEN_RECORD_SIZE,
          self->record_limit - self->records_used, &count, &glyph_bounds);
        if (result != BL_SUCCESS)
          return false;

        slot = &self->slots[insert_at];
        slot->generation = self->generation;
        slot->glyph_id = glyph_id;
        slot->style = style;
        slot->first = self->records_used;
        slot->count = count;
        slot->segments = uint32_t(glyph_bounds.segments);
        slot->variation = glyph_bounds.variation;
        local_box(view, slot->box);

        self->records_used += count;
        self->entries_used++;
        self->stats.misses++;
      }

      if (!slot->count)
        return true;

      // The cached bounds only hold for vertices inside +-BL_D3D12_GLYPH_CACHE_MAX_COORD (see d3d12glyphcache_p.h).
      const double x0 = double(slot->box[0]) + tx;
      const double y0 = double(slot->box[1]) + ty;
      const double x1 = double(slot->box[2]) + tx;
      const double y1 = double(slot->box[3]) + ty;
      const double lim = BL_D3D12_GLYPH_CACHE_MAX_COORD - 1.0;
      if (!(x0 > -lim && y0 > -lim && x1 < lim && y1 < lim)) {
        uncacheable = true;
        return false;
      }

      record_count += slot->count;
      bounds.segments += slot->segments;
      bounds.variation += slot->variation;
      bx0 = bl_min(bx0, x0);
      by0 = bl_min(by0, y0);
      bx1 = bl_max(bx1, x1);
      by1 = bl_max(by1, y1);
      return true;
    });

    BL_PROPAGATE(result);

    if (uncacheable)
      break;
    if (restart)
      continue;

    out->style = style;
    out->generation = self->generation;
    out->record_count = record_count;
    out->bounds = bounds;
    out->bbox = BLBox(bx0, by0, bx1, by1);
    *cached = true;
    return BL_SUCCESS;
  }

  self->stats.uncached_runs++;
  return BL_SUCCESS;
}

BLResult bl_d3d12_glyph_cache_upload(
  const BLD3D12GlyphCache* self,
  const BLD3D12GlyphRunPrepared* prepared,
  const BLFontCore* font,
  const BLGlyphRun* glyph_run,
  const BLMatrix2D* transform,
  BLD3D12TransientMemory* mem,
  BLD3D12TransientBlock* records_out) noexcept {

  using namespace bl::D3D12Engine;

  *records_out = BLD3D12TransientBlock{};
  if (prepared->generation != self->generation)
    return bl_make_error(BL_ERROR_INVALID_STATE);
  if (!prepared->record_count)
    return BL_SUCCESS;

  BLD3D12TransientBlock block;
  BL_PROPAGATE(bl_d3d12_transient_alloc_upload(mem, &block, uint64_t(prepared->record_count) * BL_D3D12_FLATTEN_RECORD_SIZE, 4u));

  // Translated records are staged on the stack and copied to the (write-combined) ring 64 at a time.
  constexpr uint32_t kStaged = 64;
  GlyphRecord stage[kStaged];
  uint32_t staged = 0;
  uint8_t* dst = static_cast<uint8_t*>(block.cpu_ptr);
  uint32_t written = 0;
  bool missing = false;

  const GlyphRecord* pool = reinterpret_cast<const GlyphRecord*>(self->records);
  const uint32_t style = prepared->style;

  for_each_glyph(font, glyph_run, *transform, [&](uint32_t glyph_id, double tx, double ty) noexcept -> bool {
    const BLD3D12GlyphCacheSlot* slot = find_slot(self, style, glyph_id, nullptr);
    if (!slot || written + slot->count > prepared->record_count) {
      missing = true;
      return false;
    }

    const float ftx = float(tx);
    const float fty = float(ty);
    const GlyphRecord* src = pool + slot->first;

    for (uint32_t i = 0; i < slot->count; i++) {
      GlyphRecord& r = stage[staged];
      r = src[i];

      // A line uses two points, a quad three, a cubic four; the others stay zero like the record writer leaves them.
      const uint32_t points = r.type + 2u;
      for (uint32_t k = 0; k < points; k++) {
        r.p[k * 2u + 0u] += ftx;
        r.p[k * 2u + 1u] += fty;
      }

      if (++staged == kStaged) {
        memcpy(dst, stage, sizeof(stage));
        dst += sizeof(stage);
        staged = 0;
      }
    }
    written += slot->count;
    return true;
  });

  if (missing || written != prepared->record_count)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  memcpy(dst, stage, size_t(staged) * sizeof(GlyphRecord));
  *records_out = block;
  return BL_SUCCESS;
}

#endif // BL_BUILD_OPT_GPU_D3D12
