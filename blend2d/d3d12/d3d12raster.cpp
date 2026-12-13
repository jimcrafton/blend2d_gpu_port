// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/core/gradient.h>
#include <blend2d/d3d12/d3d12imagecache_p.h>
#include <blend2d/d3d12/d3d12raster_p.h>

#include <string.h>

namespace bl::D3D12Engine {

// bl::D3D12Engine - Raster - Style Record Layout
// ==============================================

// The style record read by `load_source()` in merged.hlsl (the `SourceDesc` of rastercommon.hlsl): 8 uints, 6 matrix
// floats and 2 of padding (image), then 4 + 8 uints and 16 floats (gradients), 176 bytes in a 256 byte block.
static constexpr uint32_t kSourceBlockSize = BL_D3D12_RASTER_SOURCE_BLOCK_SIZE;
static constexpr uint32_t kSourceKindSolid = 0u;
static constexpr uint32_t kSourceKindImage = 1u;
static constexpr uint32_t kSourceKindLinear = 2u;
static constexpr uint32_t kSourceKindRadial = 3u;
static constexpr uint32_t kSourceKindConic = 4u;

// Dword index of the image base: byte offset of the pixels / gradient table in the upload ring.
static constexpr uint32_t kSourceImageBase = 6u;

// Dword indexes of the gradient part.
static constexpr uint32_t kSourceMaxi = 16u;
static constexpr uint32_t kSourcePt = 20u;
static constexpr uint32_t kSourceGradientFloats = 28u;

// Dword index of the mask record (Task 6.15), after the 176 bytes of the source.
static constexpr uint32_t kSourceMask = BL_D3D12_RASTER_MASK_RECORD_OFFSET / 4u;
static_assert(BL_D3D12_RASTER_MASK_RECORD_OFFSET >= 176u && BL_D3D12_RASTER_MASK_RECORD_OFFSET + 20u <= kSourceBlockSize, "The mask record must follow the source");

static bool image_format_supported(uint32_t format) noexcept {
  return format == BL_FORMAT_PRGB32 || format == BL_FORMAT_XRGB32 || format == BL_FORMAT_A8;
}

//! Puts the pixels of `image` where the fine pass reads them: the image cache when they are there, otherwise packed
//! rows in the upload ring (`block`, padded to whole dwords: the shader reads A8 bytes with dword loads), which may
//! be inserted into the cache. Returns the byte offset of the first pixel and whether it is in the cache.
static BLResult place_pixels(BLD3D12TransientMemory* mem, BLD3D12ImageCache* cache, const BLD3D12ImageSource* image, BLD3D12TransientBlock* block, uint32_t* offset, bool* in_cache) noexcept {
  BLD3D12ImageKey key {};
  uint32_t cache_offset = 0;
  *in_cache = cache && bl_d3d12_image_cache_lookup(cache, image, &key, &cache_offset);
  if (*in_cache) {
    *offset = cache_offset;
    return BL_SUCCESS;
  }

  const size_t row_bytes = size_t(image->width) * bl_d3d12_bytes_per_pixel(image->format);
  const uint64_t image_size = (uint64_t(row_bytes) * image->height + 3u) & ~uint64_t(3u);
  BL_PROPAGATE(bl_d3d12_transient_alloc_upload(mem, block, image_size, 256u));

  const uint8_t* src_row = static_cast<const uint8_t*>(image->pixels);
  uint8_t* dst_row = static_cast<uint8_t*>(block->cpu_ptr);
  for (uint32_t y = 0; y < image->height; y++) {
    memcpy(dst_row, src_row, row_bytes);
    src_row += image->stride;
    dst_row += row_bytes;
  }

  if (cache)
    bl_d3d12_image_cache_insert(cache, image, &key, block->offset);
  *offset = uint32_t(block->offset);
  return BL_SUCCESS;
}

} // {bl::D3D12Engine}

// bl::D3D12Engine - Raster - Style Record
// =======================================

BLResult bl_d3d12_raster_upload_source(
  BLD3D12TransientMemory* mem,
  BLD3D12ImageCache* cache,
  const BLD3D12RasterParams* params,
  BLD3D12TransientBlock* source_block_out,
  BLD3D12TransientBlock* image_block_out) noexcept {

  using namespace bl::D3D12Engine;

  *source_block_out = BLD3D12TransientBlock{};
  *image_block_out = BLD3D12TransientBlock{};

  const BLD3D12ImageSource* image = params->image;
  if (image) {
    if (!image->pixels || !image->width || !image->height)
      return bl_make_error(BL_ERROR_INVALID_VALUE);
    if (!image_format_supported(image->format) || image->extend > BL_EXTEND_MODE_COMPLEX_MAX_VALUE || image->filter > 1u)
      return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);
  }

  const BLD3D12ImageSource* mask = params->mask;
  if (mask) {
    if (!mask->pixels || !mask->width || !mask->height || mask->width > 0xFFFFu || mask->height > 0xFFFFu)
      return bl_make_error(BL_ERROR_INVALID_VALUE);
    if (mask->format != BL_FORMAT_A8)
      return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);
  }

  const BLD3D12GradientSource* gradient = params->gradient;
  if (gradient) {
    if (image || !gradient->lut || !gradient->lut_size || gradient->type > BL_GRADIENT_TYPE_MAX_VALUE ||
        gradient->extend > BL_EXTEND_MODE_SIMPLE_MAX_VALUE || gradient->dither > 1u)
      return bl_make_error(BL_ERROR_INVALID_VALUE);
  }

  BLD3D12TransientBlock source_block;
  BL_PROPAGATE(bl_d3d12_transient_alloc_upload(mem, &source_block, kSourceBlockSize, 256u));

  BLD3D12TransientBlock image_block {};
  bool image_in_cache = false;
  uint32_t image_offset = 0;
  if (image) {
    // Pixels drawn before are read from the image cache in video memory (Task 6.11); the others are uploaded and, when
    // they repeat, copied into the cache for the next draws.
    BL_PROPAGATE(place_pixels(mem, cache, image, &image_block, &image_offset, &image_in_cache));
  }
  else if (gradient) {
    // The gradient table is read like the pixels of an image.
    const uint64_t lut_bytes = uint64_t(gradient->lut_size) * (gradient->dither ? 8u : 4u);
    BL_PROPAGATE(bl_d3d12_transient_alloc_upload(mem, &image_block, lut_bytes, 256u));
    memcpy(image_block.cpu_ptr, gradient->lut, size_t(lut_bytes));
    image_offset = uint32_t(image_block.offset);
  }

  // The mask of a `fill_mask()` draw (Task 6.15) is placed like image pixels. Its upload block isn't returned: like
  // the image's, it belongs to the batch's memory.
  BLD3D12TransientBlock mask_block {};
  bool mask_in_cache = false;
  uint32_t mask_offset = 0;
  if (mask)
    BL_PROPAGATE(place_pixels(mem, cache, mask, &mask_block, &mask_offset, &mask_in_cache));

  {
    uint32_t* u = static_cast<uint32_t*>(source_block.cpu_ptr);
    float* f = reinterpret_cast<float*>(u + 8);
    memset(u, 0, kSourceBlockSize);
    if (gradient) {
      static constexpr uint32_t kind_of_type[] = { kSourceKindLinear, kSourceKindRadial, kSourceKindConic };
      u[0] = kind_of_type[gradient->type];
      u[1] = gradient->lut_size;
      u[4] = gradient->extend;
      u[5] = gradient->dither;
      u[kSourceMaxi + 0] = gradient->maxi;
      u[kSourceMaxi + 1] = gradient->rori;
      u[kSourcePt + 0] = uint32_t(gradient->pt);
      u[kSourcePt + 1] = uint32_t(gradient->pt >> 32);
      u[kSourcePt + 2] = uint32_t(gradient->dt);
      u[kSourcePt + 3] = uint32_t(gradient->dt >> 32);
      u[kSourcePt + 4] = uint32_t(gradient->dy);
      u[kSourcePt + 5] = uint32_t(gradient->dy >> 32);
      memcpy(u + kSourceGradientFloats, gradient->g, sizeof(gradient->g));
    }
    else if (image) {
      u[0] = kSourceKindImage;
      u[1] = image->width;
      u[2] = image->height;
      // Bit 0: XRGB32, bit 1: the pixels are in the image cache (`g_image_cache`), not in the upload ring, bit 2: A8
      // (one byte per texel, read as premultiplied white, Task 6.15).
      u[3] = (image->format == BL_FORMAT_XRGB32 ? 1u : 0u) | (image_in_cache ? 2u : 0u) | (image->format == BL_FORMAT_A8 ? 4u : 0u);
      u[4] = image->extend;
      u[5] = image->filter;
      for (uint32_t i = 0; i < 6; i++)
        f[i] = image->m[i];
    }
    else {
      u[0] = kSourceKindSolid;
    }
    u[kSourceImageBase] = image_offset;

    if (mask) {
      u[kSourceMask + 0] = mask_offset;
      u[kSourceMask + 1] = mask->width | (mask->height << 16);
      u[kSourceMask + 2] = uint32_t(params->mask_x);
      u[kSourceMask + 3] = uint32_t(params->mask_y);
      u[kSourceMask + 4] = mask_in_cache ? 2u : 0u;
    }
  }

  *source_block_out = source_block;
  *image_block_out = image_block;
  return BL_SUCCESS;
}

#endif // BL_BUILD_OPT_GPU_D3D12
