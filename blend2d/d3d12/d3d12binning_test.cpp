// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12merge_test_p.h>

#include <algorithm>
#include <math.h>
#include <string.h>

namespace bl {
namespace Tests {

struct BinSegment {
  float a[2];
  float b[2];
};

static constexpr uint32_t kMaxTiles = 4096;
static constexpr uint32_t kMaxSegments = 2048;
static constexpr uint32_t kMaxEntries = 1u << 17;
// Distance (pixels) within which listing a tile or missing a tile is acceptable, covers float rounding.
static constexpr double kEps = 0.01;

// Static storage, the tests are single threaded.
static BinSegment g_bin_segments[kMaxSegments];
static uint32_t g_counts[kMaxTiles];
static uint32_t g_offsets[kMaxTiles];
static uint32_t g_entries[kMaxEntries];
static uint8_t g_member[kMaxSegments * kMaxTiles];
static uint64_t g_sorted_a[kMaxEntries];
static uint64_t g_sorted_b[kMaxEntries];

// bl::Tests - D3D12 Binning - Harness
// ===================================

// The binning steps of the merged passes (Task 6.9b-3, the only path): one draw per group, its segments, tiles and bin
// entries read back.
struct BinningHarness {
  MergeTestHarness m;

  struct Result {
    uint32_t segment_count;  // Stored flatten segments.
    uint32_t tile_x0;        // First column and row of the draw's tile box (the grid).
    uint32_t tile_y0;
    uint32_t tiles_x;
    uint32_t tiles_y;
    uint32_t total;          // Entries the pass tried to emit.
    uint32_t stored;         // min(total, capacity).
    double variation;        // Host bound of the segments' |dx| + |dy| sum (Task 6.9c, `BLD3D12FlattenBounds`).
    bool recorded;
  };

  BLResult init() noexcept { return m.init(16, 16); }

  // Flattens and bins `view` on a `width` x `height` target (on the tiles of `box`, by default all of them) and reads
  // everything back into the g_* arrays. Returns `BL_ERROR_OUT_OF_MEMORY` (and the data) when the entries overflowed.
  BLResult run(const BLPathView& view, uint32_t width, uint32_t height, uint32_t entry_capacity, Result* r, const BLD3D12TileBox* box = nullptr) noexcept {
    memset(r, 0, sizeof(*r));

    if (m.s->target.width != width || m.s->target.height != height)
      BL_PROPAGATE(m.new_target(width, height));

    const BLD3D12TileBox grid = box ? *box : m.full_box();
    const BLD3D12RasterParams params { BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_OVER, 0xFFFFFFFFu };
    const MergeTestDraw draw { &view, 0.25f, kMaxSegments, entry_capacity, grid, &params };
    const BLResult result = m.run(draw);
    if (!m.mapped)
      return result;

    r->recorded = true;
    r->segment_count = m.stored_segments();
    r->tile_x0 = grid.x0;
    r->tile_y0 = grid.y0;
    r->tiles_x = grid.x1 - grid.x0;
    r->tiles_y = grid.y1 - grid.y0;
    r->total = m.entry_counter();
    r->stored = m.stored_entries();
    r->variation = m.bounds.variation;

    // One draw: its tiles are the first draw tiles and its segments the first segments.
    for (uint32_t t = 0; t < r->tiles_x * r->tiles_y; t++) {
      g_counts[t] = m.tile_count(t);
      g_offsets[t] = m.tile_first_entry(t);
    }
    for (uint32_t i = 0; i < r->stored; i++)
      g_entries[i] = m.entry(i);
    for (uint32_t i = 0; i < r->segment_count; i++)
      m.segment(i, &g_bin_segments[i]);
    return result;
  }
};

// bl::Tests - D3D12 Binning - Reference
// =====================================

// Closed segment (a, b) against the rectangle [x0, x1] x [y0, y1] (Liang-Barsky, double precision).
static bool segment_hits_rect(const float (&a)[2], const float (&b)[2], double x0, double y0, double x1, double y1) noexcept {
  double t0 = 0.0, t1 = 1.0;
  const double d[2] = { double(b[0]) - double(a[0]), double(b[1]) - double(a[1]) };
  const double p[4] = { -d[0], d[0], -d[1], d[1] };
  const double q[4] = { double(a[0]) - x0, x1 - double(a[0]), double(a[1]) - y0, y1 - double(a[1]) };

  for (int i = 0; i < 4; i++) {
    if (p[i] == 0.0) {
      if (q[i] < 0.0)
        return false;
    }
    else {
      const double t = q[i] / p[i];
      if (p[i] < 0.0) {
        if (t > t1) return false;
        if (t > t0) t0 = t;
      }
      else {
        if (t < t0) return false;
        if (t < t1) t1 = t;
      }
    }
  }
  return true;
}

// Tile rectangle grown by `grow` pixels (negative shrinks). The grid's first column (`first_tx`) extends to the left
// without bound, the binner clamps everything left of the grid into it.
static bool hits_tile(const BinSegment& s, uint32_t tx, uint32_t ty, uint32_t first_tx, double grow) noexcept {
  const double size = BL_D3D12_BINNING_TILE_SIZE;
  const double x0 = tx == first_tx ? -1e12 : double(tx) * size - grow;
  return segment_hits_rect(s.a, s.b, x0, double(ty) * size - grow, double(tx + 1) * size + grow, double(ty + 1) * size + grow);
}

// Verifies the binner output against the reference. Returns the number of violations (and reports the first ones).
static uint32_t verify(const BinningHarness::Result& r) noexcept {
  uint32_t errors = 0;
  const uint32_t tiles = r.tiles_x * r.tiles_y;
  uint32_t sum = 0;

  memset(g_member, 0, size_t(r.segment_count) * tiles);

  for (uint32_t t = 0; t < tiles; t++) {
    if (g_offsets[t] != sum) {
      if (errors++ < 5) INFO("Tile %u offset %u, expected %u", t, g_offsets[t], sum);
    }
    sum += g_counts[t];

    for (uint32_t i = 0; i < g_counts[t]; i++) {
      const uint32_t slot = g_offsets[t] + i;
      if (slot >= r.stored)
        continue;
      const uint32_t s = g_entries[slot];
      if (s >= r.segment_count) {
        if (errors++ < 5) INFO("Tile %u lists invalid segment %u", t, s);
        continue;
      }
      uint8_t& m = g_member[size_t(s) * tiles + t];
      if (m) {
        if (errors++ < 5) INFO("Tile %u lists segment %u twice", t, s);
      }
      m = 1;
    }
  }

  if (sum != r.total) {
    if (errors++ < 5) INFO("Sum of counts %u != total %u", sum, r.total);
  }

  for (uint32_t s = 0; s < r.segment_count; s++) {
    for (uint32_t t = 0; t < tiles; t++) {
      const uint32_t tx = r.tile_x0 + t % r.tiles_x, ty = r.tile_y0 + t / r.tiles_x;
      const bool listed = g_member[size_t(s) * tiles + t] != 0;
      if (!listed && hits_tile(g_bin_segments[s], tx, ty, r.tile_x0, -kEps)) {
        if (errors++ < 5) INFO("Segment %u (%g,%g)-(%g,%g) missing from tile (%u,%u)", s, g_bin_segments[s].a[0], g_bin_segments[s].a[1], g_bin_segments[s].b[0], g_bin_segments[s].b[1], tx, ty);
      }
      if (listed && !hits_tile(g_bin_segments[s], tx, ty, r.tile_x0, kEps)) {
        if (errors++ < 5) INFO("Segment %u (%g,%g)-(%g,%g) wrongly in tile (%u,%u)", s, g_bin_segments[s].a[0], g_bin_segments[s].a[1], g_bin_segments[s].b[0], g_bin_segments[s].b[1], tx, ty);
      }
    }
  }
  return errors;
}

// Checks the two facts the host's bin entry bound rests on (Task 6.9c, `bin_entry_capacity()` in d3d12context.cpp)
// against the GPU's own segments and entries (call after `verify()`, which fills `g_member`): every segment is listed
// in fewer than |dx| / 16 + |dy| / 16 + 3 tiles, and the |dx| + |dy| sum of all segments stays within the variation of
// the records (plus the float error of the evaluated points). Then the bound itself holds: total < 4 * segments +
// variation / 16. Returns the number of violations.
static uint32_t verify_entry_bound(const BinningHarness::Result& r) noexcept {
  uint32_t errors = 0;
  const uint32_t tiles = r.tiles_x * r.tiles_y;
  const double ts = BL_D3D12_BINNING_TILE_SIZE;
  double sum = 0.0;

  for (uint32_t s = 0; s < r.segment_count; s++) {
    const BinSegment& g = g_bin_segments[s];
    const double d = fabs(double(g.b[0]) - double(g.a[0])) + fabs(double(g.b[1]) - double(g.a[1]));
    sum += d;

    uint32_t listed = 0;
    for (uint32_t t = 0; t < tiles; t++)
      listed += g_member[size_t(s) * tiles + t];
    if (!(double(listed) < d / ts + 3.0)) {
      if (errors++ < 5) INFO("Segment %u (%g,%g)-(%g,%g) is in %u tiles, more than |dx|/16 + |dy|/16 + 3", s, g.a[0], g.a[1], g.b[0], g.b[1], listed);
    }
  }

  if (!(sum <= r.variation + 0.01 * r.segment_count)) {
    if (errors++ < 5) INFO("|dx| + |dy| of the segments %g above the variation of the records %g", sum, r.variation);
  }
  if (!(double(r.total) < 4.0 * r.segment_count + ceil(r.variation / ts))) {
    if (errors++ < 5) INFO("%u entries, above the host bound %g", r.total, 4.0 * r.segment_count + ceil(r.variation / ts));
  }
  return errors;
}

// Replaces every entry by a key built from the geometry of its segment (segment indexes differ between runs, the
// flatten pass appends in arbitrary order) and sorts every tile's keys, so two runs can be compared as sets.
static void sorted_keys(const BinningHarness::Result& r, uint64_t* out) noexcept {
  for (uint32_t i = 0; i < r.stored; i++) {
    uint32_t bits[4];
    memcpy(bits, &g_bin_segments[g_entries[i]], sizeof(bits));
    out[i] = (uint64_t(bits[0] * 31u + bits[1]) << 32) | (bits[2] * 31u + bits[3]);
  }
  for (uint32_t t = 0; t < r.tiles_x * r.tiles_y; t++)
    std::sort(out + g_offsets[t], out + g_offsets[t] + g_counts[t]);
}

struct Lcg {
  uint32_t state;
  uint32_t next() noexcept { state = state * 1664525u + 1013904223u; return state >> 8; }
  // [lo, hi)
  double range(double lo, double hi) noexcept { return lo + double(next() & 0xFFFFu) * ((hi - lo) / 65536.0); }
};

static void build_polygon(BLPath& path, uint32_t vertices, uint32_t seed, double x0, double y0, double x1, double y1) noexcept {
  Lcg rng { seed };
  path.move_to(rng.range(x0, x1), rng.range(y0, y1));
  for (uint32_t i = 1; i < vertices; i++)
    path.line_to(rng.range(x0, x1), rng.range(y0, y1));
  path.close();
}

// bl::Tests - D3D12 Binning - Unit
// ================================

UNIT(d3d12_binning, BL_TEST_GROUP_RENDERING_CONTEXT) {
  BinningHarness h;
  BLResult dr = h.init();
  if (dr != BL_SUCCESS) {
    INFO("Skipped, no usable D3D12 hardware adapter (error 0x%08X)", unsigned(dr));
    return;
  }

  BinningHarness::Result r;

  INFO("Hand made shapes: tile borders, off-screen parts, long diagonals");
  {
    BLPath path;
    // Triangle on tile borders.
    path.move_to(16, 16);
    path.line_to(48, 16);
    path.line_to(48, 48);
    path.close();
    // Segments crossing the left, top, right and bottom edges of a 100x100 target.
    path.move_to(-30, 20);
    path.line_to(40, 30);
    path.line_to(60, -20);
    path.line_to(130, 40);
    path.line_to(90, 140);
    path.close();
    // Corner to corner.
    path.move_to(0, 0);
    path.line_to(100, 100);
    path.line_to(0, 100);
    path.close();

    EXPECT_SUCCESS(h.run(path.view(), 100, 100, 4096, &r));
    EXPECT_EQ(r.tiles_x, 7u);
    EXPECT_EQ(r.tiles_y, 7u);
    EXPECT_GT(r.total, 0u);
    EXPECT_EQ(verify(r), 0u);
    EXPECT_EQ(verify_entry_bound(r), 0u);
  }

  INFO("Parts left of the target are binned into column 0, parts right of it are dropped");
  {
    BLPath left;
    left.move_to(-60, 20);
    left.line_to(-20, 20);
    left.line_to(-20, 60);
    left.close();
    EXPECT_SUCCESS(h.run(left.view(), 100, 100, 4096, &r));
    EXPECT_GT(r.total, 0u);
    EXPECT_EQ(verify(r), 0u);
    EXPECT_EQ(verify_entry_bound(r), 0u);
    for (uint32_t t = 0; t < r.tiles_x * r.tiles_y; t++) {
      if (t % r.tiles_x != 0)
        EXPECT_EQ(g_counts[t], 0u);
    }

    BLPath right;
    right.move_to(120, 20);
    right.line_to(160, 20);
    right.line_to(160, 60);
    right.close();
    EXPECT_SUCCESS(h.run(right.view(), 100, 100, 4096, &r));
    EXPECT_EQ(r.total, 0u);
    EXPECT_EQ(verify(r), 0u);
    EXPECT_EQ(verify_entry_bound(r), 0u);

    BLPath above;
    above.move_to(10, -60);
    above.line_to(50, -60);
    above.line_to(50, -10);
    above.close();
    EXPECT_SUCCESS(h.run(above.view(), 100, 100, 4096, &r));
    EXPECT_EQ(r.total, 0u);

    BLPath below;
    below.move_to(10, 160);
    below.line_to(50, 160);
    below.line_to(50, 210);
    below.close();
    EXPECT_SUCCESS(h.run(below.view(), 100, 100, 4096, &r));
    EXPECT_EQ(r.total, 0u);
  }

  INFO("Random polygons on several target sizes (including sizes that are not multiples of the tile size)");
  {
    static const uint32_t sizes[][2] = { {16, 16}, {17, 5}, {100, 100}, {333, 77}, {1000, 700} };
    uint32_t seed = 1;
    for (const auto& size : sizes) {
      const double w = size[0], hgt = size[1];
      for (uint32_t i = 0; i < 4; i++) {
        BLPath path;
        build_polygon(path, 24, seed++, -0.3 * w, -0.3 * hgt, 1.3 * w, 1.3 * hgt);
        EXPECT_SUCCESS(h.run(path.view(), size[0], size[1], kMaxEntries, &r));
        EXPECT_EQ(r.segment_count, 24u);
        EXPECT_EQ(verify(r), 0u);
        EXPECT_EQ(verify_entry_bound(r), 0u);
      }
    }
  }

  INFO("Many segments across many thread groups, also with the segment count at wave and group boundaries");
  {
    static const uint32_t counts[] = { 1, 2, 31, 32, 33, 63, 64, 65, 127, 128, 129, 1000, 2000 };
    for (uint32_t n : counts) {
      BLPath path;
      build_polygon(path, n + 1, 77u + n, -20, -20, 520, 340);
      EXPECT_SUCCESS(h.run(path.view(), 500, 320, kMaxEntries, &r));
      EXPECT_EQ(r.segment_count, n + 1);
      EXPECT_EQ(verify(r), 0u);
      EXPECT_EQ(verify_entry_bound(r), 0u);
    }
  }

  INFO("Axis aligned segments exactly on tile borders");
  {
    BLPath path;
    for (uint32_t i = 0; i < 6; i++) {
      const double c = 16.0 * i;
      path.move_to(c, 0);
      path.line_to(c, 96);
      path.move_to(0, c);
      path.line_to(96, c);
    }
    EXPECT_SUCCESS(h.run(path.view(), 96, 96, kMaxEntries, &r));
    EXPECT_EQ(verify(r), 0u);
    EXPECT_EQ(verify_entry_bound(r), 0u);
  }

  INFO("Curves (long, flat, looping, sharp) stay within the host bin entry bound (Task 6.9c)");
  {
    Lcg rng { 2024u };
    for (uint32_t k = 0; k < 12; k++) {
      BLPath path;
      path.move_to(rng.range(-40, 640), rng.range(-40, 440));
      for (uint32_t i = 0; i < 6; i++) {
        if (i & 1)
          path.quad_to(rng.range(-40, 640), rng.range(-40, 440), rng.range(-40, 640), rng.range(-40, 440));
        else
          path.cubic_to(rng.range(-40, 640), rng.range(-40, 440), rng.range(-40, 640), rng.range(-40, 440), rng.range(-40, 640), rng.range(-40, 440));
      }
      path.close();
      path.add_circle(BLCircle(rng.range(0, 600), rng.range(0, 400), rng.range(1, 150)));
      EXPECT_SUCCESS(h.run(path.view(), 600, 400, kMaxEntries, &r));
      EXPECT_EQ(verify(r), 0u);
      EXPECT_EQ(verify_entry_bound(r), 0u);
    }
  }

  INFO("Results are identical as a set from run to run");
  {
    BLPath path;
    build_polygon(path, 1500, 4242, -50, -50, 650, 450);
    EXPECT_SUCCESS(h.run(path.view(), 600, 400, kMaxEntries, &r));
    const BinningHarness::Result first = r;
    sorted_keys(r, g_sorted_a);
    for (uint32_t run = 0; run < 4; run++) {
      EXPECT_SUCCESS(h.run(path.view(), 600, 400, kMaxEntries, &r));
      EXPECT_EQ(r.total, first.total);
      sorted_keys(r, g_sorted_b);
      EXPECT_EQ(memcmp(g_sorted_a, g_sorted_b, size_t(first.stored) * 8), 0);
    }
  }

  INFO("Overflow keeps counting but stores only what fits, the batch reports it");
  {
    BLPath path;
    build_polygon(path, 200, 9, 0, 0, 400, 400);
    EXPECT_SUCCESS(h.run(path.view(), 400, 400, kMaxEntries, &r));
    const uint32_t full = r.total;
    EXPECT_GT(full, 100u);

    EXPECT_EQ(h.run(path.view(), 400, 400, 100, &r), bl_make_error(BL_ERROR_OUT_OF_MEMORY));
    EXPECT_EQ(r.total, full);
    EXPECT_EQ(r.stored, 100u);
    for (uint32_t i = 0; i < r.stored; i++)
      EXPECT_LT(g_entries[i], r.segment_count);
  }

  INFO("Empty input and invalid arguments");
  {
    BLPathView empty {};
    EXPECT_SUCCESS(h.run(empty, 100, 100, 16, &r));
    EXPECT_FALSE(r.recorded);

    BLPath path;
    build_polygon(path, 12, 1, -40, 0, 110, 110);
    EXPECT_EQ(h.run(path.view(), 100, 100, 0, &r), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_FALSE(r.recorded);

    // Tile boxes (Task 6.9a): a 100x100 target has 7x7 tiles. Empty boxes and boxes outside the grid are rejected, a box
    // inside it is used as the grid (parts left of it are clamped into its first column, the others are dropped).
    const BLD3D12TileBox empty_x { 3, 0, 3, 7 };
    const BLD3D12TileBox empty_y { 0, 4, 7, 4 };
    const BLD3D12TileBox too_wide { 0, 0, 8, 7 };
    const BLD3D12TileBox too_high { 2, 2, 7, 8 };
    const BLD3D12TileBox inner { 1, 2, 4, 7 };
    EXPECT_EQ(h.run(path.view(), 100, 100, 1024, &r, &empty_x), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(h.run(path.view(), 100, 100, 1024, &r, &empty_y), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(h.run(path.view(), 100, 100, 1024, &r, &too_wide), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(h.run(path.view(), 100, 100, 1024, &r, &too_high), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_SUCCESS(h.run(path.view(), 100, 100, 1024, &r, &inner));
    EXPECT_EQ(r.tile_x0, 1u);
    EXPECT_EQ(r.tile_y0, 2u);
    EXPECT_EQ(r.tiles_x, 3u);
    EXPECT_EQ(r.tiles_y, 5u);
    EXPECT_GT(r.total, 0u);
    EXPECT_EQ(verify(r), 0u);
    EXPECT_EQ(verify_entry_bound(r), 0u);
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
