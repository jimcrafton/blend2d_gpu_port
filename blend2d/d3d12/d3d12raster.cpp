// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/core/gradient.h>
#include <blend2d/d3d12/d3d12raster_p.h>
#include <blend2d/d3d12/d3d12shaders_p.h>

using Microsoft::WRL::ComPtr;

namespace bl::D3D12Engine {

// bl::D3D12Engine - Raster - Root Signature Layout
// ================================================

static constexpr uint32_t kRootConstants = 0;
static constexpr uint32_t kRootSegments = 1;
static constexpr uint32_t kRootSegmentCounter = 2;
static constexpr uint32_t kRootTileOffsets = 3;
static constexpr uint32_t kRootTileCounts = 4;
static constexpr uint32_t kRootEntries = 5;
static constexpr uint32_t kRootBackdrop = 6;
static constexpr uint32_t kRootTarget = 7;
static constexpr uint32_t kRootSource = 8;
static constexpr uint32_t kRootImage = 9;
static constexpr uint32_t kRootParamCount = 10;

// Constant buffer `Source` of raster.hlsl (b1): 8 uints, 6 matrix floats and 2 of padding (image), then 4 + 8 uints and
// 16 floats (gradients), 176 bytes in a 256 byte block. Also bound as the image SRV of solid fills (never read) so that
// every root parameter is always set.
static constexpr uint32_t kSourceBlockSize = 256u;
static constexpr uint32_t kSourceKindSolid = 0u;
static constexpr uint32_t kSourceKindImage = 1u;
static constexpr uint32_t kSourceKindLinear = 2u;
static constexpr uint32_t kSourceKindRadial = 3u;
static constexpr uint32_t kSourceKindConic = 4u;

// Dword index of the image base (`s_pad0`), used by merged draws only.
static constexpr uint32_t kSourceImageBase = 6u;

// Dword indexes of the gradient part of `Source`.
static constexpr uint32_t kSourceMaxi = 16u;
static constexpr uint32_t kSourcePt = 20u;
static constexpr uint32_t kSourceGradientFloats = 28u;

// tiles_x, tiles_y, width, height, segment_capacity, bin_capacity, fill_rule, comp_op, color, flags, base_index,
// tile_count, clip_x0, clip_y0, clip_x1, clip_y1, tile_x0, tile_y0 - the same order as the constant buffer of raster.hlsl.
static constexpr uint32_t kRootConstantCount = 18;
static constexpr uint32_t kRootConstantBaseIndex = 10;

// Direct3D 12 limit of thread groups in one dispatch dimension.
static constexpr uint32_t kMaxGroupsPerDispatch = 65535;

// Thread group size of `raster_clear`.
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

// bl::D3D12Engine - Raster - Pipeline
// ===================================

BLResult bl_d3d12_raster_pipeline_init(BLD3D12RasterPipeline* self, BLD3D12Device* device) noexcept {
  using namespace bl::D3D12Engine;

  self->reset();

  if (!device || !device->device)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ID3D12Device* d3d = device->device.Get();

  D3D12_DESCRIPTOR_RANGE range {};
  range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
  range.NumDescriptors = 1;
  range.BaseShaderRegister = 6;

  D3D12_ROOT_PARAMETER params[kRootParamCount] {};
  params[kRootConstants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[kRootConstants].Constants.Num32BitValues = kRootConstantCount;
  for (uint32_t i = kRootSegments; i <= kRootBackdrop; i++) {
    params[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    params[i].Descriptor.ShaderRegister = i - kRootSegments;
  }
  params[kRootSource].ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
  params[kRootSource].Descriptor.ShaderRegister = 1;
  params[kRootImage].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
  params[kRootImage].Descriptor.ShaderRegister = 0;
  params[kRootTarget].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[kRootTarget].DescriptorTable.NumDescriptorRanges = 1;
  params[kRootTarget].DescriptorTable.pDescriptorRanges = &range;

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
  HRESULT hr = create_pso(d3d, root, g_raster_clear_cs, sizeof(g_raster_clear_cs), self->clear);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_raster_delta_cs, sizeof(g_raster_delta_cs), self->delta);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_raster_scan_cs, sizeof(g_raster_scan_cs), self->scan);
  if (SUCCEEDED(hr))
    hr = create_pso(d3d, root, g_raster_fine_cs, sizeof(g_raster_fine_cs), self->raster);

  if (FAILED(hr)) {
    self->reset();
    return bl_make_error(hr == E_OUTOFMEMORY ? BL_ERROR_OUT_OF_MEMORY : BL_ERROR_INVALID_STATE);
  }
  return BL_SUCCESS;
}

// bl::D3D12Engine - Raster - Record
// =================================

BLResult bl_d3d12_raster_tiles(
  const BLD3D12RasterPipeline* pipeline,
  BLD3D12TransientMemory* mem,
  ID3D12GraphicsCommandList* list,
  const BLD3D12FlattenOutput* flat,
  const BLD3D12BinningOutput* bins,
  BLD3D12RenderTarget* target,
  const BLD3D12RasterParams* params) noexcept {

  using namespace bl::D3D12Engine;

  if (!pipeline || !pipeline->raster || !mem || !list || !flat || !bins || !target || !params)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  if (!flat->record_count)
    return BL_SUCCESS;

  if (!target->texture || !target->uav_heap)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  if (params->fill_rule != BL_FILL_RULE_NON_ZERO && params->fill_rule != BL_FILL_RULE_EVEN_ODD)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  if (!bl_d3d12_comp_op_supported(params->comp_op))
    return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

  // The passes cover the tile box the binning pass used (Task 6.9a), which must lie inside the target's tile grid.
  const uint32_t grid_x = (target->width + BL_D3D12_BINNING_TILE_SIZE - 1u) / BL_D3D12_BINNING_TILE_SIZE;
  const uint32_t grid_y = (target->height + BL_D3D12_BINNING_TILE_SIZE - 1u) / BL_D3D12_BINNING_TILE_SIZE;
  const uint32_t tiles_x = bins->tiles_x;
  const uint32_t tiles_y = bins->tiles_y;
  if (!tiles_x || !tiles_y || uint64_t(bins->tile_x0) + tiles_x > grid_x || uint64_t(bins->tile_y0) + tiles_y > grid_y ||
      !bins->entry_capacity || !flat->capacity)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  const uint64_t tile_count = uint64_t(tiles_x) * tiles_y;
  if (tile_count > uint64_t(kMaxGroupsPerDispatch) * kClearGroupSize)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  uint32_t clip_x0 = 0, clip_y0 = 0, clip_x1 = target->width, clip_y1 = target->height;
  if (params->clip_x1 != 0 || params->clip_y1 != 0 || params->clip_x0 != 0 || params->clip_y0 != 0) {
    clip_x0 = params->clip_x0;
    clip_y0 = params->clip_y0;
    clip_x1 = params->clip_x1 < clip_x1 ? params->clip_x1 : clip_x1;
    clip_y1 = params->clip_y1 < clip_y1 ? params->clip_y1 : clip_y1;
    if (clip_x0 >= clip_x1 || clip_y0 >= clip_y1)
      return BL_SUCCESS; // Nothing can be visible.
  }

  // Source parameters (and the pixels of an image source) go to the upload ring. Like the backdrop they are allocated
  // before the first command is recorded.
  BLD3D12TransientBlock source_block, image_block;
  BL_PROPAGATE(bl_d3d12_raster_upload_source(mem, params, &source_block, &image_block));
  const bool has_image = params->image || params->gradient;

  BLD3D12TransientBlock backdrop;
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &backdrop, tile_count * sizeof(uint32_t), 0));

  // Bit 0: no destination alpha, bits 8..15: alpha multiplied into the coverage mask.
  const uint32_t flags = (target->format == BL_FORMAT_XRGB32 ? 1u : 0u) | ((params->alpha > 255u ? 255u : params->alpha) << 8);
  uint32_t constants[kRootConstantCount] = {
    tiles_x, tiles_y, target->width, target->height,
    flat->capacity, bins->entry_capacity,
    params->fill_rule, params->comp_op, params->color, flags,
    0u, uint32_t(tile_count),
    clip_x0, clip_y0, clip_x1, clip_y1,
    bins->tile_x0, bins->tile_y0
  };

  ID3D12Resource* scratch = mem->scratch.resource.Get();
  const D3D12_RESOURCE_BARRIER scratch_barrier = uav_barrier(scratch);
  const D3D12_RESOURCE_BARRIER target_barrier = uav_barrier(target->texture.Get());

  ID3D12DescriptorHeap* heaps[] = { target->uav_heap.Get() };
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(pipeline->root_signature.Get());
  list->SetComputeRoot32BitConstants(kRootConstants, kRootConstantCount, constants, 0);
  list->SetComputeRootUnorderedAccessView(kRootSegments, flat->segments.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootSegmentCounter, flat->counter.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootTileOffsets, bins->tile_offsets.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootTileCounts, bins->tile_counts.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootEntries, bins->entries.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootBackdrop, backdrop.gpu_address);
  list->SetComputeRootConstantBufferView(kRootSource, source_block.gpu_address);
  list->SetComputeRootShaderResourceView(kRootImage, has_image ? image_block.gpu_address : source_block.gpu_address);
  list->SetComputeRootDescriptorTable(kRootTarget, target->uav_heap->GetGPUDescriptorHandleForHeapStart());

  // The binning pass ended with a UAV barrier on the scratch buffer, so its output is visible here.
  list->SetPipelineState(pipeline->clear.Get());
  list->Dispatch(uint32_t((tile_count + kClearGroupSize - 1u) / kClearGroupSize), 1, 1);
  list->ResourceBarrier(1, &scratch_barrier);

  list->SetPipelineState(pipeline->delta.Get());
  const uint32_t total_groups = (flat->capacity + BL_D3D12_RASTER_DELTA_GROUP_SIZE - 1u) / BL_D3D12_RASTER_DELTA_GROUP_SIZE;
  for (uint32_t group = 0; group < total_groups; group += kMaxGroupsPerDispatch) {
    const uint32_t groups = total_groups - group < kMaxGroupsPerDispatch ? total_groups - group : kMaxGroupsPerDispatch;
    list->SetComputeRoot32BitConstant(kRootConstants, group * BL_D3D12_RASTER_DELTA_GROUP_SIZE, kRootConstantBaseIndex);
    list->Dispatch(groups, 1, 1);
  }
  list->ResourceBarrier(1, &scratch_barrier);

  list->SetPipelineState(pipeline->scan.Get());
  list->Dispatch(tiles_y, 1, 1);
  list->ResourceBarrier(1, &scratch_barrier);

  list->SetPipelineState(pipeline->raster.Get());
  list->Dispatch(tiles_x, tiles_y, 1);
  list->ResourceBarrier(1, &scratch_barrier);
  list->ResourceBarrier(1, &target_barrier);

  return BL_SUCCESS;
}

BLResult bl_d3d12_raster_upload_source(
  BLD3D12TransientMemory* mem,
  const BLD3D12RasterParams* params,
  BLD3D12TransientBlock* source_block_out,
  BLD3D12TransientBlock* image_block_out) noexcept {

  using namespace bl::D3D12Engine;

  *source_block_out = BLD3D12TransientBlock{};
  *image_block_out = BLD3D12TransientBlock{};

  const BLD3D12ImageSource* image = params->image;
  if (image) {
    if (!image->pixels || !image->width || !image->height)
      return bl_make_error(BL_ERROR_INVALID_VALUE);
    if ((image->format != BL_FORMAT_PRGB32 && image->format != BL_FORMAT_XRGB32) || image->extend > BL_EXTEND_MODE_COMPLEX_MAX_VALUE || image->filter > 1u)
      return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);
  }

  const BLD3D12GradientSource* gradient = params->gradient;
  if (gradient) {
    if (image || !gradient->lut || !gradient->lut_size || gradient->type > BL_GRADIENT_TYPE_MAX_VALUE ||
        gradient->extend > BL_EXTEND_MODE_SIMPLE_MAX_VALUE || gradient->dither > 1u)
      return bl_make_error(BL_ERROR_INVALID_VALUE);
  }

  BLD3D12TransientBlock source_block;
  BL_PROPAGATE(bl_d3d12_transient_alloc_upload(mem, &source_block, kSourceBlockSize, 256u));

  BLD3D12TransientBlock image_block {};
  if (image) {
    const uint64_t image_size = uint64_t(image->width) * image->height * 4u;
    BL_PROPAGATE(bl_d3d12_transient_alloc_upload(mem, &image_block, image_size, 256u));

    const uint8_t* src_row = static_cast<const uint8_t*>(image->pixels);
    uint8_t* dst_row = static_cast<uint8_t*>(image_block.cpu_ptr);
    for (uint32_t y = 0; y < image->height; y++) {
      memcpy(dst_row, src_row, size_t(image->width) * 4u);
      src_row += image->stride;
      dst_row += size_t(image->width) * 4u;
    }
  }
  else if (gradient) {
    // The gradient table goes to the same SRV as the pixels of an image.
    const uint64_t lut_bytes = uint64_t(gradient->lut_size) * (gradient->dither ? 8u : 4u);
    BL_PROPAGATE(bl_d3d12_transient_alloc_upload(mem, &image_block, lut_bytes, 256u));
    memcpy(image_block.cpu_ptr, gradient->lut, size_t(lut_bytes));
  }

  {
    uint32_t* u = static_cast<uint32_t*>(source_block.cpu_ptr);
    float* f = reinterpret_cast<float*>(u + 8);
    memset(u, 0, kSourceBlockSize);
    if (gradient) {
      static constexpr uint32_t kind_of_type[] = { kSourceKindLinear, kSourceKindRadial, kSourceKindConic };
      u[0] = kind_of_type[gradient->type];
      u[1] = gradient->lut_size;
      u[4] = gradient->extend;
      u[5] = gradient->dither;
      u[kSourceMaxi + 0] = gradient->maxi;
      u[kSourceMaxi + 1] = gradient->rori;
      u[kSourcePt + 0] = uint32_t(gradient->pt);
      u[kSourcePt + 1] = uint32_t(gradient->pt >> 32);
      u[kSourcePt + 2] = uint32_t(gradient->dt);
      u[kSourcePt + 3] = uint32_t(gradient->dt >> 32);
      u[kSourcePt + 4] = uint32_t(gradient->dy);
      u[kSourcePt + 5] = uint32_t(gradient->dy >> 32);
      memcpy(u + kSourceGradientFloats, gradient->g, sizeof(gradient->g));
    }
    else if (image) {
      u[0] = kSourceKindImage;
      u[1] = image->width;
      u[2] = image->height;
      u[3] = image->format == BL_FORMAT_XRGB32 ? 1u : 0u;
      u[4] = image->extend;
      u[5] = image->filter;
      for (uint32_t i = 0; i < 6; i++)
        f[i] = image->m[i];
    }
    else {
      u[0] = kSourceKindSolid;
    }
    // Byte offset of the pixels / table in the upload ring: merged draws (Task 6.9b) read them from the whole ring,
    // the per-draw raster pass binds the block itself and ignores this dword.
    u[kSourceImageBase] = uint32_t(image_block.offset);
  }

  *source_block_out = source_block;
  *image_block_out = image_block;
  return BL_SUCCESS;
}

#endif // BL_BUILD_OPT_GPU_D3D12
