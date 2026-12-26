// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED

#include <blend2d/core/gradient.h>
#include <blend2d/pipeline/pipedefs_p.h>
#include <blend2d/pipeline/float/f32pixel_p.h>
#include <blend2d/support/math_p.h>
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

//! Offsets that are this close to the next gradient stop use the next stop. This hides rounding errors, which could
//! otherwise make edges of hard stops noisy when the edge crosses centers of many pixels.
static constexpr double kGradientEpsilon = 1e-10;

//! Calculates colors of a gradient from its stops.
struct GradientInterpolator {
  const BLGradientStop* stops;
  size_t size;

  //! Range of offsets of the current segment, which is only a cache - it has no effect on the output.
  double start, end;
  double c0[4];
  double c1[4];

  BL_INLINE GradientInterpolator(const FetchData::Gradient* d) noexcept
    : stops(d->stops.data),
      size(d->stops.size),
      start(0.0),
      end(0.0) {}

  static BL_INLINE void unpack(double out[4], const BLRgba64& c) noexcept {
    out[0] = double(int(c.r())) / 65535.0;
    out[1] = double(int(c.g())) / 65535.0;
    out[2] = double(int(c.b())) / 65535.0;
    out[3] = double(int(c.a())) / 65535.0;
  }

  BL_NOINLINE void find_segment(double t) noexcept {
    // Find the first stop that has an offset greater than `t`. If more stops have the same offset the segment before
    // them ends with the first one and the segment after them starts with the last one.
    size_t i = 0;
    size_t n = size;
    while (n) {
      size_t half = n / 2u;
      if (stops[i + half].offset <= t) {
        i += half + 1u;
        n -= half + 1u;
      }
      else {
        n = half;
      }
    }

    // There is a single color before the first stop and after the last stop.
    start = i > 0u ? stops[i - 1u].offset : -Math::inf<double>();
    end = i < size ? stops[i].offset : Math::inf<double>();
    unpack(c0, stops[i > 0u ? i - 1u : i].rgba);
    unpack(c1, stops[i < size ? i : i - 1u].rgba);
  }

  //! Returns a color at `t`, which must be finite.
  BL_INLINE F32Pixel color_at(double t) noexcept {
    if (!(t >= start && t < end))
      find_segment(t);

    // Color components are premultiplied after they are interpolated. The weight is zero if one end is infinite.
    double w = (t - start) / (end - start);
    if (!(w > 0.0))
      w = 0.0;

    double a = c0[3] + (c1[3] - c0[3]) * w;
    return F32Pixel{
      float((c0[0] + (c1[0] - c0[0]) * w) * a),
      float((c0[1] + (c1[1] - c0[1]) * w) * a),
      float((c0[2] + (c1[2] - c0[2]) * w) * a),
      float(a)
    };
  }
};

//! Applies an extend mode to `t`, the result is always finite.
static BL_INLINE double extend_gradient_offset(double t, uint32_t extend_mode) noexcept {
  t += kGradientEpsilon;

  // All positions outside of [0, 1] have the same color (this also handles NaNs).
  if (extend_mode == BL_EXTEND_MODE_PAD)
    return t > -1.0 ? bl_min(t, 2.0) : -1.0;

  if (extend_mode == BL_EXTEND_MODE_REPEAT) {
    t -= Math::floor(t);
    return t >= 0.0 && t < 1.0 ? t : 0.0;
  }

  t -= Math::floor(t * 0.5) * 2.0;
  if (!(t >= 0.0 && t < 2.0))
    t = 0.0;
  return t <= 1.0 ? t : 2.0 - t;
}

static void BL_CDECL fetch_gradient_linear(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data);

  const FetchData::Gradient* d = static_cast<const FetchData::Gradient*>(fetch_data);
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  GradientInterpolator interpolator(d);
  double ty = double(y) * d->f32.yx + d->f32.tx;

  for (size_t i = 0; i < n; i++) {
    double t = double(x + int(i)) * d->f32.xx + ty;
    out[i] = interpolator.color_at(extend_gradient_offset(t, d->f32.extend_mode));
  }
}

//! Returns a position of a point `q`, see `init_gradient_f32()` that describes the equation.
//!
//! There are two circles that cross each point, the one that has a greater position is used unless it has a negative
//! radius. Points that are not crossed by any circle use an absolute value of the discriminant like 8-bit pipelines.
static BL_INLINE double radial_gradient_offset(const FetchData::Gradient::Float& d, double qx, double qy) noexcept {
  constexpr double kInfinity = Math::inf<double>();

  double b = d.fr * d.dr + qx * d.dx + qy * d.dy;
  double c = qx * qx + qy * qy - d.fr * d.fr;
  double t0, t1;

  if (d.a == 0.0) {
    // The circles touch each other (or they are the same), so one of the solutions is infinite.
    double t = b != 0.0 ? c / (2.0 * b) : c >= 0.0 ? kInfinity : -kInfinity;
    t0 = b < 0.0 ? t : -kInfinity;
    t1 = b < 0.0 ? kInfinity : t;
  }
  else {
    double discriminant = b * b + d.a * c;
    double s = Math::sqrt(bl_abs(discriminant));

    // Avoid subtracting numbers that could be nearly the same.
    bool is_real = discriminant >= 0.0;
    t0 = is_real && b < 0.0 ? c / (b - s) : -(b + s) / d.a;
    t1 = is_real && b > 0.0 ? c / (b + s) : (s - b) / d.a;

    if (d.a < 0.0)
      BLInternal::swap(t0, t1);
  }

  // Only possible if the focal circle is greater than the outer circle.
  if (d.dr < 0.0 && d.fr + t1 * d.dr < 0.0 && d.fr + t0 * d.dr >= 0.0)
    return t0;
  return t1;
}

static void BL_CDECL fetch_gradient_radial(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data);

  const FetchData::Gradient* d = static_cast<const FetchData::Gradient*>(fetch_data);
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  GradientInterpolator interpolator(d);
  double tx = double(y) * d->f32.yx + d->f32.tx;
  double ty = double(y) * d->f32.yy + d->f32.ty;

  for (size_t i = 0; i < n; i++) {
    double fx = double(x + int(i));
    double t = radial_gradient_offset(d->f32, fx * d->f32.xx + tx, fx * d->f32.xy + ty);
    out[i] = interpolator.color_at(extend_gradient_offset(t, d->f32.extend_mode));
  }
}

static void BL_CDECL fetch_gradient_conic(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data);

  const FetchData::Gradient* d = static_cast<const FetchData::Gradient*>(fetch_data);
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  GradientInterpolator interpolator(d);
  double tx = double(y) * d->f32.yx + d->f32.tx;
  double ty = double(y) * d->f32.yy + d->f32.ty;

  for (size_t i = 0; i < n; i++) {
    double fx = double(x + int(i));
    double t = atan2(fx * d->f32.xy + ty, fx * d->f32.xx + tx) / Math::kPI_MUL_2 + d->f32.offset;

    // The gradient always starts at its angle, even if it doesn't repeat an integral number of times.
    t = extend_gradient_offset(t, BL_EXTEND_MODE_REPEAT) * d->f32.repeat;
    out[i] = interpolator.color_at(extend_gradient_offset(t, BL_EXTEND_MODE_REPEAT));
  }
}

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED
