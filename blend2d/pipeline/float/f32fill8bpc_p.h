// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32FILL8BPC_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32FILL8BPC_P_H_INCLUDED

#include <blend2d/pipeline/pipedefs_p.h>
#include <blend2d/pipeline/float/f32compop_p.h>
#include <blend2d/pipeline/float/f32fetch_p.h>
#include <blend2d/pipeline/float/f32fill_p.h>
#include <blend2d/pipeline/float/f32pixel_p.h>
#include <blend2d/pipeline/float/f32simd_p.h>
#include <blend2d/support/memops_p.h>

//! \cond INTERNAL
//! \addtogroup blend2d_pipeline_float
//! \{

namespace bl::Pipeline::Float {
namespace {

// These pipelines draw floating point images into 8-bit targets. Pixels of the target are converted to floating point,
// composited by the same operators as floating point targets use, and then rounded back to 8 bits. Alpha and masks have
// the same representation as in other 8-bit pipelines - integers in [0, 255] range.
//
// Speed matters less here than size, so everything is shared by all operators except for `composite_pixels()`.

//! Composites `n` pixels of `src` over `dst`, each having its own mask.
typedef void (BL_CDECL* CompositePixelsFunc)(F32Pixel* dst, const F32Pixel* src, const float* masks, size_t n) noexcept;

template<typename CompOp>
static void BL_CDECL composite_pixels(F32Pixel* dst, const F32Pixel* src, const float* masks, size_t n) noexcept {
  size_t i = 0;
#if defined(BL_TARGET_OPT_AVX2)
  for (; i + 2u <= n; i += 2)
    store_f32x8(dst + i, CompOp::op(load_f32x8(dst + i), load_f32x8(src + i), load_2x_mask(masks + i)));
#endif
  for (; i < n; i++)
    store_f32x4(dst + i, CompOp::op(load_f32x4(dst + i), load_f32x4(src + i), splat<F32x4>(masks[i])));
}

//! Converts pixels to an 8-bit format - the semantics match \ref BLImage::convert(), which means that components are
//! clamped to [0, 1], NaN becomes zero, and color is clamped to alpha if the format has alpha.
template<FormatExt kFormat>
struct TargetPixel {
  static constexpr size_t kBPP = SourcePixel<kFormat>::kBPP;

  //! Converts components to [0, 256) range, which only has to be truncated.
  template<typename V>
  static BL_INLINE V quantize(const V& pixels) noexcept {
    // NOTE: The order of operands matters as `max()` returns the first one if the second one is NaN.
    V v = min(max(splat<V>(0.0f), pixels), splat<V>(1.0f)) * splat<V>(255.0f) + splat<V>(0.5f);

    // 8-bit pipelines overflow if a premultiplied component is greater than alpha.
    if constexpr (kFormat == FormatExt::kPRGB32)
      return min(v, splat_alpha(v));
    else if constexpr (kFormat == FormatExt::kXRGB32)
      return combine_color_alpha(v, splat<V>(255.0f));
    else
      return v;
  }

  static BL_INLINE void store(uint8_t* p, const F32Pixel* pixel) noexcept {
    uint32_t v = pack_argb32(quantize(load_f32x4(pixel)));
    if constexpr (kFormat == FormatExt::kA8)
      *p = uint8_t(v >> 24);
    else
      MemOps::writeU32u(p, v);
  }

  //! Stores `n` pixels, except those that have a zero mask - the target must not change where nothing is drawn.
  static BL_INLINE void store_span(uint8_t* p, const F32Pixel* pixels, const float* masks, size_t n) noexcept {
    size_t i = 0;
#if defined(BL_TARGET_OPT_AVX2)
    if constexpr (kFormat != FormatExt::kA8) {
      for (; i + 2u <= n; i += 2) {
        if (BL_LIKELY(masks[i] != 0.0f && masks[i + 1] != 0.0f)) {
          store_2x_argb32(p + i * kBPP, quantize(load_f32x8(pixels + i)));
        }
        else {
          if (masks[i] != 0.0f)
            store(p + i * kBPP, pixels + i);
          if (masks[i + 1] != 0.0f)
            store(p + (i + 1u) * kBPP, pixels + i + 1u);
        }
      }
    }
#endif
    for (; i < n; i++)
      if (masks[i] != 0.0f)
        store(p + i * kBPP, pixels + i);
  }
};

//! Fetches and composites horizontal spans of 8-bit targets, at most \ref kMaxSpanSize pixels at a time.
struct SpanCompositor8bpc {
  const ContextData* ctx_data;
  const void* fetch_data;
  CompositePixelsFunc composite_func;

  //! Converts alpha passed to a pipeline to [0, 1] range.
  static BL_INLINE float alpha_of(const PipeValue32& alpha) noexcept { return float(alpha.i) / 255.0f; }
  //! Converts a constant mask to [0, 1] range.
  static BL_INLINE float mask_of(uint32_t value) noexcept { return float(int32_t(value)) / 255.0f; }

  //! Composites `n` pixels, which share the same mask `m`.
  BL_INLINE void composite_cspan(uint8_t* dst_line, size_t x, uint32_t y, size_t n, float m) const noexcept {
    float masks[kMaxSpanSize];
    for (size_t i = 0, mask_count = bl_min(n, kMaxSpanSize); i < mask_count; i++)
      masks[i] = m;

    while (n) {
      size_t count = bl_min(n, kMaxSpanSize);
      composite_vspan(dst_line, x, y, count, masks);

      x += count;
      n -= count;
    }
  }

  //! Composites `n` pixels, each having its own mask - `n` cannot be greater than \ref kMaxSpanSize.
  BL_NOINLINE void composite_vspan(uint8_t* dst_line, size_t x, uint32_t y, size_t n, const float* masks) const noexcept {
    switch (FormatExt(ctx_data->dst.format)) {
      case FormatExt::kPRGB32: composite_vspan_t<FormatExt::kPRGB32>(dst_line, x, y, n, masks); break;
      case FormatExt::kXRGB32: composite_vspan_t<FormatExt::kXRGB32>(dst_line, x, y, n, masks); break;
      case FormatExt::kA8    : composite_vspan_t<FormatExt::kA8>(dst_line, x, y, n, masks); break;
      default                : break;
    }
  }

  template<FormatExt kFormat>
  BL_INLINE void composite_vspan_t(uint8_t* dst_line, size_t x, uint32_t y, size_t n, const float* masks) const noexcept {
    F32Pixel src[kMaxSpanSize];
    F32Pixel dst[kMaxSpanSize];
    uint8_t* p = dst_line + x * TargetPixel<kFormat>::kBPP;

    ctx_data->fetch_func(ctx_data, fetch_data, src, int(x), int(y), n);
    SourcePixel<kFormat>::load_span(dst, p, n);
    composite_func(dst, src, masks, n);
    TargetPixel<kFormat>::store_span(p, dst, masks, n);
  }
};

template<typename Filler>
static BL_NOINLINE void fill_8bpc(ContextData* ctx_data, const void* fill_data, const void* fetch_data, CompositePixelsFunc composite_func) noexcept {
  Filler::fill(ctx_data, fill_data, SpanCompositor8bpc{ctx_data, fetch_data, composite_func});
}

//! Fill function of 8-bit targets.
template<typename Filler, typename CompOp>
static void BL_CDECL fill_func_8bpc(ContextData* ctx_data, const void* fill_data, const void* fetch_data) noexcept {
  fill_8bpc<Filler>(ctx_data, fill_data, fetch_data, composite_pixels<CompOp>);
}

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32FILL8BPC_P_H_INCLUDED
