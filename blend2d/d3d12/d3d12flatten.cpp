// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12flatten_p.h>
#include <blend2d/d3d12/d3d12shaders_p.h>
#include <blend2d/support/math_p.h>

#include <string.h>

using Microsoft::WRL::ComPtr;

namespace bl::D3D12Engine {

// bl::D3D12Engine - Flatten - Root Signature Layout
// =================================================

// Parameter indexes of the root signature shared by `flatten` and `clear_counter`.
static constexpr uint32_t kRootConstants = 0;
static constexpr uint32_t kRootRecords = 1;
static constexpr uint32_t kRootSegments = 2;
static constexpr uint32_t kRootCounter = 3;

static constexpr uint32_t kRootConstantCount = 4;
static constexpr uint32_t kRootConstantBaseIndex = 3;

// Direct3D 12 limit of thread groups in one dispatch dimension.
static constexpr uint32_t kMaxGroupsPerDispatch = 65535;

// bl::D3D12Engine - Flatten - Record Writer
// =========================================

//! Converts path data to curve records written sequentially into (write-combined) upload memory.
struct RecordWriter {
  uint8_t* ptr;
  uint32_t count;

  void emit(uint32_t type, const float (&pts)[4][2]) noexcept {
    uint32_t words[9];
    words[0] = type;
    memcpy(words + 1, pts, sizeof(pts));
    memcpy(ptr, words, BL_D3D12_FLATTEN_RECORD_SIZE);
    ptr += BL_D3D12_FLATTEN_RECORD_SIZE;
    count++;
  }
};

static bool convert_point(const BLPoint& in, float (&out)[2]) noexcept {
  out[0] = float(in.x);
  out[1] = float(in.y);
  return Math::is_finite(out[0]) && Math::is_finite(out[1]);
}

static inline bool same_point(const float (&a)[2], const float (&b)[2]) noexcept {
  return a[0] == b[0] && a[1] == b[1];
}

static inline void copy_point(float (&dst)[2], const float (&src)[2]) noexcept {
  dst[0] = src[0];
  dst[1] = src[1];
}

//! Walks the path and emits records, returns `BL_SUCCESS` or the error to report.
static BLResult build_records(RecordWriter& w, const BLPathView& path) noexcept {
  const uint8_t* cmd = path.command_data;
  const BLPoint* vtx = path.vertex_data;
  const size_t n = path.size;

  float cur[2] = {};
  float start[2] = {};
  bool has_cur = false;
  // True once the subpath has at least one segment, so that it needs a closing line.
  bool open = false;

  auto emit_line = [&](const float (&to)[2]) noexcept {
    if (!same_point(cur, to)) {
      float pts[4][2] = {{cur[0], cur[1]}, {to[0], to[1]}, {}, {}};
      w.emit(BL_D3D12_FLATTEN_RECORD_LINE, pts);
      open = true;
    }
    copy_point(cur, to);
  };

  // Fills close open subpaths implicitly.
  auto close_subpath = [&]() noexcept {
    if (has_cur && open)
      emit_line(start);
    open = false;
  };

  for (size_t i = 0; i < n; i++) {
    float p[3][2];

    switch (cmd[i]) {
      case BL_PATH_CMD_MOVE:
        close_subpath();
        if (!convert_point(vtx[i], p[0]))
          return bl_make_error(BL_ERROR_INVALID_GEOMETRY);
        copy_point(cur, p[0]);
        copy_point(start, p[0]);
        has_cur = true;
        break;

      case BL_PATH_CMD_ON:
        if (!has_cur || !convert_point(vtx[i], p[0]))
          return bl_make_error(BL_ERROR_INVALID_GEOMETRY);
        emit_line(p[0]);
        break;

      case BL_PATH_CMD_QUAD: {
        if (!has_cur || i + 1 >= n || cmd[i + 1] != BL_PATH_CMD_ON)
          return bl_make_error(BL_ERROR_INVALID_GEOMETRY);
        if (!convert_point(vtx[i], p[0]) || !convert_point(vtx[i + 1], p[1]))
          return bl_make_error(BL_ERROR_INVALID_GEOMETRY);

        float pts[4][2] = {{cur[0], cur[1]}, {p[0][0], p[0][1]}, {p[1][0], p[1][1]}, {}};
        w.emit(BL_D3D12_FLATTEN_RECORD_QUAD, pts);
        copy_point(cur, p[1]);
        open = true;
        i += 1;
        break;
      }

      case BL_PATH_CMD_CUBIC: {
        if (!has_cur || i + 2 >= n || cmd[i + 1] != BL_PATH_CMD_CUBIC || cmd[i + 2] != BL_PATH_CMD_ON)
          return bl_make_error(BL_ERROR_INVALID_GEOMETRY);
        if (!convert_point(vtx[i], p[0]) || !convert_point(vtx[i + 1], p[1]) || !convert_point(vtx[i + 2], p[2]))
          return bl_make_error(BL_ERROR_INVALID_GEOMETRY);

        float pts[4][2] = {{cur[0], cur[1]}, {p[0][0], p[0][1]}, {p[1][0], p[1][1]}, {p[2][0], p[2][1]}};
        w.emit(BL_D3D12_FLATTEN_RECORD_CUBIC, pts);
        copy_point(cur, p[2]);
        open = true;
        i += 2;
        break;
      }

      case BL_PATH_CMD_CLOSE:
        close_subpath();
        // The current point returns to the start of the subpath.
        copy_point(cur, start);
        break;

      case BL_PATH_CMD_CONIC:
        return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

      default:
        return bl_make_error(BL_ERROR_INVALID_GEOMETRY);
    }
  }

  close_subpath();
  return BL_SUCCESS;
}

static D3D12_RESOURCE_BARRIER uav_barrier(ID3D12Resource* resource) noexcept {
  D3D12_RESOURCE_BARRIER barrier {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  barrier.UAV.pResource = resource;
  return barrier;
}

} // {bl::D3D12Engine}

// bl::D3D12Engine - Flatten - Pipeline
// ====================================

BLResult bl_d3d12_flatten_pipeline_init(BLD3D12FlattenPipeline* self, BLD3D12Device* device) noexcept {
  using namespace bl::D3D12Engine;

  self->reset();

  if (!device || !device->device)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ID3D12Device* d3d = device->device.Get();

  D3D12_ROOT_PARAMETER params[4] {};
  params[kRootConstants].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[kRootConstants].Constants.Num32BitValues = kRootConstantCount;
  params[kRootRecords].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
  params[kRootRecords].Descriptor.ShaderRegister = 0;
  params[kRootSegments].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  params[kRootSegments].Descriptor.ShaderRegister = 0;
  params[kRootCounter].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  params[kRootCounter].Descriptor.ShaderRegister = 1;

  D3D12_ROOT_SIGNATURE_DESC desc {};
  desc.NumParameters = 4;
  desc.pParameters = params;

  ComPtr<ID3DBlob> blob, error;
  if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &error)))
    return bl_make_error(BL_ERROR_INVALID_STATE);
  if (FAILED(d3d->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&self->root_signature)))) {
    self->reset();
    return bl_make_error(BL_ERROR_INVALID_STATE);
  }

  D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc {};
  pso_desc.pRootSignature = self->root_signature.Get();

  pso_desc.CS.pShaderBytecode = g_flatten_cs;
  pso_desc.CS.BytecodeLength = sizeof(g_flatten_cs);
  HRESULT hr = d3d->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&self->flatten));

  if (SUCCEEDED(hr)) {
    pso_desc.CS.pShaderBytecode = g_flatten_clear_cs;
    pso_desc.CS.BytecodeLength = sizeof(g_flatten_clear_cs);
    hr = d3d->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&self->clear));
  }

  if (FAILED(hr)) {
    self->reset();
    return bl_make_error(hr == E_OUTOFMEMORY ? BL_ERROR_OUT_OF_MEMORY : BL_ERROR_INVALID_STATE);
  }
  return BL_SUCCESS;
}

// bl::D3D12Engine - Flatten - Record
// ==================================

BLResult bl_d3d12_flatten_upload_records(
  BLD3D12TransientMemory* mem,
  const BLPathView* path,
  BLD3D12TransientBlock* records_out,
  uint32_t* count_out) noexcept {

  using namespace bl::D3D12Engine;

  *records_out = BLD3D12TransientBlock{};
  *count_out = 0;

  if (!path->size)
    return BL_SUCCESS;
  if (!path->command_data || !path->vertex_data)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // Every command produces at most one record, plus the implicit close of the last subpath.
  const uint64_t max_records = uint64_t(path->size) + 1u;
  BLD3D12TransientBlock records;
  BL_PROPAGATE(bl_d3d12_transient_alloc_upload(mem, &records, max_records * BL_D3D12_FLATTEN_RECORD_SIZE, 4u));

  RecordWriter writer { static_cast<uint8_t*>(records.cpu_ptr), 0 };
  BL_PROPAGATE(build_records(writer, *path));

  *records_out = records;
  *count_out = writer.count;
  return BL_SUCCESS;
}

BLResult bl_d3d12_flatten_path(
  const BLD3D12FlattenPipeline* pipeline,
  BLD3D12TransientMemory* mem,
  ID3D12GraphicsCommandList* list,
  const BLPathView* path,
  float tolerance,
  uint32_t max_segments,
  BLD3D12FlattenOutput* output) noexcept {

  using namespace bl::D3D12Engine;

  if (!pipeline || !pipeline->flatten || !mem || !list || !path || !output)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  memset(output, 0, sizeof(*output));

  if (!(tolerance > 0.0f) || !bl::Math::is_finite(tolerance) || !max_segments)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  if (!path->size)
    return BL_SUCCESS;
  if (!path->command_data || !path->vertex_data)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLD3D12TransientBlock records;
  uint32_t record_count = 0;
  BL_PROPAGATE(bl_d3d12_flatten_upload_records(mem, path, &records, &record_count));

  if (!record_count)
    return BL_SUCCESS;

  BLD3D12TransientBlock counter, segments;
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &counter, sizeof(uint32_t), 0));
  BL_PROPAGATE(bl_d3d12_transient_alloc_scratch(mem, &segments, uint64_t(max_segments) * BL_D3D12_FLATTEN_SEGMENT_SIZE, 0));

  output->segments = segments;
  output->counter = counter;
  output->capacity = max_segments;
  output->record_count = record_count;

  uint32_t tolerance_bits;
  memcpy(&tolerance_bits, &tolerance, sizeof(tolerance_bits));
  const uint32_t constants[kRootConstantCount] = { record_count, max_segments, tolerance_bits, 0u };

  ID3D12Resource* scratch = mem->scratch.resource.Get();
  const D3D12_RESOURCE_BARRIER barrier = uav_barrier(scratch);

  list->SetComputeRootSignature(pipeline->root_signature.Get());
  list->SetComputeRoot32BitConstants(kRootConstants, kRootConstantCount, constants, 0);
  list->SetComputeRootShaderResourceView(kRootRecords, records.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootSegments, segments.gpu_address);
  list->SetComputeRootUnorderedAccessView(kRootCounter, counter.gpu_address);

  list->SetPipelineState(pipeline->clear.Get());
  list->Dispatch(1, 1, 1);
  list->ResourceBarrier(1, &barrier);

  list->SetPipelineState(pipeline->flatten.Get());
  const uint32_t total_groups = (record_count + BL_D3D12_FLATTEN_GROUP_SIZE - 1u) / BL_D3D12_FLATTEN_GROUP_SIZE;
  for (uint32_t group = 0; group < total_groups; group += kMaxGroupsPerDispatch) {
    const uint32_t groups = total_groups - group < kMaxGroupsPerDispatch ? total_groups - group : kMaxGroupsPerDispatch;
    list->SetComputeRoot32BitConstant(kRootConstants, group * BL_D3D12_FLATTEN_GROUP_SIZE, kRootConstantBaseIndex);
    list->Dispatch(groups, 1, 1);
  }

  list->ResourceBarrier(1, &barrier);
  return BL_SUCCESS;
}

#endif // BL_BUILD_OPT_GPU_D3D12
