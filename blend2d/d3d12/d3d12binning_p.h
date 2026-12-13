// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12BINNING_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12BINNING_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

// Binning: the segments of a draw are sorted into the 16x16 pixel tiles they touch (the `segment_pass` and `bin_fill`
// steps of merged.hlsl, the walk is in bincommon.hlsl). Tiles are closed: a segment exactly on a tile border is listed
// in the tiles on both sides.

//! Edge length of a tile in pixels.
static constexpr uint32_t BL_D3D12_BINNING_TILE_SIZE = 16u;

//! A box of the target's tiles, `[x0, x1) x [y0, y1)` in tile units (Task 6.9a). The binning and raster steps of a
//! draw only cover the tiles of its box: per-tile memory and work are sized to it instead of the whole target.
//!
//! A box is valid for a draw when it contains every tile in which the draw can change a pixel (the path's bounds
//! within the clip). Segments above, below and right of the box are dropped; parts left of it are binned into its first
//! column, exactly as a whole-target grid treats parts left of the target, so the winding inside the box is the same.
struct BLD3D12TileBox {
  uint32_t x0;
  uint32_t y0;
  uint32_t x1;
  uint32_t y1;
};

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12BINNING_P_H_INCLUDED
