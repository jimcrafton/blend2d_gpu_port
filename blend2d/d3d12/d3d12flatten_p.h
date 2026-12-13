// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12FLATTEN_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12FLATTEN_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/path.h>
#include <blend2d/d3d12/d3d12device_p.h>
#include <blend2d/d3d12/d3d12transient_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! Curve record types consumed by `flatten.hlsl`.
enum BLD3D12FlattenRecordType : uint32_t {
  BL_D3D12_FLATTEN_RECORD_LINE = 0,
  BL_D3D12_FLATTEN_RECORD_QUAD = 1,
  BL_D3D12_FLATTEN_RECORD_CUBIC = 2
};

//! Size of a curve record (type + four float2 points) in bytes.
static constexpr uint32_t BL_D3D12_FLATTEN_RECORD_SIZE = 36u;

//! Size of an output segment (two float2 points) in bytes.
static constexpr uint32_t BL_D3D12_FLATTEN_SEGMENT_SIZE = 16u;

//! Number of threads (curves) per thread group of `flatten.hlsl`.
static constexpr uint32_t BL_D3D12_FLATTEN_GROUP_SIZE = 64u;

//! Maximum number of segments a single curve is subdivided to (the error bound is not guaranteed beyond it).
static constexpr uint32_t BL_D3D12_FLATTEN_MAX_SUBDIVISIONS = 256u;

//! Root signature and pipelines of the flatten pass.
struct BLD3D12FlattenPipeline {
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> flatten;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> clear;

  void reset() noexcept {
    clear.Reset();
    flatten.Reset();
    root_signature.Reset();
  }
};

//! Output of the flatten pass, located in the transient scratch buffer.
struct BLD3D12FlattenOutput {
  //! Segments (`float4`: a.xy, b.xy), `capacity` entries.
  BLD3D12TransientBlock segments;
  //! One `uint32_t`: number of segments the dispatch tried to emit, it exceeds `capacity` on overflow.
  BLD3D12TransientBlock counter;
  //! Number of segments that fit into `segments`.
  uint32_t capacity;
  //! Number of curve records that were uploaded (zero means nothing was recorded).
  uint32_t record_count;
};

//! Creates the root signature and the pipelines, the device must outlive `self`.
BL_HIDDEN BLResult bl_d3d12_flatten_pipeline_init(BLD3D12FlattenPipeline* self, BLD3D12Device* device) noexcept;

//! Converts `path` into curve records (see `bl_d3d12_flatten_path()`) written to the upload ring of `mem`.
//! `records` receives the block, `count` the number of records (zero for an empty path, then nothing is allocated).
//! Returns `BL_ERROR_INVALID_GEOMETRY` for malformed or non-finite path data and `BL_ERROR_NOT_IMPLEMENTED` for conics.
BL_HIDDEN BLResult bl_d3d12_flatten_upload_records(
  BLD3D12TransientMemory* mem,
  const BLPathView* path,
  BLD3D12TransientBlock* records,
  uint32_t* count) noexcept;

//! Records the flatten pass of `path` into the open command list `list`.
//!
//! The CPU only converts the path into curve records (one per line, quad or cubic, with every open subpath closed
//! implicitly as a fill requires), no subdivision happens on the CPU. Records are staged in the upload ring, the
//! segments and the counter are allocated from the scratch ring of `mem`. A UAV barrier on the scratch buffer is
//! recorded at the end, so later passes can read the output.
//!
//! The caller submits `list` and calls `bl_d3d12_transient_end_frame()`. After execution the counter holds the number
//! of produced segments, the caller must treat a counter above `output->capacity` as `BL_ERROR_OUT_OF_MEMORY`.
//! Segments are not stored in path order.
//!
//! Returns `BL_ERROR_INVALID_GEOMETRY` for malformed or non-finite path data and `BL_ERROR_NOT_IMPLEMENTED` for conic
//! segments. An empty path succeeds with `record_count == 0` and records nothing.
BL_HIDDEN BLResult bl_d3d12_flatten_path(
  const BLD3D12FlattenPipeline* pipeline,
  BLD3D12TransientMemory* mem,
  ID3D12GraphicsCommandList* list,
  const BLPathView* path,
  float tolerance,
  uint32_t max_segments,
  BLD3D12FlattenOutput* output) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12FLATTEN_P_H_INCLUDED
