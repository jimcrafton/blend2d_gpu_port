// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12BINNING_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12BINNING_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/d3d12/d3d12device_p.h>
#include <blend2d/d3d12/d3d12flatten_p.h>
#include <blend2d/d3d12/d3d12transient_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! Edge length of a tile in pixels.
static constexpr uint32_t BL_D3D12_BINNING_TILE_SIZE = 16u;

//! Number of threads (segments) per thread group of `bin_count` and `bin_fill`.
static constexpr uint32_t BL_D3D12_BINNING_GROUP_SIZE = 64u;

//! Root signature and pipelines of the binning pass.
struct BLD3D12BinningPipeline {
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> clear;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> count;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> scan;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> fill;

  void reset() noexcept {
    fill.Reset();
    scan.Reset();
    count.Reset();
    clear.Reset();
    root_signature.Reset();
  }
};

//! A box of the target's tiles, `[x0, x1) x [y0, y1)` in tile units (Task 6.9a). The binning and raster passes of a
//! draw only cover the tiles of its box: per-tile memory and dispatches are sized to it instead of the whole target.
//!
//! A box is valid for a draw when it contains every tile in which the draw can change a pixel (the path's bounds
//! within the clip). Segments above, below and right of the box are dropped; parts left of it are binned into its first
//! column, exactly as the whole-target grid treats parts left of the target, so the winding inside the box is the same.
struct BLD3D12TileBox {
  uint32_t x0;
  uint32_t y0;
  uint32_t x1;
  uint32_t y1;
};

//! Output of the binning pass, located in the transient scratch buffer.
//!
//! Tile `t = (ty - tile_y0) * tiles_x + (tx - tile_x0)` owns the `uint32_t` entries `entries[offsets[t] .. offsets[t] + counts[t])`, each is an
//! index into the segments of the flatten pass. The order inside a tile is arbitrary.
struct BLD3D12BinningOutput {
  //! `tiles_x * tiles_y` `uint32_t` values.
  BLD3D12TransientBlock tile_counts;
  //! `tiles_x * tiles_y` `uint32_t` values.
  BLD3D12TransientBlock tile_offsets;
  //! `entry_capacity` `uint32_t` values.
  BLD3D12TransientBlock entries;
  //! One `uint32_t`: number of entries the pass tried to emit, exceeds `entry_capacity` on overflow.
  BLD3D12TransientBlock total;
  //! First tile column and row of the binned box (in target tiles), see `BLD3D12TileBox`.
  uint32_t tile_x0;
  uint32_t tile_y0;
  //! Size of the binned box in tiles.
  uint32_t tiles_x;
  uint32_t tiles_y;
  //! Number of entries that fit into `entries`.
  uint32_t entry_capacity;
};

//! Creates the root signature and the pipelines, the device must outlive `self`.
BL_HIDDEN BLResult bl_d3d12_binning_pipeline_init(BLD3D12BinningPipeline* self, BLD3D12Device* device) noexcept;

//! Records the binning pass of the segments produced by `bl_d3d12_flatten_path()` into the open command list `list`.
//!
//! The number of segments is only known on the GPU (the flatten counter), so the dispatch covers `flat->capacity`
//! segments and threads past the actual count exit immediately. Choose the flatten capacity accordingly.
//!
//! `width` and `height` are the size of the target in pixels. Segments are clipped to the tile grid covering it: parts
//! above, below and right of it are dropped, parts left of it are binned into tile column 0 (their winding still
//! matters). Segment coordinates are in pixels.
//!
//! `box` (optional) limits the grid to a box of the target's tiles, see `BLD3D12TileBox`; null means all of them. An
//! empty box, or one that is not inside the target's tile grid, is `BL_ERROR_INVALID_VALUE`.
//!
//! The caller submits `list` and calls `bl_d3d12_transient_end_frame()`. After execution `output->total` holds the
//! number of entries needed, the caller must treat a value above `output->entry_capacity` as `BL_ERROR_OUT_OF_MEMORY`.
//! A flatten overflow (counter above capacity) is handled by the caller as well, only the stored segments are binned.
//!
//! Returns `BL_SUCCESS` without recording anything when `flat->record_count` is zero (`output` is zeroed).
BL_HIDDEN BLResult bl_d3d12_bin_segments(
  const BLD3D12BinningPipeline* pipeline,
  BLD3D12TransientMemory* mem,
  ID3D12GraphicsCommandList* list,
  const BLD3D12FlattenOutput* flat,
  uint32_t width,
  uint32_t height,
  uint32_t entry_capacity,
  BLD3D12BinningOutput* output,
  const BLD3D12TileBox* box = nullptr) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12BINNING_P_H_INCLUDED
