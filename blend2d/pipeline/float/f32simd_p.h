// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32SIMD_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32SIMD_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/support/math_p.h>

#if defined(BL_TARGET_OPT_SSE2)
  #include <emmintrin.h>
#endif

//! \cond INTERNAL
//! \addtogroup blend2d_pipeline_float
//! \{

namespace bl::Pipeline::Float {
namespace {

// Vectors used by floating point pipelines: `F32x4` (a pixel) and `F64x2` (positions of two pixels, or two components
// of a color). They only provide what the pipelines need and there are two implementations - SSE2, which is the baseline
// of X86 targets, and a portable one. Both provide the same results:
//
//   - `min(a, b)` and `max(a, b)` return `a` if the values are equal or unordered, like `bl_min()` and `bl_max()`.
//   - Comparisons return a mask, which can only be used by `select()`, `zero_unless()`, `and_()`, and `test_all()`.
//   - `select(m, a, b)` returns `a` where the mask is set and `b` where it's not.

#if defined(BL_TARGET_OPT_SSE2)

struct F32x4 { __m128 v; };
struct F64x2 { __m128d v; };

using M32x4 = F32x4;
using M64x2 = F64x2;

static BL_INLINE F32x4 splat_f32(float x) noexcept { return F32x4{_mm_set1_ps(x)}; }
static BL_INLINE F32x4 load_f32x4(const void* p) noexcept { return F32x4{_mm_loadu_ps(static_cast<const float*>(p))}; }
static BL_INLINE void store_f32x4(void* p, const F32x4& a) noexcept { _mm_storeu_ps(static_cast<float*>(p), a.v); }

//! Converts a packed 32-bit pixel (0xAARRGGBB) to integral components in [0, 255] range stored as [R, G, B, A].
static BL_INLINE F32x4 unpack_argb32(uint32_t argb32) noexcept {
  __m128i zero = _mm_setzero_si128();
  __m128i x = _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(int(argb32)), zero), zero);
  return F32x4{_mm_cvtepi32_ps(_mm_shuffle_epi32(x, _MM_SHUFFLE(3, 0, 1, 2)))};
}

static BL_INLINE F32x4 operator+(const F32x4& a, const F32x4& b) noexcept { return F32x4{_mm_add_ps(a.v, b.v)}; }
static BL_INLINE F32x4 operator-(const F32x4& a, const F32x4& b) noexcept { return F32x4{_mm_sub_ps(a.v, b.v)}; }
static BL_INLINE F32x4 operator*(const F32x4& a, const F32x4& b) noexcept { return F32x4{_mm_mul_ps(a.v, b.v)}; }
static BL_INLINE F32x4 operator/(const F32x4& a, const F32x4& b) noexcept { return F32x4{_mm_div_ps(a.v, b.v)}; }

// NOTE: The operands are swapped as MINPS and MAXPS return the second one if the values are equal or unordered.
static BL_INLINE F32x4 min(const F32x4& a, const F32x4& b) noexcept { return F32x4{_mm_min_ps(b.v, a.v)}; }
static BL_INLINE F32x4 max(const F32x4& a, const F32x4& b) noexcept { return F32x4{_mm_max_ps(b.v, a.v)}; }
static BL_INLINE F32x4 sqrt(const F32x4& a) noexcept { return F32x4{_mm_sqrt_ps(a.v)}; }

static BL_INLINE M32x4 cmp_eq(const F32x4& a, const F32x4& b) noexcept { return M32x4{_mm_cmpeq_ps(a.v, b.v)}; }
static BL_INLINE M32x4 cmp_lt(const F32x4& a, const F32x4& b) noexcept { return M32x4{_mm_cmplt_ps(a.v, b.v)}; }
static BL_INLINE M32x4 cmp_le(const F32x4& a, const F32x4& b) noexcept { return M32x4{_mm_cmple_ps(a.v, b.v)}; }

static BL_INLINE F32x4 select(const M32x4& m, const F32x4& a, const F32x4& b) noexcept { return F32x4{_mm_or_ps(_mm_and_ps(m.v, a.v), _mm_andnot_ps(m.v, b.v))}; }
static BL_INLINE F32x4 zero_unless(const M32x4& m, const F32x4& a) noexcept { return F32x4{_mm_and_ps(m.v, a.v)}; }

//! Returns a vector having all elements set to the alpha of the pixel `a`.
static BL_INLINE F32x4 splat_alpha(const F32x4& a) noexcept { return F32x4{_mm_shuffle_ps(a.v, a.v, _MM_SHUFFLE(3, 3, 3, 3))}; }

//! Returns color components of `color` and an alpha component of `alpha`.
static BL_INLINE F32x4 combine_color_alpha(const F32x4& color, const F32x4& alpha) noexcept {
  return select(M32x4{_mm_castsi128_ps(_mm_set_epi32(-1, 0, 0, 0))}, alpha, color);
}

static BL_INLINE F64x2 splat_f64(double x) noexcept { return F64x2{_mm_set1_pd(x)}; }
static BL_INLINE F64x2 make_f64x2(double x0, double x1) noexcept { return F64x2{_mm_set_pd(x1, x0)}; }
static BL_INLINE F64x2 load_f64x2(const double* p) noexcept { return F64x2{_mm_loadu_pd(p)}; }
static BL_INLINE void store_f64x2(double* p, const F64x2& a) noexcept { _mm_storeu_pd(p, a.v); }

static BL_INLINE F64x2 operator+(const F64x2& a, const F64x2& b) noexcept { return F64x2{_mm_add_pd(a.v, b.v)}; }
static BL_INLINE F64x2 operator-(const F64x2& a, const F64x2& b) noexcept { return F64x2{_mm_sub_pd(a.v, b.v)}; }
static BL_INLINE F64x2 operator*(const F64x2& a, const F64x2& b) noexcept { return F64x2{_mm_mul_pd(a.v, b.v)}; }
static BL_INLINE F64x2 operator/(const F64x2& a, const F64x2& b) noexcept { return F64x2{_mm_div_pd(a.v, b.v)}; }

static BL_INLINE F64x2 min(const F64x2& a, const F64x2& b) noexcept { return F64x2{_mm_min_pd(b.v, a.v)}; }
static BL_INLINE F64x2 abs(const F64x2& a) noexcept { return F64x2{_mm_andnot_pd(_mm_set1_pd(-0.0), a.v)}; }
static BL_INLINE F64x2 sqrt(const F64x2& a) noexcept { return F64x2{_mm_sqrt_pd(a.v)}; }

static BL_INLINE M64x2 cmp_eq(const F64x2& a, const F64x2& b) noexcept { return M64x2{_mm_cmpeq_pd(a.v, b.v)}; }
static BL_INLINE M64x2 cmp_lt(const F64x2& a, const F64x2& b) noexcept { return M64x2{_mm_cmplt_pd(a.v, b.v)}; }
static BL_INLINE M64x2 cmp_le(const F64x2& a, const F64x2& b) noexcept { return M64x2{_mm_cmple_pd(a.v, b.v)}; }
static BL_INLINE M64x2 and_(const M64x2& a, const M64x2& b) noexcept { return M64x2{_mm_and_pd(a.v, b.v)}; }
static BL_INLINE bool test_all(const M64x2& m) noexcept { return _mm_movemask_pd(m.v) == 0x3; }

static BL_INLINE F64x2 select(const M64x2& m, const F64x2& a, const F64x2& b) noexcept { return F64x2{_mm_or_pd(_mm_and_pd(m.v, a.v), _mm_andnot_pd(m.v, b.v))}; }
static BL_INLINE F64x2 zero_unless(const M64x2& m, const F64x2& a) noexcept { return F64x2{_mm_and_pd(m.v, a.v)}; }

static BL_INLINE F64x2 dup_lo(const F64x2& a) noexcept { return F64x2{_mm_unpacklo_pd(a.v, a.v)}; }
static BL_INLINE F64x2 dup_hi(const F64x2& a) noexcept { return F64x2{_mm_unpackhi_pd(a.v, a.v)}; }
//! Returns the first element of `a` and the second element of `b`.
static BL_INLINE F64x2 combine_lo_hi(const F64x2& a, const F64x2& b) noexcept { return F64x2{_mm_shuffle_pd(a.v, b.v, 0x2)}; }

//! Converts the first two (`lo`) or last two (`hi`) elements to double precision.
static BL_INLINE F64x2 cvt_lo_f64x2(const F32x4& a) noexcept { return F64x2{_mm_cvtps_pd(a.v)}; }
static BL_INLINE F64x2 cvt_hi_f64x2(const F32x4& a) noexcept { return F64x2{_mm_cvtps_pd(_mm_movehl_ps(a.v, a.v))}; }

//! Converts `lo` and `hi` to single precision and stores them to `p`.
static BL_INLINE void store_f64x2_as_f32x4(void* p, const F64x2& lo, const F64x2& hi) noexcept {
  _mm_storeu_ps(static_cast<float*>(p), _mm_movelh_ps(_mm_cvtpd_ps(lo.v), _mm_cvtpd_ps(hi.v)));
}

#else

struct F32x4 { float v[4]; };
struct F64x2 { double v[2]; };

struct M32x4 { bool v[4]; };
struct M64x2 { bool v[2]; };

template<typename Op>
static BL_INLINE F32x4 map_f32(Op&& op) noexcept { return F32x4{{op(0), op(1), op(2), op(3)}}; }
template<typename Op>
static BL_INLINE M32x4 map_m32(Op&& op) noexcept { return M32x4{{op(0), op(1), op(2), op(3)}}; }

static BL_INLINE F32x4 splat_f32(float x) noexcept { return F32x4{{x, x, x, x}}; }
static BL_INLINE F32x4 load_f32x4(const void* p) noexcept { F32x4 a; memcpy(a.v, p, sizeof(a.v)); return a; }
static BL_INLINE void store_f32x4(void* p, const F32x4& a) noexcept { memcpy(p, a.v, sizeof(a.v)); }

//! Converts a packed 32-bit pixel (0xAARRGGBB) to integral components in [0, 255] range stored as [R, G, B, A].
static BL_INLINE F32x4 unpack_argb32(uint32_t argb32) noexcept {
  return F32x4{{float((argb32 >> 16) & 0xFFu), float((argb32 >> 8) & 0xFFu), float(argb32 & 0xFFu), float(argb32 >> 24)}};
}

static BL_INLINE F32x4 operator+(const F32x4& a, const F32x4& b) noexcept { return map_f32([&](int i) noexcept { return a.v[i] + b.v[i]; }); }
static BL_INLINE F32x4 operator-(const F32x4& a, const F32x4& b) noexcept { return map_f32([&](int i) noexcept { return a.v[i] - b.v[i]; }); }
static BL_INLINE F32x4 operator*(const F32x4& a, const F32x4& b) noexcept { return map_f32([&](int i) noexcept { return a.v[i] * b.v[i]; }); }
static BL_INLINE F32x4 operator/(const F32x4& a, const F32x4& b) noexcept { return map_f32([&](int i) noexcept { return a.v[i] / b.v[i]; }); }

static BL_INLINE F32x4 min(const F32x4& a, const F32x4& b) noexcept { return map_f32([&](int i) noexcept { return bl_min(a.v[i], b.v[i]); }); }
static BL_INLINE F32x4 max(const F32x4& a, const F32x4& b) noexcept { return map_f32([&](int i) noexcept { return bl_max(a.v[i], b.v[i]); }); }
static BL_INLINE F32x4 sqrt(const F32x4& a) noexcept { return map_f32([&](int i) noexcept { return Math::sqrt(a.v[i]); }); }

static BL_INLINE M32x4 cmp_eq(const F32x4& a, const F32x4& b) noexcept { return map_m32([&](int i) noexcept { return a.v[i] == b.v[i]; }); }
static BL_INLINE M32x4 cmp_lt(const F32x4& a, const F32x4& b) noexcept { return map_m32([&](int i) noexcept { return a.v[i] < b.v[i]; }); }
static BL_INLINE M32x4 cmp_le(const F32x4& a, const F32x4& b) noexcept { return map_m32([&](int i) noexcept { return a.v[i] <= b.v[i]; }); }

static BL_INLINE F32x4 select(const M32x4& m, const F32x4& a, const F32x4& b) noexcept { return map_f32([&](int i) noexcept { return m.v[i] ? a.v[i] : b.v[i]; }); }
static BL_INLINE F32x4 zero_unless(const M32x4& m, const F32x4& a) noexcept { return map_f32([&](int i) noexcept { return m.v[i] ? a.v[i] : 0.0f; }); }

//! Returns a vector having all elements set to the alpha of the pixel `a`.
static BL_INLINE F32x4 splat_alpha(const F32x4& a) noexcept { return splat_f32(a.v[3]); }

//! Returns color components of `color` and an alpha component of `alpha`.
static BL_INLINE F32x4 combine_color_alpha(const F32x4& color, const F32x4& alpha) noexcept { return F32x4{{color.v[0], color.v[1], color.v[2], alpha.v[3]}}; }

static BL_INLINE F64x2 splat_f64(double x) noexcept { return F64x2{{x, x}}; }
static BL_INLINE F64x2 make_f64x2(double x0, double x1) noexcept { return F64x2{{x0, x1}}; }
static BL_INLINE F64x2 load_f64x2(const double* p) noexcept { return F64x2{{p[0], p[1]}}; }
static BL_INLINE void store_f64x2(double* p, const F64x2& a) noexcept { p[0] = a.v[0]; p[1] = a.v[1]; }

static BL_INLINE F64x2 operator+(const F64x2& a, const F64x2& b) noexcept { return F64x2{{a.v[0] + b.v[0], a.v[1] + b.v[1]}}; }
static BL_INLINE F64x2 operator-(const F64x2& a, const F64x2& b) noexcept { return F64x2{{a.v[0] - b.v[0], a.v[1] - b.v[1]}}; }
static BL_INLINE F64x2 operator*(const F64x2& a, const F64x2& b) noexcept { return F64x2{{a.v[0] * b.v[0], a.v[1] * b.v[1]}}; }
static BL_INLINE F64x2 operator/(const F64x2& a, const F64x2& b) noexcept { return F64x2{{a.v[0] / b.v[0], a.v[1] / b.v[1]}}; }

static BL_INLINE F64x2 min(const F64x2& a, const F64x2& b) noexcept { return F64x2{{bl_min(a.v[0], b.v[0]), bl_min(a.v[1], b.v[1])}}; }
static BL_INLINE F64x2 abs(const F64x2& a) noexcept { return F64x2{{bl_abs(a.v[0]), bl_abs(a.v[1])}}; }
static BL_INLINE F64x2 sqrt(const F64x2& a) noexcept { return F64x2{{Math::sqrt(a.v[0]), Math::sqrt(a.v[1])}}; }

static BL_INLINE M64x2 cmp_eq(const F64x2& a, const F64x2& b) noexcept { return M64x2{{a.v[0] == b.v[0], a.v[1] == b.v[1]}}; }
static BL_INLINE M64x2 cmp_lt(const F64x2& a, const F64x2& b) noexcept { return M64x2{{a.v[0] < b.v[0], a.v[1] < b.v[1]}}; }
static BL_INLINE M64x2 cmp_le(const F64x2& a, const F64x2& b) noexcept { return M64x2{{a.v[0] <= b.v[0], a.v[1] <= b.v[1]}}; }
static BL_INLINE M64x2 and_(const M64x2& a, const M64x2& b) noexcept { return M64x2{{a.v[0] && b.v[0], a.v[1] && b.v[1]}}; }
static BL_INLINE bool test_all(const M64x2& m) noexcept { return m.v[0] && m.v[1]; }

static BL_INLINE F64x2 select(const M64x2& m, const F64x2& a, const F64x2& b) noexcept { return F64x2{{m.v[0] ? a.v[0] : b.v[0], m.v[1] ? a.v[1] : b.v[1]}}; }
static BL_INLINE F64x2 zero_unless(const M64x2& m, const F64x2& a) noexcept { return F64x2{{m.v[0] ? a.v[0] : 0.0, m.v[1] ? a.v[1] : 0.0}}; }

static BL_INLINE F64x2 dup_lo(const F64x2& a) noexcept { return F64x2{{a.v[0], a.v[0]}}; }
static BL_INLINE F64x2 dup_hi(const F64x2& a) noexcept { return F64x2{{a.v[1], a.v[1]}}; }
//! Returns the first element of `a` and the second element of `b`.
static BL_INLINE F64x2 combine_lo_hi(const F64x2& a, const F64x2& b) noexcept { return F64x2{{a.v[0], b.v[1]}}; }

//! Converts the first two (`lo`) or last two (`hi`) elements to double precision.
static BL_INLINE F64x2 cvt_lo_f64x2(const F32x4& a) noexcept { return F64x2{{double(a.v[0]), double(a.v[1])}}; }
static BL_INLINE F64x2 cvt_hi_f64x2(const F32x4& a) noexcept { return F64x2{{double(a.v[2]), double(a.v[3])}}; }

//! Converts `lo` and `hi` to single precision and stores them to `p`.
static BL_INLINE void store_f64x2_as_f32x4(void* p, const F64x2& lo, const F64x2& hi) noexcept {
  store_f32x4(p, F32x4{{float(lo.v[0]), float(lo.v[1]), float(hi.v[0]), float(hi.v[1])}});
}

#endif

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32SIMD_P_H_INCLUDED
