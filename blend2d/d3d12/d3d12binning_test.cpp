// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12binning_p.h>

#include <algorithm>
#include <math.h>
#include <string.h>

namespace bl {
namespace Tests {

using Microsoft::WRL::ComPtr;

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

struct BinningHarness {
  BLD3D12Device device;
  BLD3D12TransientMemory mem;
  BLD3D12FlattenPipeline flatten;
  BLD3D12BinningPipeline binning;
  ComPtr<ID3D12Resource> readback;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;

  // Layout of the read-back buffer.
  static constexpr uint64_t kCounterOffset = 0;
  static constexpr uint64_t kTotalOffset = 256;
  static constexpr uint64_t kCountsOffset = 512;
  static constexpr uint64_t kOffsetsOffset = kCountsOffset + kMaxTiles * 4;
  static constexpr uint64_t kEntriesOffset = kOffsetsOffset + kMaxTiles * 4;
  static constexpr uint64_t kSegmentsOffset = kEntriesOffset + uint64_t(kMaxEntries) * 4;
  static constexpr uint64_t kReadbackSize = kSegmentsOffset + uint64_t(kMaxSegments) * sizeof(BinSegment);

  struct Result {
    uint32_t segment_count;  // Stored flatten segments.
    uint32_t tiles_x;
    uint32_t tiles_y;
    uint32_t total;          // Entries the pass tried to emit.
    uint32_t stored;         // min(total, capacity).
    bool recorded;
  };

  bool init() noexcept {
    if (bl_d3d12_transient_init(&mem, &device, 16u * 1024u * 1024u, 16u * 1024u * 1024u) != BL_SUCCESS)
      return false;
    if (bl_d3d12_flatten_pipeline_init(&flatten, &device) != BL_SUCCESS)
      return false;
    if (bl_d3d12_binning_pipeline_init(&binning, &device) != BL_SUCCESS)
      return false;

    D3D12_HEAP_PROPERTIES heap {};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = kReadbackSize;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))))
      return false;
    if (FAILED(device.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
      return false;
    if (FAILED(device.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))))
      return false;
    return SUCCEEDED(list->Close());
  }

  static D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept {
    D3D12_RESOURCE_BARRIER b {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
  }

  // Flattens and bins `view` on a `width` x `height` target and reads everything back into the g_* arrays.
  BLResult run(const BLPathView& view, uint32_t width, uint32_t height, uint32_t entry_capacity, Result* r) noexcept {
    memset(r, 0, sizeof(*r));

    if (FAILED(allocator->Reset()) || FAILED(list->Reset(allocator.Get(), nullptr)))
      return bl_make_error(BL_ERROR_INVALID_STATE);

    BLD3D12FlattenOutput flat {};
    BLD3D12BinningOutput bins {};
    BLResult result = bl_d3d12_flatten_path(&flatten, &mem, list.Get(), &view, 0.25f, kMaxSegments, &flat);
    if (result == BL_SUCCESS)
      result = bl_d3d12_bin_segments(&binning, &mem, list.Get(), &flat, width, height, entry_capacity, &bins);

    const bool recorded = result == BL_SUCCESS && flat.record_count != 0;
    r->recorded = recorded;

    if (recorded) {
      ID3D12Resource* scratch = mem.scratch.resource.Get();
      const uint64_t tiles = uint64_t(bins.tiles_x) * bins.tiles_y;
      D3D12_RESOURCE_BARRIER to_copy = transition(scratch, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
      list->ResourceBarrier(1, &to_copy);
      ID3D12Resource* rb = readback.Get();
      list->CopyBufferRegion(rb, kCounterOffset, scratch, flat.counter.offset, 4);
      list->CopyBufferRegion(rb, kTotalOffset, scratch, bins.total.offset, 4);
      list->CopyBufferRegion(rb, kCountsOffset, scratch, bins.tile_counts.offset, tiles * 4);
      list->CopyBufferRegion(rb, kOffsetsOffset, scratch, bins.tile_offsets.offset, tiles * 4);
      list->CopyBufferRegion(rb, kEntriesOffset, scratch, bins.entries.offset, uint64_t(entry_capacity) * 4);
      list->CopyBufferRegion(rb, kSegmentsOffset, scratch, flat.segments.offset, uint64_t(flat.capacity) * sizeof(BinSegment));
      D3D12_RESOURCE_BARRIER to_uav = transition(scratch, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      list->ResourceBarrier(1, &to_uav);
    }

    if (FAILED(list->Close()))
      return bl_make_error(BL_ERROR_INVALID_STATE);
    if (!recorded && result != BL_SUCCESS)
      return result;

    ID3D12CommandList* lists[] = { list.Get() };
    device.command_queue->ExecuteCommandLists(1, lists);
    BL_PROPAGATE(bl_d3d12_transient_end_frame(&mem, nullptr));
    BL_PROPAGATE(bl_d3d12_device_wait_idle(&device));

    if (!recorded)
      return BL_SUCCESS;

    void* mapped = nullptr;
    D3D12_RANGE range { 0, size_t(kReadbackSize) };
    if (FAILED(readback->Map(0, &range, &mapped)))
      return bl_make_error(BL_ERROR_OUT_OF_MEMORY);

    const uint8_t* base = static_cast<const uint8_t*>(mapped);
    const uint32_t tiles = bins.tiles_x * bins.tiles_y;
    uint32_t counter;
    memcpy(&counter, base + kCounterOffset, 4);
    memcpy(&r->total, base + kTotalOffset, 4);
    r->segment_count = counter < flat.capacity ? counter : flat.capacity;
    r->tiles_x = bins.tiles_x;
    r->tiles_y = bins.tiles_y;
    r->stored = r->total < entry_capacity ? r->total : entry_capacity;

    memcpy(g_counts, base + kCountsOffset, size_t(tiles) * 4);
    memcpy(g_offsets, base + kOffsetsOffset, size_t(tiles) * 4);
    memcpy(g_entries, base + kEntriesOffset, size_t(r->stored) * 4);
    memcpy(g_bin_segments, base + kSegmentsOffset, size_t(r->segment_count) * sizeof(BinSegment));

    D3D12_RANGE no_write { 0, 0 };
    readback->Unmap(0, &no_write);
    return BL_SUCCESS;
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

// Tile rectangle grown by `grow` pixels (negative shrinks). Column 0 extends to the left without bound, the binner
// clamps everything left of the grid into it.
static bool hits_tile(const BinSegment& s, uint32_t tx, uint32_t ty, double grow) noexcept {
  const double size = BL_D3D12_BINNING_TILE_SIZE;
  const double x0 = tx == 0 ? -1e12 : double(tx) * size - grow;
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
      const uint32_t tx = t % r.tiles_x, ty = t / r.tiles_x;
      const bool listed = g_member[size_t(s) * tiles + t] != 0;
      if (!listed && hits_tile(g_bin_segments[s], tx, ty, -kEps)) {
        if (errors++ < 5) INFO("Segment %u (%g,%g)-(%g,%g) missing from tile (%u,%u)", s, g_bin_segments[s].a[0], g_bin_segments[s].a[1], g_bin_segments[s].b[0], g_bin_segments[s].b[1], tx, ty);
      }
      if (listed && !hits_tile(g_bin_segments[s], tx, ty, kEps)) {
        if (errors++ < 5) INFO("Segment %u (%g,%g)-(%g,%g) wrongly in tile (%u,%u)", s, g_bin_segments[s].a[0], g_bin_segments[s].a[1], g_bin_segments[s].b[0], g_bin_segments[s].b[1], tx, ty);
      }
    }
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
  BLResult dr = bl_d3d12_device_create(&h.device);
  if (dr != BL_SUCCESS) {
    INFO("Skipped, no usable D3D12 hardware adapter (error 0x%08X)", unsigned(dr));
    return;
  }
  EXPECT_TRUE(h.init());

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

  INFO("Overflow keeps counting but stores only what fits");
  {
    BLPath path;
    build_polygon(path, 200, 9, 0, 0, 400, 400);
    EXPECT_SUCCESS(h.run(path.view(), 400, 400, kMaxEntries, &r));
    const uint32_t full = r.total;
    EXPECT_GT(full, 100u);

    EXPECT_SUCCESS(h.run(path.view(), 400, 400, 100, &r));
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

    BLD3D12FlattenOutput flat {};
    BLD3D12BinningOutput out;
    BLPath path;
    build_polygon(path, 4, 1, 0, 0, 50, 50);
    const BLPathView view = path.view();
    EXPECT_TRUE(SUCCEEDED(h.allocator->Reset()));
    EXPECT_TRUE(SUCCEEDED(h.list->Reset(h.allocator.Get(), nullptr)));
    EXPECT_SUCCESS(bl_d3d12_flatten_path(&h.flatten, &h.mem, h.list.Get(), &view, 0.25f, 64, &flat));
    EXPECT_EQ(bl_d3d12_bin_segments(&h.binning, &h.mem, h.list.Get(), &flat, 0, 100, 16, &out), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(bl_d3d12_bin_segments(&h.binning, &h.mem, h.list.Get(), &flat, 100, 0, 16, &out), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(bl_d3d12_bin_segments(&h.binning, &h.mem, h.list.Get(), &flat, 100, 100, 0, &out), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(bl_d3d12_bin_segments(nullptr, &h.mem, h.list.Get(), &flat, 100, 100, 16, &out), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(bl_d3d12_bin_segments(&h.binning, &h.mem, h.list.Get(), nullptr, 100, 100, 16, &out), BL_ERROR_INVALID_VALUE);

    // Tile boxes (Task 6.9a): a 100x100 target has 7x7 tiles. Empty boxes and boxes outside the grid are rejected, a box
    // inside it is used as the grid.
    const BLD3D12TileBox empty_x { 3, 0, 3, 7 };
    const BLD3D12TileBox empty_y { 0, 4, 7, 4 };
    const BLD3D12TileBox too_wide { 0, 0, 8, 7 };
    const BLD3D12TileBox too_high { 2, 2, 7, 8 };
    const BLD3D12TileBox inner { 1, 2, 4, 7 };
    EXPECT_EQ(bl_d3d12_bin_segments(&h.binning, &h.mem, h.list.Get(), &flat, 100, 100, 16, &out, &empty_x), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(bl_d3d12_bin_segments(&h.binning, &h.mem, h.list.Get(), &flat, 100, 100, 16, &out, &empty_y), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(bl_d3d12_bin_segments(&h.binning, &h.mem, h.list.Get(), &flat, 100, 100, 16, &out, &too_wide), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(bl_d3d12_bin_segments(&h.binning, &h.mem, h.list.Get(), &flat, 100, 100, 16, &out, &too_high), BL_ERROR_INVALID_VALUE);
    EXPECT_SUCCESS(bl_d3d12_bin_segments(&h.binning, &h.mem, h.list.Get(), &flat, 100, 100, 1024, &out, &inner));
    EXPECT_EQ(out.tile_x0, 1u);
    EXPECT_EQ(out.tile_y0, 2u);
    EXPECT_EQ(out.tiles_x, 3u);
    EXPECT_EQ(out.tiles_y, 5u);
    h.list->Close();
    EXPECT_SUCCESS(bl_d3d12_transient_end_frame(&h.mem, nullptr));
    EXPECT_SUCCESS(bl_d3d12_device_wait_idle(&h.device));
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
