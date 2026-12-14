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
//! The draws are merged into groups (Task 6.9b): the timestamps are written per group of draws, and the three pass
//! times mean: flatten = group clear + flatten, bin = bin counts and backdrop deltas, the scans and the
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

  //! Groups of merged draws recorded (Task 6.9b).
  uint64_t merged_groups;

  //! Glyph cache (Task 6.10): glyphs found in it, glyphs decoded into it, times it was cleared because it was full,
  //! and text draws that bypassed it (see d3d12glyphcache_p.h).
  uint64_t glyph_hits;
  uint64_t glyph_misses;
  uint64_t glyph_cache_clears;
  uint64_t glyph_uncached_runs;

  //! Image cache (Task 6.11): image draws whose pixels were found in it, image draws that uploaded their pixels
  //! (only images small enough to be cached are counted), images copied into it, and times it was cleared because it
  //! was full (see d3d12imagecache_p.h).
  uint64_t image_hits;
  uint64_t image_misses;
  uint64_t image_inserts;
  uint64_t image_cache_clears;
  //! Image cache in verify mode: hash hits whose pixels differed from the stored copy (counted as misses).
  uint64_t image_verify_failures;

  //! GPU time of the batches (start to end, summed) in milliseconds.
  double gpu_batch_ms;
  //! GPU time of the passes, summed over all draws, in milliseconds.
  double gpu_flatten_ms;
  double gpu_bin_ms;
  double gpu_raster_ms;

  //! The bin time split into its steps (Task 6.16, they add up to `gpu_bin_ms`): bin counts and backdrop deltas of
  //! every segment; the scans (count blocks, backdrop rows, block sums); the bin fill.
  double gpu_bin_count_ms;
  double gpu_bin_scan_ms;
  double gpu_bin_fill_ms;

  //! Sizes of the groups' passes, summed over groups (Task 6.16): the draws' tile boxes (what the clear and the count
  //! scans cover), the tiles of the union boxes (the fine pass's thread groups), and the segment threads of the count
  //! and fill steps (they cover the reserved capacity, the used count is only known on the GPU).
  uint64_t draw_tiles;
  uint64_t fine_tiles;
  uint64_t segment_threads;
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

//! Sets the maximum number of draws of a group of merged draws (Task 6.9b-3, for the tests): 1 records every draw with
//! its own group, the reference a scene with full groups is compared against; 0 restores the default
//! (`BL_D3D12_MERGE_MAX_DRAWS`), larger values are clamped to it. Waits for the GPU. Fails with
//! `BL_ERROR_INVALID_STATE` while a rendering context uses the surface.
BL_API BLResult BL_CDECL bl_d3d12_surface_set_group_draw_limit(BLD3D12SurfaceCore* surface, uint32_t limit) BL_NOEXCEPT_C;

//! Limits the records and entries the surface's glyph cache uses (Task 6.10, for the tests) and clears it: 0 restores
//! the full cache. A glyph can be cached when it has at most 1/8 of `record_limit` records, so 1 makes every text
//! draw bypass the cache (the uncached reference); small limits make the cache clear itself when full. Waits for the
//! GPU. Fails with `BL_ERROR_INVALID_STATE` while a rendering context uses the surface.
BL_API BLResult BL_CDECL bl_d3d12_surface_set_glyph_cache_limit(BLD3D12SurfaceCore* surface, uint32_t record_limit, uint32_t entry_limit) BL_NOEXCEPT_C;

//! Limits the bytes and entries the surface's image cache uses (Task 6.11, for the tests) and clears it: 0 restores the
//! full cache. An image can be cached when it has at most 1/8 of `byte_limit` bytes, so 1 makes every image draw
//! upload its pixels (the uncached reference); small limits make the cache fill up and clear itself. Waits for the GPU.
//! Fails with `BL_ERROR_INVALID_STATE` while a rendering context uses the surface.
BL_API BLResult BL_CDECL bl_d3d12_surface_set_image_cache_limit(BLD3D12SurfaceCore* surface, uint64_t byte_limit, uint32_t entry_limit) BL_NOEXCEPT_C;

//! How the image cache matches a hash hit (Task 6.11, for the tests and the benchmark): 1 = verify, the pixels are
//! compared with a copy kept in system memory (the default); 0 = the 128-bit hash alone is the equality test (the
//! measured alternative, see docs/design-proposal-image-cache.md section 8). Tracked images
//! (`bl_d3d12_surface_track_image()`) are matched by version in both. Clears the cache. Waits for the GPU. Fails with
//! `BL_ERROR_INVALID_STATE` while a rendering context uses the surface, `BL_ERROR_INVALID_VALUE` for other values.
BL_API BLResult BL_CDECL bl_d3d12_surface_set_image_cache_match(BLD3D12SurfaceCore* surface, uint32_t match) BL_NOEXCEPT_C;

BL_END_C_DECLS

//! \}
//! \endcond

#endif // BLEND2D_D3D12_D3D12PROFILE_P_H_INCLUDED
