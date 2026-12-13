// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12RASTER_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12RASTER_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/format.h>
#include <blend2d/core/geometry.h>
#include <blend2d/d3d12/d3d12composition_p.h>
#include <blend2d/d3d12/d3d12transient_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

// Raster: what a fill composites into the target (fill rule, operator, alpha, clip and the source: solid color, image
// or gradient). The coverage and the composition run in the `fine` step of merged.hlsl (rastercommon.hlsl).

//! Image source of a fill (blit or pattern style), sampled per pixel by the fine pass.
//!
//! The pixels are copied into the upload ring when the draw is added, so `pixels` only has to stay valid during the
//! call. The image is always sampled with `m` (device pixel center -> image pixel coordinates, relative to the first
//! pixel of `pixels`).
struct BLD3D12ImageSource {
  //! First pixel of the area to sample (premultiplied `0xAARRGGBB`, `0xFFRRGGBB` for XRGB32, one byte for A8).
  const void* pixels;
  //! Distance between two rows in bytes.
  size_t stride;
  uint32_t width;
  uint32_t height;
  //! `BL_FORMAT_PRGB32`, `BL_FORMAT_XRGB32` or `BL_FORMAT_A8` (Task 6.15: a texel `a` reads as premultiplied white
  //! `a * 0x01010101`, like the CPU), other formats are `BL_ERROR_NOT_IMPLEMENTED`.
  uint32_t format;
  //! Any `BLExtendMode` up to `BL_EXTEND_MODE_COMPLEX_MAX_VALUE`, otherwise `BL_ERROR_NOT_IMPLEMENTED`.
  uint32_t extend;
  //! 0 = nearest, 1 = bilinear (`BLPatternQuality`), other filters are `BL_ERROR_NOT_IMPLEMENTED`.
  uint32_t filter;
  //! Inverse transform as BLMatrix2D order: m00, m01, m10, m11, m20, m21.
  float m[6];
  //! The `BLImageImpl` the pixels belong to (nullptr when unknown): finds tracked images in the image cache.
  const void* identity;
};

//! Gradient source of a fill, evaluated per pixel by the fine pass with the CPU context's gradient table.
//!
//! The parameters are the ones the CPU pipeline computes in `init_gradient()` (`pipedefs.cpp`), so the shader can use
//! the same arithmetic. The table is copied into the upload ring when the draw is added, so `lut` only has to stay
//! valid during the call.
struct BLD3D12GradientSource {
  //! `BL_GRADIENT_TYPE_LINEAR`, `BL_GRADIENT_TYPE_RADIAL` or `BL_GRADIENT_TYPE_CONIC`.
  uint32_t type;
  //! `lut_size` entries, PRGB32 (`dither` false) or PRGB64 (`dither` true).
  const void* lut;
  uint32_t lut_size;
  //! Selects the PRGB64 table and ordered dithering (`BL_GRADIENT_QUALITY_DITHER`).
  uint32_t dither;
  //! All stops are opaque (the CPU then treats the gradient as an FRGB32 source when it resolves the operator).
  uint32_t opaque;
  //! `BL_EXTEND_MODE_PAD`, `REPEAT` or `REFLECT` (linear and radial, conic always repeats).
  uint32_t extend;
  //! Index clamp and reflection masks of the CPU fetchers.
  uint32_t maxi, rori;
  //! Linear: 32.32 fixed point table position of the pixel (0, 0) and its steps in x and y.
  uint64_t pt, dt, dy;
  //! Radial and conic parameters, see `fetch_gradient()` in rastercommon.hlsl.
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
  //! Fractional edges of the clip box (Task 6.14), in 1/256 px, one byte each: `x0 | y0 << 8 | x1 << 16 | y1 << 24`.
  //! The real box is `[clip_x0 + x0/256, clip_x1 - x1/256) x [clip_y0 + y0/256, clip_y1 - y1/256)`; the pixels on its
  //! edges get the coverage of the part of the shape inside it. Zero (the default) is a pixel aligned box. The
  //! fraction of an edge beyond the target (clamped) is ignored.
  uint32_t clip_frac = 0;
  //! Image source, null for the solid `color`.
  const BLD3D12ImageSource* image = nullptr;
  //! Gradient source, null for the solid `color`. At most one of `image` and `gradient` is set.
  const BLD3D12GradientSource* gradient = nullptr;
  //! A8 mask of a `fill_mask()` draw (Task 6.15), null for none: the coverage of target pixel (x, y) is multiplied by
  //! the mask byte at (x - mask_x, y - mask_y), pixels outside the mask get none. Only `pixels`, `stride`, `width`,
  //! `height`, `format` (must be `BL_FORMAT_A8`) and `identity` are used.
  const BLD3D12ImageSource* mask = nullptr;
  //! Target pixel of the mask's first byte.
  int32_t mask_x = 0, mask_y = 0;
};

//! Size of the style record `bl_d3d12_raster_upload_source()` writes (`load_source()` of merged.hlsl reads it).
static constexpr uint32_t BL_D3D12_RASTER_SOURCE_BLOCK_SIZE = 256u;

//! Offset of the mask record within the style record (Task 6.15): mask base, `width | height << 16`, mask_x, mask_y,
//! flags (bit 1: the bytes are in the image cache). See `load_mask()` in merged.hlsl.
static constexpr uint32_t BL_D3D12_RASTER_MASK_RECORD_OFFSET = 192u;

//! Bytes per pixel of an image source format (A8: 1, the 32-bit formats: 4).
static BL_INLINE uint32_t bl_d3d12_bytes_per_pixel(uint32_t format) noexcept {
  return format == BL_FORMAT_A8 ? 1u : 4u;
}

struct BLD3D12ImageCache;

//! Validates the source of `params` (solid color, `image` or `gradient`) and writes it into the upload ring of `mem`:
//! the style record (`BL_D3D12_RASTER_SOURCE_BLOCK_SIZE` bytes, see `load_source()` in merged.hlsl; dword 6 holds the
//! byte offset of the pixels in the upload ring) to `source_block`, and the image pixels or the gradient table to
//! `image_block` (zero size for a solid color).
//!
//! With a `cache` (Task 6.11), image pixels found there are not uploaded: `image_block` stays empty, the record's
//! flags have bit 1 set and dword 6 is the byte offset in the cache buffer. Pixels uploaded may be inserted.
//!
//! A `mask` (Task 6.15) is uploaded (or found in the cache) the same way; its record is written at
//! `BL_D3D12_RASTER_MASK_RECORD_OFFSET` of the style record.
//!
//! Returns `BL_ERROR_NOT_IMPLEMENTED` for image formats, extend modes or filters the shader does not implement and
//! `BL_ERROR_INVALID_VALUE` for an incomplete source.
BL_HIDDEN BLResult bl_d3d12_raster_upload_source(
  BLD3D12TransientMemory* mem,
  BLD3D12ImageCache* cache,
  const BLD3D12RasterParams* params,
  BLD3D12TransientBlock* source_block,
  BLD3D12TransientBlock* image_block) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12RASTER_P_H_INCLUDED
