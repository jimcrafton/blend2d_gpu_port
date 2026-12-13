// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12PROFILE_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12PROFILE_P_H_INCLUDED

// Debug interface of the experimental Direct3D 12 backend (Task 6.9): GPU timestamps around the passes of every draw
// plus counters of what a surface submitted. It is not part of the public API and not installed (`_p.h`); it is used by
// `blend2d-testing/bench/bl_bench_d3d12.cpp`. This header only depends on the public headers so that a program linked
// against the shared library can include it. The functions exist only when Blend2D is built with
// `BL_BUILD_OPT_GPU_D3D12`.

#include <blend2d/core/context.h>

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! What a surface did since profiling was enabled (or the last reset), see `bl_d3d12_surface_get_profile()`.
//!
//! The GPU times come from timestamp queries written before the flatten pass of a draw, after it, after the binning
//! pass and after the raster pass, plus one at the start and one at the end of every batch. A timestamp is written
//! once the commands before it are done, so the per-pass times are the time between those points (including the UAV
//! barrier that ends each pass and any idle time of the GPU in between). `gpu_batch_ms` is the time from the start to
//! the end of every batch summed over the batches; what it has beyond the three passes is spent on texture uploads,
//! the counter copies of the overflow check and gaps between draws.
//!
//! With merged draws (Task 6.9b, the default) the timestamps are written per group of draws instead of per draw, and
//! the three pass times mean: flatten = group clear + flatten, bin = bin counts and backdrop deltas, the scans and the
//! bin fill, raster = the fine pass. The segment and entry figures are then summed over groups (a group's reservation
//! is the sum of its draws' reservations).
struct BLD3D12SurfaceProfile {
  //! Batches submitted (command lists executed).
  uint64_t batches;
  //! Batches submitted because the transient memory ran out while recording a draw.
  uint64_t out_of_memory_submits;
  //! Draws recorded (those that produced at least one segment record).
  uint64_t draws;
  //! Texture uploads recorded (`bl_d3d12_surface_upload_rect()`).
  uint64_t uploads;
  //! Bytes taken from the upload ring (path data, constants, image and gradient pixels, uploads), padding included.
  uint64_t upload_bytes;
  //! Bytes taken from the scratch ring (segments, bins, counters), padding included.
  uint64_t scratch_bytes;
  //! Segment records reserved by the draws and written by the flatten pass (sum over draws).
  uint64_t segments_reserved;
  uint64_t segments_used;
  //! Bin entries reserved by the draws and written by the binning pass (sum over draws).
  uint64_t entries_reserved;
  uint64_t entries_used;

  //! Groups of merged draws recorded (Task 6.9b) and draws recorded with the per-draw passes (merging disabled, or a
  //! draw too large for a group).
  uint64_t merged_groups;
  uint64_t per_draw_draws;

  //! GPU time of the batches (start to end, summed) in milliseconds.
  double gpu_batch_ms;
  //! GPU time of the passes, summed over all draws, in milliseconds.
  double gpu_flatten_ms;
  double gpu_bin_ms;
  double gpu_raster_ms;
};

BL_BEGIN_C_DECLS

//! Enables (or disables) profiling of `surface` and resets the collected data. Waits for the GPU. Fails with
//! `BL_ERROR_INVALID_STATE` while a rendering context uses the surface, `BL_ERROR_NOT_IMPLEMENTED` when the device
//! has no timestamp support on its queue.
BL_API BLResult BL_CDECL bl_d3d12_surface_set_profiling(BLD3D12SurfaceCore* surface, bool enabled) BL_NOEXCEPT_C;

//! Waits for the GPU and returns the data collected since profiling was enabled or the last call with `reset` set.
//! Fails with `BL_ERROR_INVALID_STATE` while a rendering context uses the surface or when profiling is disabled.
//! Failures of earlier draws stay pending for the next `flush()`, they are not reported here.
BL_API BLResult BL_CDECL bl_d3d12_surface_get_profile(BLD3D12SurfaceCore* surface, BLD3D12SurfaceProfile* out, bool reset) BL_NOEXCEPT_C;

//! Selects how the draws of a batch are recorded (Task 6.9b): `true` (the default) merges them into shared passes,
//! `false` records every draw with its own flatten, binning and raster passes (the reference path the merged one is
//! compared against). Waits for the GPU. Fails with `BL_ERROR_INVALID_STATE` while a rendering context uses the surface.
BL_API BLResult BL_CDECL bl_d3d12_surface_set_merge_draws(BLD3D12SurfaceCore* surface, bool enabled) BL_NOEXCEPT_C;

BL_END_C_DECLS

//! \}
//! \endcond

#endif // BLEND2D_D3D12_D3D12PROFILE_P_H_INCLUDED
