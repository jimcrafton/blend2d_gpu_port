// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12flatten_p.h>
#include <blend2d/support/math_p.h>

#include <string.h>

namespace bl::D3D12Engine {

// bl::D3D12Engine - Flatten - Record Writer
// =========================================

//! Segments the flatten step splits a curve into, plus one: the same Wang's formula as `segment_count()` in
//! flattencommon.hlsl (`n = ceil(sqrt(k * M / tolerance))`, k = 1/4 for quads and 3/4 for cubics, M = the largest
//! second difference of the control polygon), evaluated in double. The shader evaluates it in float, the extra segment
//! covers the rounding difference at a boundary (also the one of `k_over_tolerance`, computed once per path). Never
//! more than the shader's limit (+1).
static uint64_t curve_segment_bound(double k_over_tolerance, double m) noexcept {
  const double n = Math::ceil(Math::sqrt(k_over_tolerance * m));
  if (!(n < double(BL_D3D12_FLATTEN_MAX_SUBDIVISIONS)))
    return BL_D3D12_FLATTEN_MAX_SUBDIVISIONS + 1u;
  return uint64_t(n < 1.0 ? 1.0 : n) + 1u;
}

//! Length of the second difference `a - 2b + c`, from the float points the shader gets.
static double second_difference(const float (&a)[2], const float (&b)[2], const float (&c)[2]) noexcept {
  const double x = double(a[0]) - 2.0 * double(b[0]) + double(c[0]);
  const double y = double(a[1]) - 2.0 * double(b[1]) + double(c[1]);
  return Math::sqrt(x * x + y * y);
}

//! `|dx| + |dy|` of the edge from `a` to `b`.
static double edge_variation(const float (&a)[2], const float (&b)[2]) noexcept {
  return bl_abs(double(b[0]) - double(a[0])) + bl_abs(double(b[1]) - double(a[1]));
}

//! Records staged on the stack before they are copied to the upload ring (see `RecordWriter`).
static constexpr uint32_t kStagedRecords = 64;

//! A record as the CPU builds it (`BL_D3D12_FLATTEN_RECORD_SIZE` bytes: type and four points).
struct StagedRecord {
  uint32_t type;
  float pts[4][2];
};
static_assert(sizeof(StagedRecord) == BL_D3D12_FLATTEN_RECORD_SIZE, "a record is a type and four points");

//! Converts path data to curve records, written sequentially into (write-combined) upload memory, and sums the bounds
//! of what the GPU makes of them (see `BLD3D12FlattenBounds`).
//!
//! The records are staged on the stack and their bounds summed in a separate loop per `kStagedRecords` (Task 6.9c).
//! Summing them in `emit()`, between the writes to the ring, made the upload of text-labels 1.22 ms per frame instead
//! of 1.07 (and 1.00 with `k / tolerance` computed once). The bound of the curves costs what the separate walk over
//! the path before 6.9c did (~0.46 ms there); the variation sum, new in 6.9c, ~0.13 ms.
struct RecordWriter {
  uint8_t* ptr;
  double tolerance;
  //! Added to every second difference before the segment bound is computed (see
  //! `bl_d3d12_flatten_build_records()`), zero for records drawn where they are written.
  double margin = 0.0;
  uint32_t count = 0;
  uint32_t staged = 0;
  uint64_t segments = 0;
  double variation = 0.0;
  StagedRecord stage[kStagedRecords];

  void emit(uint32_t type, const float (&pts)[4][2]) noexcept {
    StagedRecord& r = stage[staged];
    r.type = type;
    memcpy(r.pts, pts, sizeof(pts));
    if (++staged == kStagedRecords)
      flush();
  }

  void flush() noexcept {
    const uint32_t n = staged;
    const double quad_k = 0.25 / tolerance;
    const double cubic_k = 0.75 / tolerance;
    uint64_t seg = 0;
    double var = 0.0;

    for (uint32_t i = 0; i < n; i++) {
      const StagedRecord& r = stage[i];
      if (r.type == BL_D3D12_FLATTEN_RECORD_LINE) {
        seg += 1u;
        var += edge_variation(r.pts[0], r.pts[1]);
      }
      else if (r.type == BL_D3D12_FLATTEN_RECORD_QUAD) {
        seg += curve_segment_bound(quad_k, second_difference(r.pts[0], r.pts[1], r.pts[2]) + margin);
        var += edge_variation(r.pts[0], r.pts[1]) + edge_variation(r.pts[1], r.pts[2]);
      }
      else {
        const double m = bl_max(second_difference(r.pts[0], r.pts[1], r.pts[2]), second_difference(r.pts[1], r.pts[2], r.pts[3]));
        seg += curve_segment_bound(cubic_k, m + margin);
        var += edge_variation(r.pts[0], r.pts[1]) + edge_variation(r.pts[1], r.pts[2]) + edge_variation(r.pts[2], r.pts[3]);
      }
    }

    const size_t size = size_t(n) * BL_D3D12_FLATTEN_RECORD_SIZE;
    memcpy(ptr, stage, size);
    ptr += size;
    count += n;
    staged = 0;
    segments += seg;
    variation += var;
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

      case BL_PATH_CMD_CONIC: {
        // [CONIC, WEIGHT, ON]. Drawn as the quad with the same points and the weight ignored, like the CPU's edge
        // builder (`EdgeBuilder::conic_to()` reads only the control and end points, Task 6.13). The weight is not
        // read: transforming the path (`bl_path_add_transformed_path`) has already turned it into NaN.
        if (!has_cur || i + 2 >= n || cmd[i + 1] != BL_PATH_CMD_WEIGHT || cmd[i + 2] != BL_PATH_CMD_ON)
          return bl_make_error(BL_ERROR_INVALID_GEOMETRY);
        if (!convert_point(vtx[i], p[0]) || !convert_point(vtx[i + 2], p[1]))
          return bl_make_error(BL_ERROR_INVALID_GEOMETRY);

        float pts[4][2] = {{cur[0], cur[1]}, {p[0][0], p[0][1]}, {p[1][0], p[1][1]}, {}};
        w.emit(BL_D3D12_FLATTEN_RECORD_QUAD, pts);
        copy_point(cur, p[1]);
        open = true;
        i += 2;
        break;
      }

      default:
        return bl_make_error(BL_ERROR_INVALID_GEOMETRY);
    }
  }

  close_subpath();
  return BL_SUCCESS;
}

} // {bl::D3D12Engine}

// bl::D3D12Engine - Flatten - Records
// ===================================

BLResult bl_d3d12_flatten_upload_records(
  BLD3D12TransientMemory* mem,
  const BLPathView* path,
  float tolerance,
  BLD3D12TransientBlock* records_out,
  uint32_t* count_out,
  BLD3D12FlattenBounds* bounds_out) noexcept {

  using namespace bl::D3D12Engine;

  *records_out = BLD3D12TransientBlock{};
  *count_out = 0;
  *bounds_out = BLD3D12FlattenBounds{};

  if (!path->size)
    return BL_SUCCESS;
  if (!path->command_data || !path->vertex_data)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // Every command produces at most one record, plus the implicit close of the last subpath.
  const uint64_t max_records = uint64_t(path->size) + 1u;
  BLD3D12TransientBlock records;
  BL_PROPAGATE(bl_d3d12_transient_alloc_upload(mem, &records, max_records * BL_D3D12_FLATTEN_RECORD_SIZE, 4u));

  RecordWriter writer { static_cast<uint8_t*>(records.cpu_ptr), double(tolerance) };
  BL_PROPAGATE(build_records(writer, *path));
  writer.flush();

  *records_out = records;
  *count_out = writer.count;
  bounds_out->segments = writer.segments;
  bounds_out->variation = writer.variation;
  return BL_SUCCESS;
}

BLResult bl_d3d12_flatten_build_records(
  const BLPathView* path,
  float tolerance,
  double margin,
  void* dst,
  uint32_t capacity,
  uint32_t* count_out,
  BLD3D12FlattenBounds* bounds_out) noexcept {

  using namespace bl::D3D12Engine;

  *count_out = 0;
  *bounds_out = BLD3D12FlattenBounds{};

  if (!path->size)
    return BL_SUCCESS;
  if (!path->command_data || !path->vertex_data)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (uint64_t(path->size) + 1u > capacity)
    return bl_make_error(BL_ERROR_OUT_OF_MEMORY);

  RecordWriter writer { static_cast<uint8_t*>(dst), double(tolerance), margin };
  BL_PROPAGATE(build_records(writer, *path));
  writer.flush();

  *count_out = writer.count;
  bounds_out->segments = writer.segments;
  bounds_out->variation = writer.variation;
  return BL_SUCCESS;
}

#endif // BL_BUILD_OPT_GPU_D3D12
