// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12RASTER_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12RASTER_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/geometry.h>
#include <blend2d/d3d12/d3d12binning_p.h>
#include <blend2d/d3d12/d3d12composition_p.h>
#include <blend2d/d3d12/d3d12device_p.h>
#include <blend2d/d3d12/d3d12flatten_p.h>
#include <blend2d/d3d12/d3d12readback_p.h>
#include <blend2d/d3d12/d3d12transient_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! Number of threads (segments) per thread group of `raster_delta`.
static constexpr uint32_t BL_D3D12_RASTER_DELTA_GROUP_SIZE = 64u;

//! Root signature and pipelines of the raster pass (fine rasterizer fused with composition).
struct BLD3D12RasterPipeline {
  Microsoft::WRL::ComPtr<ID3D12RootSignature> root_signature;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> clear;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> delta;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> scan;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> raster;

  void reset() noexcept {
    raster.Reset();
    scan.Reset();
    delta.Reset();
    clear.Reset();
    root_signature.Reset();
  }
};

//! Image source of a fill (blit or pattern style), sampled per pixel by the raster shader.
//!
//! The pixels are copied into the upload ring when the pass is recorded, so `pixels` only has to stay valid during the
//! call. The image is always sampled with `m` (device pixel center -> image pixel coordinates, relative to the first
//! pixel of `pixels`).
struct BLD3D12ImageSource {
  //! First pixel of the area to sample (premultiplied `0xAARRGGBB`, or `0xFFRRGGBB` for XRGB32).
  const void* pixels;
  //! Distance between two rows in bytes.
  size_t stride;
  uint32_t width;
  uint32_t height;
  //! `BL_FORMAT_PRGB32` or `BL_FORMAT_XRGB32`, other formats are `BL_ERROR_NOT_IMPLEMENTED`.
  uint32_t format;
  //! Any `BLExtendMode` up to `BL_EXTEND_MODE_COMPLEX_MAX_VALUE`, otherwise `BL_ERROR_NOT_IMPLEMENTED`.
  uint32_t extend;
  //! 0 = nearest, 1 = bilinear (`BLPatternQuality`), other filters are `BL_ERROR_NOT_IMPLEMENTED`.
  uint32_t filter;
  //! Inverse transform as BLMatrix2D order: m00, m01, m10, m11, m20, m21.
  float m[6];
};

//! Gradient source of a fill, evaluated per pixel by the raster shader with the CPU context's gradient table.
//!
//! The parameters are the ones the CPU pipeline computes in `init_gradient()` (`pipedefs.cpp`), so the shader can use
//! the same arithmetic. The table is copied into the upload ring when the pass is recorded, so `lut` only has to stay
//! valid during the call.
struct BLD3D12GradientSource {
  //! `BL_GRADIENT_TYPE_LINEAR`, `BL_GRADIENT_TYPE_RADIAL` or `BL_GRADIENT_TYPE_CONIC`.
  uint32_t type;
  //! `lut_size` entries, PRGB32 (`dither` false) or PRGB64 (`dither` true).
  const void* lut;
  uint32_t lut_size;
  //! Selects the PRGB64 table and ordered dithering (`BL_GRADIENT_QUALITY_DITHER`).
  uint32_t dither;
  //! `BL_EXTEND_MODE_PAD`, `REPEAT` or `REFLECT` (linear and radial, conic always repeats).
  uint32_t extend;
  //! Index clamp and reflection masks of the CPU fetchers.
  uint32_t maxi, rori;
  //! Linear: 32.32 fixed point table position of the pixel (0, 0) and its steps in x and y.
  uint64_t pt, dt, dy;
  //! Radial and conic parameters, see `fetch_gradient()` in raster.hlsl.
  float g[16];
};

//! Parameters of one fill.
struct BLD3D12RasterParams {
  //! `BL_FILL_RULE_NON_ZERO` or `BL_FILL_RULE_EVEN_ODD`.
  uint32_t fill_rule;
  //! `BLCompOp`, see `bl_d3d12_comp_op_supported()`.
  uint32_t comp_op;
  //! Solid source color, premultiplied `0xAARRGGBB`.
  uint32_t color;
  //! Global * style alpha, 0..255, multiplied into the coverage mask (not into `color`). Default is opaque.
  uint32_t alpha = 255u;
  //! Clip box in target pixels, `[clip_x0, clip_x1) x [clip_y0, clip_y1)`: pixels outside it are not touched. All
  //! zero (the default) means the whole target. Edges beyond the target are clamped; an empty box draws nothing.
  uint32_t clip_x0 = 0, clip_y0 = 0, clip_x1 = 0, clip_y1 = 0;
  //! Image source, null for the solid `color`.
  const BLD3D12ImageSource* image = nullptr;
  //! Gradient source, null for the solid `color`. At most one of `image` and `gradient` is set.
  const BLD3D12GradientSource* gradient = nullptr;
};

//! Creates the root signature and the pipelines, the device must outlive `self`.
BL_HIDDEN BLResult bl_d3d12_raster_pipeline_init(BLD3D12RasterPipeline* self, BLD3D12Device* device) noexcept;

//! Records the raster pass into the open command list `list`, after `bl_d3d12_flatten_path()` and
//! `bl_d3d12_bin_segments()` produced `flat` and `bins` for a target of the same size as `target`. The pass covers the
//! tile box of `bins` (all tiles unless the binning got a `BLD3D12TileBox`), which must lie inside `target`.
//!
//! The pass computes the per tile winding backdrop (one atomic per tile top edge crossing, then a prefix sum per tile
//! row), rasterizes every tile with exact area coverage, applies the fill rule and composites the solid color into the
//! render target. The backdrop is allocated from the scratch ring of `mem`. `target` must be in the UAV state, it is
//! left in it, and a UAV barrier on it is recorded at the end. The command list gets the descriptor heap of `target`
//! set.
//!
//! The caller submits `list` and calls `bl_d3d12_transient_end_frame()`. Overflow of the flatten or the binning pass
//! (see their documentation) must be checked by the caller after execution, the raster pass draws what was stored.
//!
//! Returns `BL_SUCCESS` without recording anything when `flat->record_count` is zero. Returns
//! `BL_ERROR_NOT_IMPLEMENTED` for composition operators the shader does not implement and `BL_ERROR_INVALID_VALUE`
//! for a fill rule that is not NON_ZERO / EVEN_ODD or when `bins` does not describe `target`.
BL_HIDDEN BLResult bl_d3d12_raster_tiles(
  const BLD3D12RasterPipeline* pipeline,
  BLD3D12TransientMemory* mem,
  ID3D12GraphicsCommandList* list,
  const BLD3D12FlattenOutput* flat,
  const BLD3D12BinningOutput* bins,
  BLD3D12RenderTarget* target,
  const BLD3D12RasterParams* params) noexcept;

//! Size of the style record `bl_d3d12_raster_upload_source()` writes (the `Source` cbuffer of raster.hlsl, padded).
static constexpr uint32_t BL_D3D12_RASTER_SOURCE_BLOCK_SIZE = 256u;

//! Validates the source of `params` (solid color, `image` or `gradient`) and writes it into the upload ring of `mem`:
//! the style record (`BL_D3D12_RASTER_SOURCE_BLOCK_SIZE` bytes, the layout of the `Source` cbuffer of raster.hlsl; dword
//! 6 holds the byte offset of the pixels in the upload ring) to `source_block`, and the image pixels or the gradient
//! table to `image_block` (zero size for a solid color). Used by `bl_d3d12_raster_tiles()` and by merged draws.
//!
//! Returns `BL_ERROR_NOT_IMPLEMENTED` for image formats, extend modes or filters the shader does not implement and
//! `BL_ERROR_INVALID_VALUE` for an incomplete source.
BL_HIDDEN BLResult bl_d3d12_raster_upload_source(
  BLD3D12TransientMemory* mem,
  const BLD3D12RasterParams* params,
  BLD3D12TransientBlock* source_block,
  BLD3D12TransientBlock* image_block) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12RASTER_P_H_INCLUDED
