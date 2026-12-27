// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED

#include <blend2d/core/gradient.h>
#include <blend2d/pipeline/pipedefs_p.h>
#include <blend2d/pipeline/float/f32pixel_p.h>
#include <blend2d/pipeline/float/f32simd_p.h>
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

  F32x4 pixel = load_f32x4(static_cast<const FetchData::Solid*>(fetch_data)->prgb128f);
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  size_t i = 0;
#if defined(BL_TARGET_OPT_AVX2)
  F32x8 two_pixels = combine_f32x8(pixel, pixel);
  for (; i + 2u <= n; i += 2)
    store_f32x8(out + i, two_pixels);
#endif
  for (; i < n; i++)
    store_f32x4(out + i, pixel);
}

//! Reads a source pixel and converts it to \ref F32Pixel - the semantics match \ref BLImage::convert().
template<FormatExt kFormat>
struct SourcePixel {
  static constexpr size_t kBPP = kFormat == FormatExt::kPRGB128F ? 16 : kFormat == FormatExt::kA8 ? 1 : 4;

  static BL_INLINE F32x4 load(const uint8_t* p) noexcept {
    if constexpr (kFormat == FormatExt::kPRGB128F) {
      return load_f32x4(p);
    }
    else if constexpr (kFormat == FormatExt::kA8) {
      return splat_f32(float(int32_t(*p)) / 255.0f);
    }
    else {
      uint32_t v = MemOps::readU32u(p) | (kFormat == FormatExt::kXRGB32 ? 0xFF000000u : 0u);
      return unpack_argb32(v) / splat_f32(255.0f);
    }
  }

#if defined(BL_TARGET_OPT_AVX2)
  //! Converts two packed 32-bit pixels that have been loaded, but not normalized.
  static BL_INLINE F32x8 normalize_2x_argb32(const F32x8& x) noexcept {
    F32x8 pixels = x / splat<F32x8>(255.0f);
    if constexpr (kFormat == FormatExt::kXRGB32)
      return combine_color_alpha(pixels, splat<F32x8>(1.0f));
    else
      return pixels;
  }

  //! Loads two pixels, which don't have to be adjacent.
  static BL_INLINE F32x8 load_2x(const uint8_t* p0, const uint8_t* p1) noexcept {
    if constexpr (kFormat == FormatExt::kPRGB128F)
      return combine_f32x8(load_f32x4(p0), load_f32x4(p1));
    else if constexpr (kFormat == FormatExt::kA8)
      return combine_f32x8(splat_f32(float(int32_t(*p0))), splat_f32(float(int32_t(*p1)))) / splat<F32x8>(255.0f);
    else
      return normalize_2x_argb32(load_2x_argb32(p0, p1));
  }

  //! Loads two adjacent pixels.
  static BL_INLINE F32x8 load_2x(const uint8_t* p) noexcept {
    if constexpr (kFormat == FormatExt::kPRGB32 || kFormat == FormatExt::kXRGB32)
      return normalize_2x_argb32(load_2x_argb32(p));
    else
      return load_2x(p, p + kBPP);
  }
#endif

  static BL_INLINE void load_span(F32Pixel* out, const uint8_t* p, size_t n) noexcept {
    if constexpr (kFormat == FormatExt::kPRGB128F) {
      memcpy(out, p, n * sizeof(F32Pixel));
    }
    else {
      size_t i = 0;
#if defined(BL_TARGET_OPT_AVX2)
      for (; i + 2u <= n; i += 2, p += kBPP * 2u)
        store_f32x8(out + i, load_2x(p));
#endif
      for (; i < n; i++, p += kBPP)
        store_f32x4(out + i, load(p));
    }
  }
};

//! Converts positions of a single axis to pixel indexes by applying an extend mode.
struct PatternAxis {
  int64_t size;
  //! Size of a repeated tile (doubled if reflected), zero if the extend mode is PAD.
  int64_t period;
  //! Index of the last pixel.
  double last;
  //! Start of the period that contained the last position, always zero if the extend mode is PAD.
  double offset;

  //! Two adjacent pixels and a weight of the second one.
  struct Pair {
    intptr_t i0;
    intptr_t i1;
    double weight;
  };

  BL_INLINE PatternAxis(int size, uint32_t extend_mode) noexcept
    : size(size),
      period(extend_mode == BL_EXTEND_MODE_PAD ? 0 : extend_mode == BL_EXTEND_MODE_REPEAT ? int64_t(size) : int64_t(size) * 2),
      last(double(size - 1)),
      offset(0.0) {}

  //! Moves `v` close to the image so it can be converted to an integer.
  //!
  //! The next position is most likely in the same period, so the period is remembered to avoid a division. Positions
  //! close to the end of the period are always calculated, so the result never depends on the remembered period.
  BL_INLINE double normalize(double v) noexcept {
    if (!period) {
      // All pixels outside of the image are the same, so the distance is not important (this also handles NaNs).
      return v > -1.0 ? bl_min(v, double(size)) : -1.0;
    }

    double p = double(period);
    double n = v - offset;
    if (n >= 0.0 && n < p - 1.0)
      return n;

    offset = double(floor_to_int64(v / p)) * p;
    n = v - offset;
    return n >= 0.0 && n < p ? n : 0.0;
  }

  //! Returns an index of a pixel at position `v`, which can be arbitrary.
  BL_INLINE intptr_t nearest(double v) noexcept {
    // Most pixels are inside of the image, so avoid everything that is only required by extend modes.
    double n = v - offset;
    if (BL_LIKELY(n >= 0.0 && n < last))
      return intptr_t(int32_t(n));

    return index(floor_to_int64(normalize(v)));
  }

  //! Returns two pixels to interpolate at position `v`, which can be arbitrary.
  BL_INLINE Pair pair(double v) noexcept {
    double n = v - offset;
    if (BL_LIKELY(n >= 0.0 && n < last)) {
      int32_t i = int32_t(n);
      return Pair{intptr_t(i), intptr_t(i) + 1, n - double(i)};
    }

    n = normalize(v);
    int64_t i = floor_to_int64(n);
    return Pair{index(i), index(i + 1), n - double(i)};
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
    store_f32x4(out + i, Source::load(line + axis_x.index_any(px + int64_t(i)) * intptr_t(Source::kBPP)));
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

  const uint8_t* pixel_data = d->src.pixel_data;
  intptr_t stride = d->src.stride;

  double xx = d->f32.xx;
  double xy = d->f32.xy;
  double tx = double(y) * d->f32.yx + d->f32.tx;
  double ty = double(y) * d->f32.yy + d->f32.ty;

  if (xy == 0.0) {
    // All pixels are fetched from the same line if the pattern is only scaled and translated.
    const uint8_t* line = pixel_data + axis_y.nearest(ty) * stride;
    for (size_t i = 0; i < n; i++)
      store_f32x4(out + i, Source::load(line + axis_x.nearest(double(x + int(i)) * xx + tx) * intptr_t(Source::kBPP)));
    return;
  }

  for (size_t i = 0; i < n; i++) {
    double fx = double(x + int(i));
    const uint8_t* line = pixel_data + axis_y.nearest(fx * xy + ty) * stride;
    store_f32x4(out + i, Source::load(line + axis_x.nearest(fx * xx + tx) * intptr_t(Source::kBPP)));
  }
}

//! Interpolates in double precision, which means that interpolating pixels that are the same doesn't change them.
//!
//! \note If pixels don't have to be finite (`kFinite` is false), zero weight must be handled explicitly as the pixel
//! that is not used could be infinite or NaN.
template<typename V, bool kFinite>
struct LerpF64 {
  using Mask = decltype(cmp_eq(V{}, V{}));

  V t;
  V inv_t;
  Mask is_zero;

  BL_INLINE explicit LerpF64(double weight) noexcept
    : t(splat<V>(weight)),
      inv_t(splat<V>(1.0) - t),
      is_zero(cmp_eq(t, splat<V>(0.0))) {}

  BL_INLINE V operator()(const V& a, const V& b) const noexcept {
    V result = a * inv_t + b * t;
    if constexpr (kFinite)
      return result;
    else
      return select(is_zero, a, result);
  }
};

//! Interpolates two pixels of `line0` and two pixels of `line1`.
template<FormatExt kFormat>
static BL_INLINE void fetch_pixel_bilinear(F32Pixel* out, const uint8_t* line0, const uint8_t* line1, const PatternAxis::Pair& px, double y_weight) noexcept {
  using Source = SourcePixel<kFormat>;

  intptr_t x0 = px.i0 * intptr_t(Source::kBPP);
  intptr_t x1 = px.i1 * intptr_t(Source::kBPP);

#if defined(BL_TARGET_OPT_AVX2)
  using Lerp = LerpF64<F64x4, kFormat != FormatExt::kPRGB128F>;

  Lerp lerp_x(px.weight);
  Lerp lerp_y(y_weight);

  F32x8 ab = Source::load_2x(line0 + x0, line0 + x1);
  F32x8 cd = Source::load_2x(line1 + x0, line1 + x1);

  F64x4 p0 = lerp_x(cvt_lo_f64x4(ab), cvt_hi_f64x4(ab));
  F64x4 p1 = lerp_x(cvt_lo_f64x4(cd), cvt_hi_f64x4(cd));

  store_f64x4_as_f32x4(out, lerp_y(p0, p1));
#else
  using Lerp = LerpF64<F64x2, kFormat != FormatExt::kPRGB128F>;

  Lerp lerp_x(px.weight);
  Lerp lerp_y(y_weight);

  F32x4 a = Source::load(line0 + x0);
  F32x4 b = Source::load(line0 + x1);
  F32x4 c = Source::load(line1 + x0);
  F32x4 d = Source::load(line1 + x1);

  F64x2 rg0 = lerp_x(cvt_lo_f64x2(a), cvt_lo_f64x2(b));
  F64x2 ba0 = lerp_x(cvt_hi_f64x2(a), cvt_hi_f64x2(b));
  F64x2 rg1 = lerp_x(cvt_lo_f64x2(c), cvt_lo_f64x2(d));
  F64x2 ba1 = lerp_x(cvt_hi_f64x2(c), cvt_hi_f64x2(d));

  store_f64x2_as_f32x4(out, lerp_y(rg0, rg1), lerp_y(ba0, ba1));
#endif
}

//! Fetches pixels of a transformed pattern with bilinear interpolation.
template<FormatExt kFormat>
static void BL_CDECL fetch_pattern_bilinear(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data);

  const FetchData::Pattern* d = static_cast<const FetchData::Pattern*>(fetch_data);
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  PatternAxis axis_x(d->src.size.w, d->f32.extend_x);
  PatternAxis axis_y(d->src.size.h, d->f32.extend_y);

  const uint8_t* pixel_data = d->src.pixel_data;
  intptr_t stride = d->src.stride;

  double xx = d->f32.xx;
  double xy = d->f32.xy;
  double tx = double(y) * d->f32.yx + d->f32.tx;
  double ty = double(y) * d->f32.yy + d->f32.ty;

  if (xy == 0.0) {
    // All pixels are fetched from the same two lines if the pattern is only scaled and translated.
    PatternAxis::Pair py = axis_y.pair(ty);
    const uint8_t* line0 = pixel_data + py.i0 * stride;
    const uint8_t* line1 = pixel_data + py.i1 * stride;

    for (size_t i = 0; i < n; i++)
      fetch_pixel_bilinear<kFormat>(out + i, line0, line1, axis_x.pair(double(x + int(i)) * xx + tx), py.weight);
    return;
  }

  for (size_t i = 0; i < n; i++) {
    double fx = double(x + int(i));
    PatternAxis::Pair px = axis_x.pair(fx * xx + tx);
    PatternAxis::Pair py = axis_y.pair(fx * xy + ty);
    fetch_pixel_bilinear<kFormat>(out + i, pixel_data + py.i0 * stride, pixel_data + py.i1 * stride, px, py.weight);
  }
}

//! Offsets that are this close to the next gradient stop use the next stop. This hides rounding errors, which could
//! otherwise make edges of hard stops noisy when the edge crosses centers of many pixels.
static constexpr double kGradientEpsilon = 1e-10;

//! Calculates colors of a gradient from its stops.
struct GradientInterpolator {
  const BLGradientStop* stops;
  //! Floating point colors of all stops, null if colors stored in `stops` should be used.
  const BLRgba* colors;
  size_t size;

  //! Range of offsets of the current segment, which is only a cache - it has no effect on the output.
  double start, end;
  //! Color at the start of the segment and its difference from the color at the end.
  double c0[4];
  double cd[4];

  BL_INLINE GradientInterpolator(const FetchData::Gradient* d) noexcept
    : stops(d->stops.data),
      colors(d->f32.stop_colors),
      size(d->stops.size),
      start(0.0),
      end(0.0) {}

  BL_INLINE void unpack(double out[4], size_t index) const noexcept {
    if (colors) {
      const BLRgba& c = colors[index];
      out[0] = double(c.r);
      out[1] = double(c.g);
      out[2] = double(c.b);
      out[3] = double(c.a);
    }
    else {
      const BLRgba64& c = stops[index].rgba;
      out[0] = double(int(c.r())) / 65535.0;
      out[1] = double(int(c.g())) / 65535.0;
      out[2] = double(int(c.b())) / 65535.0;
      out[3] = double(int(c.a())) / 65535.0;
    }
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
    unpack(c0, i > 0u ? i - 1u : i);
    unpack(cd, i < size ? i : i - 1u);

    for (size_t j = 0; j < 4; j++)
      cd[j] -= c0[j];
  }

  //! Stores a color at `w`, which is a position within the current segment.
  BL_INLINE void store_color(F32Pixel* out, const F64x2& w) const noexcept {
    // Color components are premultiplied after they are interpolated.
    F64x2 rg = load_f64x2(c0) + load_f64x2(cd) * w;
    F64x2 ba = load_f64x2(c0 + 2) + load_f64x2(cd + 2) * w;
    F64x2 a = dup_hi(ba);
    store_f64x2_as_f32x4(out, rg * a, combine_lo_hi(ba * a, a));
  }

#if defined(BL_TARGET_OPT_AVX2)
  BL_INLINE void store_color(F32Pixel* out, const F64x4& w) const noexcept {
    F64x4 c = load_f64x4(c0) + load_f64x4(cd) * w;
    F64x4 a = splat_alpha(c);
    store_f64x4_as_f32x4(out, combine_color_alpha(c * a, a));
  }

  //! Stores four colors at `t`, which must be finite.
  BL_INLINE void fetch4(F32Pixel* out, const F64x4& t) noexcept {
    F64x4 v_start = splat<F64x4>(start);
    F64x4 v_end = splat<F64x4>(end);

    if (test_all(and_(cmp_le(v_start, t), cmp_lt(t, v_end)))) {
      F64x4 w = (t - v_start) / (v_end - v_start);
      w = zero_unless(cmp_lt(splat<F64x4>(0.0), w), w);

      store_color(out + 0, dup_element<0>(w));
      store_color(out + 1, dup_element<1>(w));
      store_color(out + 2, dup_element<2>(w));
      store_color(out + 3, dup_element<3>(w));
    }
    else {
      double ts[4];
      store_f64x4(ts, t);
      for (size_t i = 0; i < 4; i++)
        fetch1(out + i, ts[i]);
    }
  }
#endif

  //! Stores a color at `t`, which must be finite.
  BL_INLINE void fetch1(F32Pixel* out, double t) noexcept {
    if (!(t >= start && t < end))
      find_segment(t);

    // The weight is zero if one end is infinite.
    double w = (t - start) / (end - start);
    store_color(out, splat_f64(w > 0.0 ? w : 0.0));
  }

  //! Stores two colors at `t`, which must be finite.
  BL_INLINE void fetch2(F32Pixel* out, const F64x2& t) noexcept {
    F64x2 v_start = splat_f64(start);
    F64x2 v_end = splat_f64(end);

    if (test_all(and_(cmp_le(v_start, t), cmp_lt(t, v_end)))) {
      F64x2 w = (t - v_start) / (v_end - v_start);
      w = zero_unless(cmp_lt(splat_f64(0.0), w), w);

      store_color(out + 0, dup_lo(w));
      store_color(out + 1, dup_hi(w));
    }
    else {
      double ts[2];
      store_f64x2(ts, t);
      fetch1(out + 0, ts[0]);
      fetch1(out + 1, ts[1]);
    }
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

//! Applies PAD extend mode to all offsets.
template<typename V>
static BL_INLINE V pad_gradient_offset(const V& t) noexcept {
  V x = t + splat<V>(kGradientEpsilon);
  V minus_one = splat<V>(-1.0);
  return select(cmp_lt(minus_one, x), min(x, splat<V>(2.0)), minus_one);
}

//! Applies an extend mode to two offsets.
static BL_INLINE F64x2 extend_gradient_offset(const F64x2& t, uint32_t extend_mode) noexcept {
  if (extend_mode == BL_EXTEND_MODE_PAD)
    return pad_gradient_offset(t);

  double ts[2];
  store_f64x2(ts, t);
  return make_f64x2(extend_gradient_offset(ts[0], extend_mode), extend_gradient_offset(ts[1], extend_mode));
}

#if defined(BL_TARGET_OPT_AVX2)
//! Applies an extend mode to four offsets.
static BL_INLINE F64x4 extend_gradient_offset(const F64x4& t, uint32_t extend_mode) noexcept {
  if (extend_mode == BL_EXTEND_MODE_PAD)
    return pad_gradient_offset(t);

  F64x4 zero = splat<F64x4>(0.0);
  F64x4 one = splat<F64x4>(1.0);
  F64x4 two = splat<F64x4>(2.0);
  F64x4 x = t + splat<F64x4>(kGradientEpsilon);

  if (extend_mode == BL_EXTEND_MODE_REPEAT) {
    x = x - floor(x);
    return zero_unless(and_(cmp_le(zero, x), cmp_lt(x, one)), x);
  }

  x = x - floor(x * splat<F64x4>(0.5)) * two;
  x = zero_unless(and_(cmp_le(zero, x), cmp_lt(x, two)), x);
  return select(cmp_le(x, one), x, two - x);
}
#endif

static void BL_CDECL fetch_gradient_linear(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data);

  const FetchData::Gradient* d = static_cast<const FetchData::Gradient*>(fetch_data);
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  GradientInterpolator interpolator(d);
  double ty = double(y) * d->f32.yx + d->f32.tx;

  size_t i = 0;

#if defined(BL_TARGET_OPT_AVX2)
  F64x4 fx4 = make_f64x4(double(x), double(x + 1), double(x + 2), double(x + 3));
  for (; i + 4u <= n; i += 4, fx4 = fx4 + splat<F64x4>(4.0)) {
    F64x4 t = fx4 * splat<F64x4>(d->f32.xx) + splat<F64x4>(ty);
    interpolator.fetch4(out + i, extend_gradient_offset(t, d->f32.extend_mode));
  }
#endif

  F64x2 fx = make_f64x2(double(x + int(i)), double(x + int(i) + 1));
  for (; i + 2u <= n; i += 2, fx = fx + splat_f64(2.0)) {
    F64x2 t = fx * splat_f64(d->f32.xx) + splat_f64(ty);
    interpolator.fetch2(out + i, extend_gradient_offset(t, d->f32.extend_mode));
  }

  if (i < n) {
    double t = double(x + int(i)) * d->f32.xx + ty;
    interpolator.fetch1(out + i, extend_gradient_offset(t, d->f32.extend_mode));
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

//! Calculates offsets of all pixels in a vector, the result is the same as \ref radial_gradient_offset() if both `a` is
//! positive and `dr` is not negative, which is the most common case (the focal circle is inside of the outer circle).
template<typename V>
static BL_INLINE V radial_gradient_offset_inside(const FetchData::Gradient::Float& d, const V& qx, const V& qy) noexcept {
  V a = splat<V>(d.a);
  V b = splat<V>(d.fr * d.dr) + qx * splat<V>(d.dx) + qy * splat<V>(d.dy);
  V c = qx * qx + qy * qy - splat<V>(d.fr * d.fr);

  V zero = splat<V>(0.0);
  V discriminant = b * b + a * c;
  V s = sqrt(abs(discriminant));

  // Avoid subtracting numbers that could be nearly the same.
  auto m = and_(cmp_le(zero, discriminant), cmp_lt(zero, b));
  return select(m, c, s - b) / select(m, b + s, a);
}

static void BL_CDECL fetch_gradient_radial(const ContextData* ctx_data, const void* fetch_data, void* dst, int x, int y, size_t n) noexcept {
  bl_unused(ctx_data);

  const FetchData::Gradient* d = static_cast<const FetchData::Gradient*>(fetch_data);
  F32Pixel* out = static_cast<F32Pixel*>(dst);

  GradientInterpolator interpolator(d);
  double tx = double(y) * d->f32.yx + d->f32.tx;
  double ty = double(y) * d->f32.yy + d->f32.ty;

  size_t i = 0;

  if (d->f32.a > 0.0 && d->f32.dr >= 0.0) {
#if defined(BL_TARGET_OPT_AVX2)
    F64x4 fx4 = make_f64x4(double(x), double(x + 1), double(x + 2), double(x + 3));
    for (; i + 4u <= n; i += 4, fx4 = fx4 + splat<F64x4>(4.0)) {
      F64x4 qx = fx4 * splat<F64x4>(d->f32.xx) + splat<F64x4>(tx);
      F64x4 qy = fx4 * splat<F64x4>(d->f32.xy) + splat<F64x4>(ty);
      F64x4 t = radial_gradient_offset_inside(d->f32, qx, qy);
      interpolator.fetch4(out + i, extend_gradient_offset(t, d->f32.extend_mode));
    }
#endif

    F64x2 fx = make_f64x2(double(x + int(i)), double(x + int(i) + 1));
    for (; i + 2u <= n; i += 2, fx = fx + splat_f64(2.0)) {
      F64x2 qx = fx * splat_f64(d->f32.xx) + splat_f64(tx);
      F64x2 qy = fx * splat_f64(d->f32.xy) + splat_f64(ty);
      F64x2 t = radial_gradient_offset_inside(d->f32, qx, qy);
      interpolator.fetch2(out + i, extend_gradient_offset(t, d->f32.extend_mode));
    }
  }

  for (; i < n; i++) {
    double fx = double(x + int(i));
    double t = radial_gradient_offset(d->f32, fx * d->f32.xx + tx, fx * d->f32.xy + ty);
    interpolator.fetch1(out + i, extend_gradient_offset(t, d->f32.extend_mode));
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
    interpolator.fetch1(out + i, extend_gradient_offset(t, BL_EXTEND_MODE_REPEAT));
  }
}

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED
