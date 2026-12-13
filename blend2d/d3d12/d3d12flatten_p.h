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

// Curve records: the host converts a path into one record per line, quad or cubic (every open subpath closed
// implicitly, as a fill requires); the `flatten` step of merged.hlsl subdivides them on the GPU (flattencommon.hlsl).

//! Curve record types consumed by the flatten step.
enum BLD3D12FlattenRecordType : uint32_t {
  BL_D3D12_FLATTEN_RECORD_LINE = 0,
  BL_D3D12_FLATTEN_RECORD_QUAD = 1,
  BL_D3D12_FLATTEN_RECORD_CUBIC = 2
};

//! Size of a curve record (type + four float2 points) in bytes.
static constexpr uint32_t BL_D3D12_FLATTEN_RECORD_SIZE = 36u;

//! Size of an output segment (two float2 points) in bytes.
static constexpr uint32_t BL_D3D12_FLATTEN_SEGMENT_SIZE = 16u;

//! Maximum number of segments a single curve is subdivided to (the error bound is not guaranteed beyond it).
static constexpr uint32_t BL_D3D12_FLATTEN_MAX_SUBDIVISIONS = 256u;

//! What the GPU will make of a path's records, computed while they are written (Task 6.9c: one walk over the path
//! instead of a separate one for the bounds). Both come from the float points of the records, which the GPU uses.
struct BLD3D12FlattenBounds {
  //! Upper bound of the segments the flatten step emits: one per line, and per curve Wang's count (the same formula as
  //! `segment_count()` in flattencommon.hlsl, evaluated in double) plus one for the float rounding of the shader.
  uint64_t segments;
  //! Sum of `|dx| + |dy|` over the lines and the edges of the curves' control polygons. Bezier curves are variation
  //! diminishing, so the segments of a curve never move further than its control polygon: the sum bounds the
  //! `|dx| + |dy|` sum of all segments (which bounds their bin entries, see `bin_entry_capacity()` in
  //! d3d12context.cpp).
  double variation;
};

//! Converts `path` into curve records written to the upload ring of `mem` (no subdivision happens on the CPU).
//! `records` receives the block, `count` the number of records (zero for an empty path, then nothing is allocated),
//! `bounds` the bounds of the GPU work for `tolerance` (the flatten tolerance the records are drawn with).
//! Returns `BL_ERROR_INVALID_GEOMETRY` for malformed or non-finite path data. A conic (`[CONIC, WEIGHT, ON]`) becomes
//! the quad record of its points with the weight ignored, like the CPU's edge builder (Task 6.13).
BL_HIDDEN BLResult bl_d3d12_flatten_upload_records(
  BLD3D12TransientMemory* mem,
  const BLPathView* path,
  float tolerance,
  BLD3D12TransientBlock* records,
  uint32_t* count,
  BLD3D12FlattenBounds* bounds) noexcept;

//! Like `bl_d3d12_flatten_upload_records()`, but writes the records to host memory `dst` (room for `capacity` records;
//! `BL_ERROR_OUT_OF_MEMORY` when the path might need more, `path->size + 1` records are required) for the glyph
//! cache (Task 6.10), which copies them into the upload ring later with a translation added.
//!
//! `margin` is added to every second difference before the segment bound of a curve is computed, so that the bound
//! also holds for the records once translated: the translated float points differ from the cached ones by rounding,
//! which changes a second difference by at most `margin` (see d3d12glyphcache_p.h). The variation needs no margin,
//! its rounding is covered by the bin entry bound's slack.
BL_HIDDEN BLResult bl_d3d12_flatten_build_records(
  const BLPathView* path,
  float tolerance,
  double margin,
  void* dst,
  uint32_t capacity,
  uint32_t* count,
  BLD3D12FlattenBounds* bounds) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12FLATTEN_P_H_INCLUDED
