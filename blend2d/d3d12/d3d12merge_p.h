// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12MERGE_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12MERGE_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/path.h>
#include <blend2d/d3d12/d3d12binning_p.h>
#include <blend2d/d3d12/d3d12device_p.h>
#include <blend2d/d3d12/d3d12raster_p.h>
#include <blend2d/d3d12/d3d12transient_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

// Merged draws (Task 6.9b, docs/design-proposal-task-6.9b.md)
// ===========================================================
//
// The draws of a batch are collected into a *group* (host side: curve records, style records and image data go to the
// upload ring right away, a 64 byte entry per draw goes to the group's draw table). When the group is closed, its
// passes are recorded once for all of its draws (merged.hlsl): 7 dependent steps per group instead of ~10 per draw.
//
// A group is closed when its batch is submitted, before a texture upload into the target, when one of the limits
// below would be exceeded, and before a draw that has to use the per-draw path (one that exceeds a limit on its own).

//! Maximum number of draws of a group (the fine pass keeps their tile boxes in group-shared memory).
static constexpr uint32_t BL_D3D12_MERGE_MAX_DRAWS = 256u;

//! Limits of a group, chosen so that every dispatch of merged.hlsl stays below 65535 thread groups and the two-level
//! scan of the draw tiles (1024 x 1024) covers them.
static constexpr uint32_t BL_D3D12_MERGE_MAX_RECORDS = 1u << 21;
static constexpr uint32_t BL_D3D12_MERGE_MAX_SEGMENTS = 1u << 21;
static constexpr uint32_t BL_D3D12_MERGE_MAX_ENTRIES = 1u << 23;
static constexpr uint32_t BL_D3D12_MERGE_MAX_DRAW_TILES = 1u << 20;
static constexpr uint32_t BL_D3D12_MERGE_MAX_ROWS = 65535u;

//! Scratch memory of one group above which the group is closed before a draw is added (a single draw may need more).
static constexpr uint64_t BL_D3D12_MERGE_GROUP_SCRATCH_BUDGET = 48u * 1024u * 1024u;

//! Size of a draw table entry, the layout is described by the `kDraw*` constants of merged.hlsl.
static constexpr uint32_t BL_D3D12_MERGE_DRAW_SIZE = 64u;

//! Root signature and pipelines of merged.hlsl.
struct BLD3D12MergePipeline {
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> clear;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> flatten;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> segments;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> scan_blocks;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> scan_backdrop;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> scan_top;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> bin_fill;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> fine;

  void reset() noexcept {
    fine.Reset();
    bin_fill.Reset();
    scan_top.Reset();
    scan_backdrop.Reset();
    scan_blocks.Reset();
    segments.Reset();
    flatten.Reset();
    clear.Reset();
    root_signature.Reset();
  }
};

//! The open group: its draw table lives in the upload ring (written as draws are added), the sums size its scratch
//! memory and dispatches when it is closed.
struct BLD3D12MergeGroup {
  //! Draw table, `BL_D3D12_MERGE_MAX_DRAWS` entries, allocated with the first draw of the group.
  BLD3D12TransientBlock table;
  uint32_t draw_count;
  uint32_t record_count;
  uint32_t segment_capacity;
  uint32_t entry_capacity;
  uint32_t draw_tiles;
  uint32_t rows;
  //! Union of the draws' tile boxes (the tiles the fine pass covers).
  BLD3D12TileBox union_box;
};

//! What a draw of a group needs: the path, its host bounds and the raster parameters (see `record_draw()` in
//! d3d12context.cpp, which computes them for both paths).
struct BLD3D12MergeDraw {
  const BLPathView* path;
  float tolerance;
  //! Upper bounds of the draw's segments and bin entries (the per-draw path reserves the same).
  uint32_t segment_bound;
  uint32_t entry_bound;
  //! The draw's tile box (Task 6.9a), inside the target.
  BLD3D12TileBox box;
  const BLD3D12RasterParams* params;
};

struct BLD3D12SurfaceImpl;

//! Creates the root signature and the pipelines, the device must outlive `self`.
BL_HIDDEN BLResult bl_d3d12_merge_pipeline_init(BLD3D12MergePipeline* self, BLD3D12Device* device) noexcept;

//! Adds a draw to the open group of the surface's open batch (closing the group first when the draw would exceed one
//! of its limits). Nothing is recorded into the command list.
//!
//! `*per_draw` is set when the draw exceeds a limit on its own: nothing was added and the caller records it with the
//! per-draw passes (after `bl_d3d12_merge_close_group()`). Returns `BL_ERROR_OUT_OF_MEMORY` when the upload ring is
//! exhausted or the batch's scratch memory would exceed half of the ring: the caller submits the batch and tries
//! again, like for the per-draw path. A draw whose path has no records, or whose clip box is empty, adds nothing.
BL_HIDDEN BLResult bl_d3d12_merge_add_draw(BLD3D12SurfaceImpl* s, const BLD3D12MergeDraw* draw, bool* per_draw) noexcept;

//! Records the passes of the open group (if it has draws) into the open command list and empties the group. On failure
//! the draws of the group are lost and the error is returned.
BL_HIDDEN BLResult bl_d3d12_merge_close_group(BLD3D12SurfaceImpl* s) noexcept;

//! Empties the open group without recording anything (the batch was dropped or the surface is reset).
static BL_INLINE void bl_d3d12_merge_discard_group(BLD3D12MergeGroup* group) noexcept {
  group->draw_count = 0;
}

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12MERGE_P_H_INCLUDED
