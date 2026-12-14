// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12composition_p.h>
#include <blend2d/d3d12/d3d12flatten_p.h>
#include <blend2d/d3d12/d3d12merge_p.h>
#include <blend2d/d3d12/d3d12shaders_p.h>
#include <blend2d/d3d12/d3d12surface_p.h>

#include <string.h>

using Microsoft::WRL::ComPtr;

namespace bl::D3D12Engine {

// bl::D3D12Engine - Merge - Root Signature Layout
// ===============================================

static constexpr uint32_t kRootConstants = 0;
static constexpr uint32_t kRootUpload = 1;
static constexpr uint32_t kRootSegments = 2;
static constexpr uint32_t kRootCounters = 3;
static constexpr uint32_t kRootSegmentDraw = 4;
static constexpr uint32_t kRootTiles = 5;
static constexpr uint32_t kRootBlocks = 6;
static constexpr uint32_t kRootEntries = 7;
static constexpr uint32_t kRootDraws = 8;
static constexpr uint32_t kRootTarget = 9;
static constexpr uint32_t kRootImageCache = 10;
static constexpr uint32_t kRootParamCount = 11;

// draw_count, record_count, segment_capacity, entry_capacity, draw_tile_count, row_count, block_count, width, height,
// flags, table_offset, union_x0, union_y0 - the order of the constant buffer of merged.hlsl.
static constexpr uint32_t kRootConstantCount = 13;

// Thread group sizes of merged.hlsl.
static constexpr uint32_t kGroupSize = 64u;
static constexpr uint32_t kScanBlock = 1024u;

// Direct3D 12 limit of thread groups in one dispatch dimension.
static constexpr uint32_t kMaxGroupsPerDispatch = 65535u;

// Bytes per draw tile (count, cursor, local offset, backdrop).
static constexpr uint32_t kTileStride = 16u;

// Dword indexes of a draw table entry, see the kDraw* constants of merged.hlsl.
static constexpr uint32_t kDrawRecordOffset = 0;
static constexpr uint32_t kDrawRecordFirst = 1;
static constexpr uint32_t kDrawRecordCount = 2;
static constexpr uint32_t kDrawTileOrigin = 3;
static constexpr uint32_t kDrawTileSize = 4;
static constexpr uint32_t kDrawTileBase = 5;
static constexpr uint32_t kDrawRowBase = 6;
static constexpr uint32_t kDrawClip0 = 7;
static constexpr uint32_t kDrawClip1 = 8;
static constexpr uint32_t kDrawRaster = 9;
static constexpr uint32_t kDrawColor = 10;
static constexpr uint32_t kDrawTolerance = 11;
static constexpr uint32_t kDrawStyleOffset = 12;
static constexpr uint32_t kDrawClipFrac = 13;
static constexpr uint32_t kDrawMask = 14;

// Bit 7 of the fill rule byte of kDrawRaster: the draw has a mask (kDrawMask is only read when it's set, so draws
// without a mask don't load it per pixel; A/B in Task 6.15).
static constexpr uint32_t kDrawRasterHasMask = 0x80u;
static constexpr uint32_t kDrawDwords = BL_D3D12_MERGE_DRAW_SIZE / 4u;

static D3D12_RESOURCE_BARRIER uav_barrier(ID3D12Resource* resource) noexcept {
  D3D12_RESOURCE_BARRIER barrier {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  barrier.UAV.pResource = resource;
  return barrier;
}

static HRESULT create_pso(ID3D12Device* d3d, ID3D12RootSignature* root, const void* code, size_t size, ComPtr<ID3D12PipelineState>& out) noexcept {
  D3D12_COMPUTE_PIPELINE_STATE_DESC desc {};
  desc.pRootSignature = root;
  desc.CS.pShaderBytecode = code;
  desc.CS.BytecodeLength = size;
  return d3d->CreateComputePipelineState(&desc, IID_PPV_ARGS(&out));
}

static BL_INLINE uint64_t align_block(uint64_t size) noexcept {
  return (size + BL_D3D12_TRANSIENT_DEFAULT_ALIGNMENT - 1u) & ~uint64_t(BL_D3D12_TRANSIENT_DEFAULT_ALIGNMENT - 1u);
}

static BL_INLINE uint32_t div_ceil(uint32_t a, uint32_t b) noexcept {
  return (a + b - 1u) / b;
}

//! Scratch memory a group with these totals takes when it is closed (the allocations of `bl_d3d12_merge_close_group()`,
//! each rounded up to the ring's default alignment).
static uint64_t group_scratch_size(uint32_t draws, uint32_t segments, uint32_t tiles, uint32_t entries) noexcept {
  const uint32_t blocks = bl_max(div_ceil(tiles, kScanBlock), 1u);
  return align_block(2u * sizeof(uint32_t)) +
         align_block(uint64_t(draws) * BL_D3D12_MERGE_DRAW_SIZE) +
         align_block(uint64_t(segments) * BL_D3D12_FLATTEN_SEGMENT_SIZE) +
         align_block(uint64_t(segments) * sizeof(uint32_t)) +
         align_block(uint64_t(tiles) * kTileStride) +
         align_block(uint64_t(blocks) * sizeof(uint32_t)) +
         align_block(uint64_t(entries) * sizeof(uint32_t));
}

} // {bl::D3D12Engine}

// bl::D3D12Engine - Merge - Pipeline
// ==================================

BLResult bl_d3d12_merge_pipeline_init(BLD3D12MergePipeline* self, BLD3D12Device* device) noexcept {
  using namespace bl::D3D12Engine;

  self->reset();

  if (!device || !device->device)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ID3D12Device* d3d = device->device.Get();

  D3D12_DESCRIPTOR_RANGE range {};
  range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
  range.NumDescriptors = 1;
  range.BaseShaderRegister = 7;

  D3D12_ROOT_PARAMETER params[kRootParamCount] {};
  params[kRootConstants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[kRootConstants].Constants.Num32BitValues = kRootConstantCount;
  params[kRootUpload].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
  params[kRootUpload].Descriptor.ShaderRegister = 0;
  for (uint32_t i = kRootSegments; i <= kRootDraws; i++) {
    params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[i].Descriptor.ShaderRegister = i - kRootSegments;
  }
  params[kRootTarget].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[kRootTarget].DescriptorTable.NumDescriptorRanges = 1;
  params[kRootTarget].DescriptorTable.pDescriptorRanges = &range;
  params[kRootImageCache].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
  params[kRootImageCache].Descriptor.ShaderRegister = 1;

  D3D12_ROOT_SIGNATURE_DESC desc {};
  desc.NumParameters = kRootParamCount;
  desc.pParameters = params;

  ComPtr<ID3DBlob> blob, error;
  if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &error)))
    return bl_make_error(BL_ERROR_INVALID_STATE);
  if (FAILED(d3d->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&self->root_signature)))) {
    self->reset();
    return bl_make_error(BL_ERROR_INVALID_STATE);
  }

  ID3D12RootSignature* root = self->root_signature.Get();
  HRESULT hr = create_pso(d3d, root, g_merged_clear_cs, sizeof(g_merged_clear_cs), self->clear);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_merged_flatten_cs, sizeof(g_merged_flatten_cs), self->flatten);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_merged_segments_cs, sizeof(g_merged_segments_cs), self->segments);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_merged_scan_blocks_cs, sizeof(g_merged_scan_blocks_cs), self->scan_blocks);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_merged_scan_backdrop_cs, sizeof(g_merged_scan_backdrop_cs), self->scan_backdrop);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_merged_scan_top_cs, sizeof(g_merged_scan_top_cs), self->scan_top);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_merged_bin_fill_cs, sizeof(g_merged_bin_fill_cs), self->bin_fill);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_merged_fine_cs, sizeof(g_merged_fine_cs), self->fine);

  if (FAILED(hr)) {
    self->reset();
    return bl_make_error(hr == E_OUTOFMEMORY ? BL_ERROR_OUT_OF_MEMORY : BL_ERROR_INVALID_STATE);
  }
  return BL_SUCCESS;
}

// bl::D3D12Engine - Merge - Add Draw
// ==================================

BLResult bl_d3d12_merge_add_draw(BLD3D12SurfaceImpl* s, const BLD3D12MergeDraw* draw) noexcept {
  using namespace bl::D3D12Engine;

  const BLD3D12RasterParams* params = draw->params;
  if (params->fill_rule != BL_FILL_RULE_NON_ZERO && params->fill_rule != BL_FILL_RULE_EVEN_ODD)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (!bl_d3d12_comp_op_supported(params->comp_op))
    return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);
  if (!(draw->tolerance > 0.0f) || !draw->segment_bound || !draw->entry_bound)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  const BLD3D12RenderTarget& target = s->target;
  const uint32_t ts = BL_D3D12_BINNING_TILE_SIZE;
  const BLD3D12TileBox& box = draw->box;
  if (box.x0 >= box.x1 || box.y0 >= box.y1 || box.x1 > div_ceil(target.width, ts) || box.y1 > div_ceil(target.height, ts))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // The clip box: all zero means the whole target, edges beyond the target are clamped.
  uint32_t clip_x0 = 0, clip_y0 = 0, clip_x1 = target.width, clip_y1 = target.height;
  uint32_t clip_frac = 0;
  if (params->clip_x1 != 0 || params->clip_y1 != 0 || params->clip_x0 != 0 || params->clip_y0 != 0) {
    clip_x0 = params->clip_x0;
    clip_y0 = params->clip_y0;
    clip_frac = params->clip_frac;
    // The fraction of an edge clamped to the target no longer applies.
    if (params->clip_x1 > clip_x1)
      clip_frac &= 0xFF00FFFFu;
    if (params->clip_y1 > clip_y1)
      clip_frac &= 0x00FFFFFFu;
    clip_x1 = bl_min(params->clip_x1, clip_x1);
    clip_y1 = bl_min(params->clip_y1, clip_y1);
    if (clip_x0 >= clip_x1 || clip_y0 >= clip_y1)
      return BL_SUCCESS; // Nothing can be visible.
  }

  // The operator as the CPU context runs it (Task 6.12): blend modes are rewritten by Blend2D's simplification table,
  // which depends on the formats of the target and of the source.
  bl::FormatExt src_format;
  if (params->image)
    src_format = bl::FormatExt(params->image->format);
  else if (params->gradient)
    src_format = params->gradient->opaque ? bl::FormatExt::kFRGB32 : bl::FormatExt::kPRGB32;
  else
    src_format = params->color == 0u ? bl::FormatExt::kZERO32 : params->color >= 0xFF000000u ? bl::FormatExt::kFRGB32 : bl::FormatExt::kPRGB32;

  const bool solid = !params->image && !params->gradient;
  const BLD3D12ResolvedCompOp op = bl_d3d12_resolve_comp_op(params->comp_op, uint32_t(target.format), src_format, solid);
  if (op.nop)
    return BL_SUCCESS; // The operator leaves the target unchanged for this source.

  const uint32_t tiles_x = box.x1 - box.x0;
  const uint32_t tiles_y = box.y1 - box.y0;
  const uint32_t tiles = tiles_x * tiles_y;
  const uint32_t record_count = draw->record_count;

  // Limits a single draw can't exceed (see d3d12merge_p.h); only the record count may exceed the group's limit.
  if (draw->segment_bound > BL_D3D12_MERGE_MAX_SEGMENTS || draw->entry_bound > BL_D3D12_MERGE_MAX_ENTRIES ||
      tiles > BL_D3D12_MERGE_MAX_DRAW_TILES || tiles_y > BL_D3D12_MERGE_MAX_ROWS)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // One flatten dispatch covers at most 65535 * 64 records. More need over 150 MB of records, which the default upload
  // ring (128 MB) can't hold; a larger ring could, the draw is refused like one that doesn't fit the ring.
  if (record_count > kMaxGroupsPerDispatch * kGroupSize)
    return bl_make_error(BL_ERROR_OUT_OF_MEMORY);

  // A path without segments draws nothing.
  if (!record_count)
    return BL_SUCCESS;

  BLD3D12MergeGroup& g = s->merge_group;
  if (g.draw_count) {
    const bool full =
      g.draw_count >= bl_min(s->group_draw_limit, BL_D3D12_MERGE_MAX_DRAWS) ||
      uint64_t(g.record_count) + record_count > BL_D3D12_MERGE_MAX_RECORDS ||
      uint64_t(g.segment_capacity) + draw->segment_bound > BL_D3D12_MERGE_MAX_SEGMENTS ||
      uint64_t(g.entry_capacity) + draw->entry_bound > BL_D3D12_MERGE_MAX_ENTRIES ||
      uint64_t(g.draw_tiles) + tiles > BL_D3D12_MERGE_MAX_DRAW_TILES ||
      uint64_t(g.rows) + tiles_y > BL_D3D12_MERGE_MAX_ROWS ||
      group_scratch_size(g.draw_count + 1u, g.segment_capacity + draw->segment_bound, g.draw_tiles + tiles, g.entry_capacity + draw->entry_bound) > BL_D3D12_MERGE_GROUP_SCRATCH_BUDGET;
    if (full)
      BL_PROPAGATE(bl_d3d12_merge_close_group(s));
  }

  // The scratch memory of the whole batch is only allocated when its groups are closed. Keep it within half of the ring
  // so that closing never runs out: when it would not fit, the caller submits the batch and adds the draw again.
  const uint64_t group_need = group_scratch_size(g.draw_count + 1u, g.segment_capacity + draw->segment_bound, g.draw_tiles + tiles, g.entry_capacity + draw->entry_bound);
  if (bl_d3d12_surface_batch_has_work(s) && s->transient.scratch.frame_bytes + group_need > s->transient.scratch.size / 2u)
    return bl_make_error(BL_ERROR_OUT_OF_MEMORY);

  // The draw table of a group is allocated with its first draw (it stays allocated if the draw fails after this).
  if (!g.table.size)
    BL_PROPAGATE(bl_d3d12_transient_alloc_upload(&s->transient, &g.table, uint64_t(BL_D3D12_MERGE_MAX_DRAWS) * BL_D3D12_MERGE_DRAW_SIZE, 256u));

  BLD3D12TransientBlock source_block, image_block;
  BL_PROPAGATE(bl_d3d12_raster_upload_source(&s->transient, &s->image_cache, params, &source_block, &image_block));

  float tolerance = draw->tolerance;
  uint32_t tolerance_bits;
  memcpy(&tolerance_bits, &tolerance, sizeof(tolerance_bits));

  uint32_t e[kDrawDwords] {};
  e[kDrawRecordOffset] = uint32_t(draw->records.offset);
  e[kDrawRecordFirst] = g.record_count;
  e[kDrawRecordCount] = record_count;
  e[kDrawTileOrigin] = box.x0 | (box.y0 << 16);
  e[kDrawTileSize] = tiles_x | (tiles_y << 16);
  e[kDrawTileBase] = g.draw_tiles;
  e[kDrawRowBase] = g.rows;
  e[kDrawClip0] = clip_x0 | (clip_y0 << 16);
  e[kDrawClip1] = clip_x1 | (clip_y1 << 16);
  e[kDrawRaster] = params->fill_rule | (params->mask ? kDrawRasterHasMask : 0u) | (op.comp_op << 8) | (bl_min(params->alpha, 255u) << 16) | (op.flags << 24);
  e[kDrawColor] = params->color;
  e[kDrawTolerance] = tolerance_bits;
  e[kDrawStyleOffset] = uint32_t(source_block.offset);
  e[kDrawClipFrac] = clip_frac;
  // The mask record of a `fill_mask()` draw (Task 6.15) is part of the style record, never at offset 0.
  e[kDrawMask] = params->mask ? uint32_t(source_block.offset) + BL_D3D12_RASTER_MASK_RECORD_OFFSET : 0u;
  memcpy(static_cast<uint8_t*>(g.table.cpu_ptr) + size_t(g.draw_count) * BL_D3D12_MERGE_DRAW_SIZE, e, sizeof(e));

  if (g.draw_count == 0)
    g.union_box = box;
  else {
    g.union_box.x0 = bl_min(g.union_box.x0, box.x0);
    g.union_box.y0 = bl_min(g.union_box.y0, box.y0);
    g.union_box.x1 = bl_max(g.union_box.x1, box.x1);
    g.union_box.y1 = bl_max(g.union_box.y1, box.y1);
  }

  g.draw_count++;
  g.record_count += record_count;
  g.segment_capacity += draw->segment_bound;
  g.entry_capacity += draw->entry_bound;
  g.draw_tiles += tiles;
  g.rows += tiles_y;

  s->batch[s->batch_current].draw_count++;
  return BL_SUCCESS;
}

// bl::D3D12Engine - Merge - Close Group
// =====================================

BLResult bl_d3d12_merge_close_group(BLD3D12SurfaceImpl* s, BLD3D12MergeGroupOutput* output) noexcept {
  using namespace bl::D3D12Engine;

  if (output)
    *output = BLD3D12MergeGroupOutput{};

  BLD3D12MergeGroup& g = s->merge_group;
  BLD3D12TransientMemory* mem = &s->transient;
  ID3D12GraphicsCommandList* list = s->list.Get();

  // Images the group's draws inserted into the image cache are copied there first (Task 6.11), with the barriers that
  // make the cache readable by the passes below. Recorded before anything that can fail, so a slot inserted is always
  // filled.
  bl_d3d12_image_cache_close_group(&s->image_cache, list, mem->upload.resource.Get());

  if (!g.draw_count) {
    // A table allocated by a draw that failed afterwards belongs to the batch's memory, it's simply forgotten.
    g.table = BLD3D12TransientBlock{};
    return BL_SUCCESS;
  }

  const BLD3D12MergeGroup group = g;
  g = BLD3D12MergeGroup{};

  const uint32_t blocks = bl_max(div_ceil(group.draw_tiles, kScanBlock), 1u);

  BLD3D12TransientBlock counters, draws, segments, segment_draw, tiles, block_sums, entries;
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &counters, 2u * sizeof(uint32_t), 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &draws, uint64_t(group.draw_count) * BL_D3D12_MERGE_DRAW_SIZE, 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &segments, uint64_t(group.segment_capacity) * BL_D3D12_FLATTEN_SEGMENT_SIZE, 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &segment_draw, uint64_t(group.segment_capacity) * sizeof(uint32_t), 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &tiles, uint64_t(group.draw_tiles) * kTileStride, 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &block_sums, uint64_t(blocks) * sizeof(uint32_t), 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &entries, uint64_t(group.entry_capacity) * sizeof(uint32_t), 0));

  const BLD3D12MergePipeline* pipeline = &s->merge_pipeline;
  BLD3D12RenderTarget* target = &s->target;

  const uint32_t constants[kRootConstantCount] = {
    group.draw_count, group.record_count, group.segment_capacity, group.entry_capacity,
    group.draw_tiles, group.rows, blocks,
    target->width, target->height, target->format == BL_FORMAT_XRGB32 ? 1u : 0u,
    uint32_t(group.table.offset), group.union_box.x0, group.union_box.y0
  };

  BLD3D12BatchSlot* slot = &s->batch[s->batch_current];
  const uint32_t stamp = slot->check_count * BL_D3D12_PROFILE_DRAW_STAMPS;

  ID3D12Resource* scratch = mem->scratch.resource.Get();
  const D3D12_RESOURCE_BARRIER scratch_barrier = uav_barrier(scratch);
  const D3D12_RESOURCE_BARRIER target_barrier = uav_barrier(target->texture.Get());

  bl_d3d12_surface_timestamp(s, stamp);

  ID3D12DescriptorHeap* heaps[] = { target->uav_heap.Get() };
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(pipeline->root_signature.Get());
  list->SetComputeRoot32BitConstants(kRootConstants, kRootConstantCount, constants, 0);
  list->SetComputeRootShaderResourceView(kRootUpload, mem->upload.gpu_base);
  list->SetComputeRootUnorderedAccessView(kRootSegments, segments.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootCounters, counters.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootSegmentDraw, segment_draw.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootTiles, tiles.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootBlocks, block_sums.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootEntries, entries.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootDraws, draws.gpu_address);
  list->SetComputeRootDescriptorTable(kRootTarget, target->uav_heap->GetGPUDescriptorHandleForHeapStart());
  list->SetComputeRootShaderResourceView(kRootImageCache, s->image_cache.gpu_base);

  // 1. Counters, draw tiles, draw table.
  const uint32_t clear_threads = bl_max(bl_max(group.draw_tiles, group.draw_count * kDrawDwords), 1u);
  list->SetPipelineState(pipeline->clear.Get());
  list->Dispatch(div_ceil(clear_threads, kGroupSize), 1, 1);
  list->ResourceBarrier(1, &scratch_barrier);

  // 2. Flatten all records.
  list->SetPipelineState(pipeline->flatten.Get());
  list->Dispatch(div_ceil(group.record_count, kGroupSize), 1, 1);
  list->ResourceBarrier(1, &scratch_barrier);
  bl_d3d12_surface_timestamp(s, stamp + 1u);

  // 3. Bin counts and backdrop deltas of every segment (the dispatch covers the capacity, the real count is GPU-only).
  const uint32_t segment_groups = div_ceil(group.segment_capacity, kGroupSize);
  list->SetPipelineState(pipeline->segments.Get());
  list->Dispatch(segment_groups, 1, 1);
  list->ResourceBarrier(1, &scratch_barrier);
  bl_d3d12_surface_timestamp(s, stamp + 2u);

  // 4. Scans of the counts (per block) and of the backdrops (per row), independent of each other.
  list->SetPipelineState(pipeline->scan_blocks.Get());
  list->Dispatch(blocks, 1, 1);
  list->SetPipelineState(pipeline->scan_backdrop.Get());
  list->Dispatch(group.rows, 1, 1);
  list->ResourceBarrier(1, &scratch_barrier);

  // 5. Scan of the block sums.
  list->SetPipelineState(pipeline->scan_top.Get());
  list->Dispatch(1, 1, 1);
  list->ResourceBarrier(1, &scratch_barrier);
  bl_d3d12_surface_timestamp(s, stamp + 3u);

  // 6. Bin entries.
  list->SetPipelineState(pipeline->bin_fill.Get());
  list->Dispatch(segment_groups, 1, 1);
  list->ResourceBarrier(1, &scratch_barrier);
  bl_d3d12_surface_timestamp(s, stamp + 4u);

  // 7. Fine rasterization and composition of all draws, tile by tile.
  list->SetPipelineState(pipeline->fine.Get());
  list->Dispatch(group.union_box.x1 - group.union_box.x0, group.union_box.y1 - group.union_box.y0, 1);
  list->ResourceBarrier(1, &scratch_barrier);
  list->ResourceBarrier(1, &target_barrier);
  bl_d3d12_surface_timestamp(s, stamp + 5u);

  BLD3D12DrawCheck& check = slot->draws[slot->check_count++];
  check.counter_offset = counters.offset;
  check.total_offset = counters.offset + sizeof(uint32_t);
  check.segment_capacity = group.segment_capacity;
  check.entry_capacity = group.entry_capacity;

  if (s->profiler.enabled) {
    BLD3D12SurfaceProfile& p = s->profiler.data;
    p.merged_groups++;
    p.draw_tiles += group.draw_tiles;
    p.fine_tiles += uint64_t(group.union_box.x1 - group.union_box.x0) * (group.union_box.y1 - group.union_box.y0);
    p.segment_threads += uint64_t(segment_groups) * kGroupSize;
  }

  if (output) {
    output->counters = counters;
    output->segments = segments;
    output->segment_draw = segment_draw;
    output->tiles = tiles;
    output->block_sums = block_sums;
    output->entries = entries;
    output->draw_count = group.draw_count;
    output->record_count = group.record_count;
    output->segment_capacity = group.segment_capacity;
    output->entry_capacity = group.entry_capacity;
    output->draw_tiles = group.draw_tiles;
    output->blocks = blocks;
  }
  return BL_SUCCESS;
}

#endif // BL_BUILD_OPT_GPU_D3D12
