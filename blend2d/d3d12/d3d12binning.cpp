// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12binning_p.h>
#include <blend2d/d3d12/d3d12shaders_p.h>

#include <string.h>

using Microsoft::WRL::ComPtr;

namespace bl::D3D12Engine {

// bl::D3D12Engine - Binning - Root Signature Layout
// =================================================

static constexpr uint32_t kRootConstants = 0;
static constexpr uint32_t kRootSegments = 1;
static constexpr uint32_t kRootSegmentCounter = 2;
static constexpr uint32_t kRootTileCounts = 3;
static constexpr uint32_t kRootTileOffsets = 4;
static constexpr uint32_t kRootTileCursors = 5;
static constexpr uint32_t kRootEntries = 6;
static constexpr uint32_t kRootTotal = 7;
static constexpr uint32_t kRootParamCount = 8;

// tiles_x, tiles_y, segment_capacity, bin_capacity, base_index, tile_count, tile_x0, tile_y0 - the order of the
// constant buffer of binning.hlsl.
static constexpr uint32_t kRootConstantCount = 8;
static constexpr uint32_t kRootConstantBaseIndex = 4;

// Direct3D 12 limit of thread groups in one dispatch dimension.
static constexpr uint32_t kMaxGroupsPerDispatch = 65535;

// Thread group size of `bin_clear`.
static constexpr uint32_t kClearGroupSize = 64u;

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

} // {bl::D3D12Engine}

// bl::D3D12Engine - Binning - Pipeline
// ====================================

BLResult bl_d3d12_binning_pipeline_init(BLD3D12BinningPipeline* self, BLD3D12Device* device) noexcept {
  using namespace bl::D3D12Engine;

  self->reset();

  if (!device || !device->device)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ID3D12Device* d3d = device->device.Get();

  D3D12_ROOT_PARAMETER params[kRootParamCount] {};
  params[kRootConstants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[kRootConstants].Constants.Num32BitValues = kRootConstantCount;
  for (uint32_t i = kRootSegments; i < kRootParamCount; i++) {
    params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[i].Descriptor.ShaderRegister = i - kRootSegments;
  }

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
  HRESULT hr = create_pso(d3d, root, g_bin_clear_cs, sizeof(g_bin_clear_cs), self->clear);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_bin_count_cs, sizeof(g_bin_count_cs), self->count);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_bin_scan_cs, sizeof(g_bin_scan_cs), self->scan);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_bin_fill_cs, sizeof(g_bin_fill_cs), self->fill);

  if (FAILED(hr)) {
    self->reset();
    return bl_make_error(hr == E_OUTOFMEMORY ? BL_ERROR_OUT_OF_MEMORY : BL_ERROR_INVALID_STATE);
  }
  return BL_SUCCESS;
}

// bl::D3D12Engine - Binning - Record
// ==================================

BLResult bl_d3d12_bin_segments(
  const BLD3D12BinningPipeline* pipeline,
  BLD3D12TransientMemory* mem,
  ID3D12GraphicsCommandList* list,
  const BLD3D12FlattenOutput* flat,
  uint32_t width,
  uint32_t height,
  uint32_t entry_capacity,
  BLD3D12BinningOutput* output,
  const BLD3D12TileBox* box) noexcept {

  using namespace bl::D3D12Engine;

  if (!pipeline || !pipeline->fill || !mem || !list || !flat || !output)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  memset(output, 0, sizeof(*output));

  if (!width || !height || !entry_capacity)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  if (!flat->record_count)
    return BL_SUCCESS;

  if (!flat->capacity)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  const uint32_t grid_x = (width + BL_D3D12_BINNING_TILE_SIZE - 1u) / BL_D3D12_BINNING_TILE_SIZE;
  const uint32_t grid_y = (height + BL_D3D12_BINNING_TILE_SIZE - 1u) / BL_D3D12_BINNING_TILE_SIZE;

  BLD3D12TileBox b { 0u, 0u, grid_x, grid_y };
  if (box) {
    if (box->x0 >= box->x1 || box->y0 >= box->y1 || box->x1 > grid_x || box->y1 > grid_y)
      return bl_make_error(BL_ERROR_INVALID_VALUE);
    b = *box;
  }

  const uint32_t tiles_x = b.x1 - b.x0;
  const uint32_t tiles_y = b.y1 - b.y0;
  const uint64_t tile_count = uint64_t(tiles_x) * tiles_y;

  // `bin_clear` is a single dispatch.
  if (tile_count > uint64_t(kMaxGroupsPerDispatch) * kClearGroupSize)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLD3D12TransientBlock counts, offsets, cursors, total, entries;
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &counts, tile_count * sizeof(uint32_t), 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &offsets, tile_count * sizeof(uint32_t), 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &cursors, tile_count * sizeof(uint32_t), 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &total, sizeof(uint32_t), 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &entries, uint64_t(entry_capacity) * sizeof(uint32_t), 0));

  output->tile_counts = counts;
  output->tile_offsets = offsets;
  output->entries = entries;
  output->total = total;
  output->tile_x0 = b.x0;
  output->tile_y0 = b.y0;
  output->tiles_x = tiles_x;
  output->tiles_y = tiles_y;
  output->entry_capacity = entry_capacity;

  const uint32_t constants[kRootConstantCount] = {
    tiles_x, tiles_y, flat->capacity, entry_capacity, 0u, uint32_t(tile_count), b.x0, b.y0
  };

  ID3D12Resource* scratch = mem->scratch.resource.Get();
  const D3D12_RESOURCE_BARRIER barrier = uav_barrier(scratch);

  list->SetComputeRootSignature(pipeline->root_signature.Get());
  list->SetComputeRoot32BitConstants(kRootConstants, kRootConstantCount, constants, 0);
  list->SetComputeRootUnorderedAccessView(kRootSegments, flat->segments.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootSegmentCounter, flat->counter.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootTileCounts, counts.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootTileOffsets, offsets.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootTileCursors, cursors.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootEntries, entries.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootTotal, total.gpu_address);

  // The flatten pass ended with a UAV barrier, so its output is visible here.
  list->SetPipelineState(pipeline->clear.Get());
  list->Dispatch(uint32_t((tile_count + kClearGroupSize - 1u) / kClearGroupSize), 1, 1);
  list->ResourceBarrier(1, &barrier);

  const uint32_t total_groups = (flat->capacity + BL_D3D12_BINNING_GROUP_SIZE - 1u) / BL_D3D12_BINNING_GROUP_SIZE;

  for (uint32_t pass = 0; pass < 2; pass++) {
    if (pass == 1) {
      list->SetPipelineState(pipeline->scan.Get());
      list->Dispatch(1, 1, 1);
      list->ResourceBarrier(1, &barrier);
    }

    list->SetPipelineState(pass == 0 ? pipeline->count.Get() : pipeline->fill.Get());
    for (uint32_t group = 0; group < total_groups; group += kMaxGroupsPerDispatch) {
      const uint32_t groups = total_groups - group < kMaxGroupsPerDispatch ? total_groups - group : kMaxGroupsPerDispatch;
      list->SetComputeRoot32BitConstant(kRootConstants, group * BL_D3D12_BINNING_GROUP_SIZE, kRootConstantBaseIndex);
      list->Dispatch(groups, 1, 1);
    }
    // After the count dispatches the scan reads the counts, after the fill dispatches the caller reads the output.
    list->ResourceBarrier(1, &barrier);
  }

  return BL_SUCCESS;
}

#endif // BL_BUILD_OPT_GPU_D3D12
