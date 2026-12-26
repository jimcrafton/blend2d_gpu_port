// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED

#include <blend2d/pipeline/pipedefs_p.h>
#include <blend2d/pipeline/float/f32pixel_p.h>
#include <blend2d/support/memops_p.h>

//! \cond INTERNAL
//! \addtogroup blend2d_pipeline_float
//! \{

namespace bl::Pipeline::Float {
namespace {

// NOTE: A fetched pixel must only depend on its [x, y] position and never on the span it's a part of. This guarantees
// that the output is the same regardless of how the rendering engine splits the work into bands and spans.

static void BL_CDECL fetch_solid(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data, x, y);

  const float* src = static_cast<const FetchData::Solid*>(fetch_data)->prgb128f;
  F32Pixel pixel{src[0], src[1], src[2], src[3]};
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  for (size_t i = 0; i < n; i++)
    out[i] = pixel;
}

//! Reads a source pixel and converts it to \ref F32Pixel - the semantics match \ref BLImage::convert().
template<FormatExt kFormat>
struct SourcePixel {
  static constexpr size_t kBPP = kFormat == FormatExt::kPRGB128F ? 16 : kFormat == FormatExt::kA8 ? 1 : 4;

  static BL_INLINE float cvt_u8(uint32_t v) noexcept { return float(int32_t(v)) / 255.0f; }

  static BL_INLINE F32Pixel load(const uint8_t* p) noexcept {
    if constexpr (kFormat == FormatExt::kPRGB128F) {
      return load_pixel(p);
    }
    else if constexpr (kFormat == FormatExt::kA8) {
      float a = cvt_u8(*p);
      return F32Pixel{a, a, a, a};
    }
    else {
      uint32_t v = MemOps::readU32u(p);
      float a = kFormat == FormatExt::kXRGB32 ? 1.0f : cvt_u8(v >> 24);
      return F32Pixel{cvt_u8((v >> 16) & 0xFFu), cvt_u8((v >> 8) & 0xFFu), cvt_u8(v & 0xFFu), a};
    }
  }

  static BL_INLINE void load_span(F32Pixel* out, const uint8_t* p, size_t n) noexcept {
    if constexpr (kFormat == FormatExt::kPRGB128F) {
      memcpy(out, p, n * sizeof(F32Pixel));
    }
    else {
      for (size_t i = 0; i < n; i++, p += kBPP)
        out[i] = load(p);
    }
  }
};

//! Converts positions of a single axis to pixel indexes by applying an extend mode.
struct PatternAxis {
  int64_t size;
  //! Size of a repeated tile (doubled if reflected), zero if the extend mode is PAD.
  int64_t period;

  BL_INLINE PatternAxis(int size, uint32_t extend_mode) noexcept
    : size(size),
      period(extend_mode == BL_EXTEND_MODE_PAD ? 0 : extend_mode == BL_EXTEND_MODE_REPEAT ? int64_t(size) : int64_t(size) * 2) {}

  //! Moves `v` close to the image so it can be converted to an integer.
  BL_INLINE double normalize(double v) const noexcept {
    if (!period) {
      // All pixels outside of the image are the same, so the distance is not important (this also handles NaNs).
      return v > -1.0 ? bl_min(v, double(size)) : -1.0;
    }

    double p = double(period);
    if (v >= 0.0 && v < p)
      return v;

    v -= double(floor_to_int64(v / p)) * p;
    return v >= 0.0 && v < p ? v : 0.0;
  }

  //! Returns an index of a pixel at `i`, which must be a normalized position or the position that follows it.
  BL_INLINE intptr_t index(int64_t i) const noexcept {
    if (!period)
      return intptr_t(bl_clamp<int64_t>(i, 0, size - 1));

    if (i >= period)
      i -= period;
    return intptr_t(i < size ? i : period - 1 - i);
  }

  //! Returns an index of a pixel at `i`, which can be arbitrary.
  BL_INLINE intptr_t index_any(int64_t i) const noexcept {
    if (period) {
      i %= period;
      if (i < 0)
        i += period;
    }
    return index(i);
  }

  static BL_INLINE int64_t floor_to_int64(double v) noexcept {
    int64_t i = int64_t(v);
    return i - int64_t(double(i) > v);
  }
};

//! Fetches pixels of an image that is not scaled and that covers all pixels being fetched.
template<FormatExt kFormat>
static void BL_CDECL fetch_pattern_blit(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data);

  using Source = SourcePixel<kFormat>;
  const FetchData::Pattern* d = static_cast<const FetchData::Pattern*>(fetch_data);

  const uint8_t* src = d->src.pixel_data + intptr_t(y - d->simple.ty) * d->src.stride + intptr_t(x - d->simple.tx) * intptr_t(Source::kBPP);
  Source::load_span(static_cast<F32Pixel*>(dst), src, n);
}

//! Fetches pixels of a pattern that is not scaled and only translated by whole pixels.
template<FormatExt kFormat>
static void BL_CDECL fetch_pattern_aligned(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data);

  using Source = SourcePixel<kFormat>;
  const FetchData::Pattern* d = static_cast<const FetchData::Pattern*>(fetch_data);
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  PatternAxis axis_x(d->src.size.w, d->f32.extend_x);
  PatternAxis axis_y(d->src.size.h, d->f32.extend_y);

  const uint8_t* line = d->src.pixel_data + axis_y.index_any(int64_t(d->f32.ty) + y) * d->src.stride;
  int64_t px = int64_t(d->f32.tx) + x;

  if (px >= 0 && px + int64_t(n) <= axis_x.size) {
    Source::load_span(out, line + intptr_t(px) * intptr_t(Source::kBPP), n);
    return;
  }

  for (size_t i = 0; i < n; i++)
    out[i] = Source::load(line + axis_x.index_any(px + int64_t(i)) * intptr_t(Source::kBPP));
}

//! Fetches pixels of a transformed pattern without interpolation.
template<FormatExt kFormat>
static void BL_CDECL fetch_pattern_nearest(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data);

  using Source = SourcePixel<kFormat>;
  const FetchData::Pattern* d = static_cast<const FetchData::Pattern*>(fetch_data);
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  PatternAxis axis_x(d->src.size.w, d->f32.extend_x);
  PatternAxis axis_y(d->src.size.h, d->f32.extend_y);

  double tx = double(y) * d->f32.yx + d->f32.tx;
  double ty = double(y) * d->f32.yy + d->f32.ty;

  for (size_t i = 0; i < n; i++) {
    double fx = double(x + int(i));
    int64_t ix = PatternAxis::floor_to_int64(axis_x.normalize(fx * d->f32.xx + tx));
    int64_t iy = PatternAxis::floor_to_int64(axis_y.normalize(fx * d->f32.xy + ty));

    out[i] = Source::load(d->src.pixel_data + axis_y.index(iy) * d->src.stride + axis_x.index(ix) * intptr_t(Source::kBPP));
  }
}

//! Interpolates in double precision, which means that interpolating pixels that are the same doesn't change them.
//!
//! \note Zero weight must be handled explicitly as the pixel that is not used doesn't have to be finite.
static BL_INLINE double lerp_f64(double a, double b, double t) noexcept {
  return t == 0.0 ? a : a * (1.0 - t) + b * t;
}

//! Fetches pixels of a transformed pattern with bilinear interpolation.
template<FormatExt kFormat>
static void BL_CDECL fetch_pattern_bilinear(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data);

  using Source = SourcePixel<kFormat>;
  const FetchData::Pattern* d = static_cast<const FetchData::Pattern*>(fetch_data);
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  PatternAxis axis_x(d->src.size.w, d->f32.extend_x);
  PatternAxis axis_y(d->src.size.h, d->f32.extend_y);

  double tx = double(y) * d->f32.yx + d->f32.tx;
  double ty = double(y) * d->f32.yy + d->f32.ty;

  for (size_t i = 0; i < n; i++) {
    double fx = double(x + int(i));
    double px = axis_x.normalize(fx * d->f32.xx + tx);
    double py = axis_y.normalize(fx * d->f32.xy + ty);

    int64_t ix = PatternAxis::floor_to_int64(px);
    int64_t iy = PatternAxis::floor_to_int64(py);

    double wx = px - double(ix);
    double wy = py - double(iy);

    const uint8_t* line0 = d->src.pixel_data + axis_y.index(iy) * d->src.stride;
    const uint8_t* line1 = d->src.pixel_data + axis_y.index(iy + 1) * d->src.stride;

    intptr_t x0 = axis_x.index(ix) * intptr_t(Source::kBPP);
    intptr_t x1 = axis_x.index(ix + 1) * intptr_t(Source::kBPP);

    F32Pixel a = Source::load(line0 + x0);
    F32Pixel b = Source::load(line0 + x1);
    F32Pixel c = Source::load(line1 + x0);
    F32Pixel e = Source::load(line1 + x1);

    out[i].r = float(lerp_f64(lerp_f64(a.r, b.r, wx), lerp_f64(c.r, e.r, wx), wy));
    out[i].g = float(lerp_f64(lerp_f64(a.g, b.g, wx), lerp_f64(c.g, e.g, wx), wy));
    out[i].b = float(lerp_f64(lerp_f64(a.b, b.b, wx), lerp_f64(c.b, e.b, wx), wy));
    out[i].a = float(lerp_f64(lerp_f64(a.a, b.a, wx), lerp_f64(c.a, e.a, wx), wy));
  }
}

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED
