// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12MERGE_TEST_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12MERGE_TEST_P_H_INCLUDED

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/core/image.h>
#include <blend2d/d3d12/d3d12flatten_p.h>
#include <blend2d/d3d12/d3d12merge_p.h>
#include <blend2d/d3d12/d3d12surface_p.h>

#include <string.h>

//! \cond INTERNAL

namespace bl {
namespace Tests {

// bl::Tests - D3D12 Merge - Harness
// =================================

//! A draw of the harness: like `BLD3D12MergeDraw`, with the path instead of its records (`run()` uploads them).
struct MergeTestDraw {
  const BLPathView* path;
  float tolerance;
  uint32_t segment_bound;
  uint32_t entry_bound;
  BLD3D12TileBox box;
  const BLD3D12RasterParams* params;
};

// Unit tests of the passes (flatten, binning, raster) run on the merged passes, the only path since Task 6.9b-3: the
// harness adds draws to a surface's group directly (no rendering context), records the group, copies its intermediate
// data from the scratch ring to a READBACK buffer in the same batch and waits for it.
struct MergeTestHarness {
  BLD3D12SurfaceImpl* s = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Resource> readback;
  uint64_t readback_size = 0;
  //! Mapped `readback` after `run()`, null before.
  const uint8_t* mapped = nullptr;
  //! Where the group's data was in the scratch ring (sizes and counts are what the group was recorded with).
  BLD3D12MergeGroupOutput out {};
  //! Bounds of the last draw's records, as `bl_d3d12_flatten_upload_records()` computed them.
  BLD3D12FlattenBounds bounds {};

  // Offsets of the copies inside `readback` (set by `run()`).
  uint64_t segments_at = 0, segment_draw_at = 0, tiles_at = 0, blocks_at = 0, entries_at = 0;

  MergeTestHarness() noexcept = default;
  BL_NONCOPYABLE(MergeTestHarness)

  ~MergeTestHarness() noexcept {
    unmap();
    readback.Reset();
    if (s)
      bl_d3d12_surface_delete(s);
  }

  //! Creates a surface with its own device and a `width x height` target. Fails when there is no usable adapter.
  BLResult init(uint32_t width, uint32_t height, BLFormat format = BL_FORMAT_PRGB32) noexcept {
    s = bl_d3d12_surface_new();
    if (!s)
      return bl_make_error(BL_ERROR_OUT_OF_MEMORY);
    return bl_d3d12_surface_init(s, nullptr, nullptr, width, height, format);
  }

  //! Replaces the target by a new one (transparent black) of the given size and format.
  BLResult new_target(uint32_t width, uint32_t height, BLFormat format = BL_FORMAT_PRGB32) noexcept {
    unmap();
    bl_d3d12_surface_drain_batches(s);
    return bl_d3d12_render_target_init(&s->target, &s->d3d, width, height, format);
  }

  BLResult read_target(BLImageCore* image) noexcept {
    return bl_d3d12_render_target_read_back(&s->target, image);
  }

  //! Tile box of the whole target.
  BLD3D12TileBox full_box() const noexcept {
    const uint32_t ts = BL_D3D12_BINNING_TILE_SIZE;
    return BLD3D12TileBox { 0u, 0u, (s->target.width + ts - 1u) / ts, (s->target.height + ts - 1u) / ts };
  }

  void unmap() noexcept {
    if (mapped) {
      D3D12_RANGE no_write { 0, 0 };
      readback->Unmap(0, &no_write);
      mapped = nullptr;
    }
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

  BLResult ensure_readback(uint64_t size) noexcept {
    if (size <= readback_size)
      return BL_SUCCESS;
    readback.Reset();
    readback_size = 0;

    D3D12_HEAP_PROPERTIES heap {};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = size;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(s->d3d.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))))
      return bl_make_error(BL_ERROR_OUT_OF_MEMORY);
    readback_size = size;
    return BL_SUCCESS;
  }

  //! Adds `count` draws, which must form a single group, records the group with a copy of its data, submits the batch
  //! and waits for it. Returns the first failure: of a draw (nothing is then read back), or of the batch, which is
  //! `BL_ERROR_OUT_OF_MEMORY` when a capacity overflowed (the data is read back then, it shows what was stored).
  //! `out.draw_count` is zero when the draws added nothing.
  BLResult run(const MergeTestDraw* draws, uint32_t count) noexcept {
    unmap();
    out = BLD3D12MergeGroupOutput{};
    bounds = BLD3D12FlattenBounds{};

    BL_PROPAGATE(bl_d3d12_surface_open_batch(s));

    BLResult result = BL_SUCCESS;
    for (uint32_t i = 0; i < count && result == BL_SUCCESS; i++) {
      const MergeTestDraw& d = draws[i];
      BLD3D12MergeDraw md { BLD3D12TransientBlock{}, 0u, d.tolerance, d.segment_bound, d.entry_bound, d.box, d.params };
      result = bl_d3d12_flatten_upload_records(&s->transient, d.path, d.tolerance, &md.records, &md.record_count, &bounds);
      if (result == BL_SUCCESS)
        result = bl_d3d12_merge_add_draw(s, &md);
      // A closed group would not be the one read back.
      if (result == BL_SUCCESS && s->batch[s->batch_current].check_count != 0)
        result = bl_make_error(BL_ERROR_INVALID_STATE);
    }

    if (result == BL_SUCCESS)
      result = bl_d3d12_merge_close_group(s, &out);

    bool copied = false;
    if (result == BL_SUCCESS && out.draw_count) {
      segments_at = 256u;
      segment_draw_at = segments_at + uint64_t(out.segment_capacity) * 16u;
      tiles_at = segment_draw_at + uint64_t(out.segment_capacity) * 4u;
      blocks_at = tiles_at + uint64_t(out.draw_tiles) * 16u;
      entries_at = blocks_at + uint64_t(out.blocks) * 4u;
      result = ensure_readback(entries_at + uint64_t(out.entry_capacity) * 4u);

      if (result == BL_SUCCESS) {
        ID3D12GraphicsCommandList* list = s->list.Get();
        ID3D12Resource* scratch = s->transient.scratch.resource.Get();
        ID3D12Resource* rb = readback.Get();
        const D3D12_RESOURCE_BARRIER to_copy = transition(scratch, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
        const D3D12_RESOURCE_BARRIER to_uav = transition(scratch, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list->ResourceBarrier(1, &to_copy);
        list->CopyBufferRegion(rb, 0, scratch, out.counters.offset, 8u);
        list->CopyBufferRegion(rb, segments_at, scratch, out.segments.offset, uint64_t(out.segment_capacity) * 16u);
        list->CopyBufferRegion(rb, segment_draw_at, scratch, out.segment_draw.offset, uint64_t(out.segment_capacity) * 4u);
        list->CopyBufferRegion(rb, tiles_at, scratch, out.tiles.offset, uint64_t(out.draw_tiles) * 16u);
        list->CopyBufferRegion(rb, blocks_at, scratch, out.block_sums.offset, uint64_t(out.blocks) * 4u);
        list->CopyBufferRegion(rb, entries_at, scratch, out.entries.offset, uint64_t(out.entry_capacity) * 4u);
        list->ResourceBarrier(1, &to_uav);
        copied = true;
      }
    }

    // Submits whatever was recorded (also after a failure, the batch must not stay open) and waits for it.
    const BLResult batch_result = bl_d3d12_surface_drain_batches(s);
    if (result == BL_SUCCESS)
      result = batch_result;

    if (copied) {
      void* p = nullptr;
      D3D12_RANGE range { 0, size_t(readback_size) };
      if (FAILED(readback->Map(0, &range, &p)))
        return bl_make_error(BL_ERROR_INVALID_STATE);
      mapped = static_cast<const uint8_t*>(p);
    }
    return result;
  }

  BLResult run(const MergeTestDraw& draw) noexcept { return run(&draw, 1u); }

  // Accessors of the data read back by the last `run()`.
  uint32_t dword(uint64_t offset) const noexcept {
    uint32_t v = 0;
    if (mapped)
      memcpy(&v, mapped + offset, 4u);
    return v;
  }

  //! Segments the flatten step tried to emit, and how many of them were stored.
  uint32_t segment_counter() const noexcept { return dword(0); }
  uint32_t stored_segments() const noexcept { return bl_min(segment_counter(), out.segment_capacity); }
  //! Bin entries the binning tried to emit, and how many of them were stored.
  uint32_t entry_counter() const noexcept { return dword(4); }
  uint32_t stored_entries() const noexcept { return bl_min(entry_counter(), out.entry_capacity); }

  //! Segment `i`: a.x, a.y, b.x, b.y.
  void segment(uint32_t i, void* abxy) const noexcept { memcpy(abxy, mapped + segments_at + uint64_t(i) * 16u, 16u); }
  uint32_t segment_draw(uint32_t i) const noexcept { return dword(segment_draw_at + uint64_t(i) * 4u); }

  //! Draw tile `t`: bin count and backdrop (winding at its top-left corner).
  uint32_t tile_count(uint32_t t) const noexcept { return dword(tiles_at + uint64_t(t) * 16u); }
  int32_t tile_backdrop(uint32_t t) const noexcept { return int32_t(dword(tiles_at + uint64_t(t) * 16u + 12u)); }
  //! Index of draw tile `t`'s first bin entry.
  uint32_t tile_first_entry(uint32_t t) const noexcept {
    return dword(blocks_at + uint64_t(t >> 10) * 4u) + dword(tiles_at + uint64_t(t) * 16u + 8u);
  }
  uint32_t entry(uint32_t i) const noexcept { return dword(entries_at + uint64_t(i) * 4u); }
};

} // {Tests}
} // {bl}

//! \endcond

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
#endif // BLEND2D_D3D12_D3D12MERGE_TEST_P_H_INCLUDED
