// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/core/gradient_p.h>
#include <blend2d/core/image_p.h>
#include <blend2d/core/rgba_p.h>
#include <blend2d/core/matrix_p.h>
#include <blend2d/core/object_p.h>
#include <blend2d/d3d12/d3d12composition_p.h>
#include <blend2d/d3d12/d3d12context_p.h>
#include <blend2d/d3d12/d3d12contextimpl_p.h>
#include <blend2d/pixelops/scalar_p.h>
#include <blend2d/support/math_p.h>
#include <blend2d/support/mathconst_p.h>
#include <blend2d/threading/uniqueidgenerator_p.h>

#include <math.h>

using Microsoft::WRL::ComPtr;

namespace bl::D3D12Engine {

// bl::D3D12Engine - Globals
// =========================

static BLContextVirt d3d12_impl_virt;

//! Used by `save()` for states that were saved without a cookie.
static constexpr uint64_t kNoStateId = ~uint64_t(0);

// bl::D3D12Engine - ContextImpl - Not Implemented
// ===============================================

// Entries that have no D3D12 implementation yet (text and masks are planned work, see plan.md). The stubs are templates so that a single definition covers every signature in `BLContextVirt`.
BL_DIAGNOSTIC_PUSH(BL_DIAGNOSTIC_NO_UNUSED_PARAMETERS)

template<typename... Args>
static BLResult BL_CDECL not_implemented_impl(BLContextImpl* impl, Args...) noexcept {
  return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);
}

BL_DIAGNOSTIC_POP

// bl::D3D12Engine - ContextImpl - Utilities
// =========================================

static BL_INLINE BLD3D12ContextImpl* ctx_of(BLContextImpl* impl) noexcept {
  return static_cast<BLD3D12ContextImpl*>(impl);
}

static BL_INLINE const BLD3D12ContextImpl* ctx_of(const BLContextImpl* impl) noexcept {
  return static_cast<const BLD3D12ContextImpl*>(impl);
}

static BL_INLINE uint32_t div255(uint32_t x) noexcept {
  return ((x + 128u) * 257u) >> 16;
}

//! Straight `0xAARRGGBB` to premultiplied `0xAARRGGBB`.
static uint32_t premultiply_argb32(uint32_t c) noexcept {
  uint32_t a = c >> 24;
  uint32_t r = (c >> 16) & 0xFFu;
  uint32_t g = (c >>  8) & 0xFFu;
  uint32_t b = (c      ) & 0xFFu;
  return (a << 24) | (div255(r * a) << 16) | (div255(g * a) << 8) | div255(b * a);
}

//! Premultiplies a floating point color like `set_style_rgba()` of the raster context does.
static uint32_t premultiply_rgba(const float* c) noexcept {
  float r = bl_clamp(c[0], 0.0f, 1.0f);
  float g = bl_clamp(c[1], 0.0f, 1.0f);
  float b = bl_clamp(c[2], 0.0f, 1.0f);
  float a = bl_clamp(c[3], 0.0f, 1.0f);
  float a_scale = a * 255.0f;
  uint32_t ia = uint32_t(Math::round_to_int(a_scale));
  uint32_t ir = uint32_t(Math::round_to_int(r * a_scale));
  uint32_t ig = uint32_t(Math::round_to_int(g * a_scale));
  uint32_t ib = uint32_t(Math::round_to_int(b * a_scale));
  return (ia << 24) | (ir << 16) | (ig << 8) | ib;
}

//! Slot value of operations that are not affected by any style alpha (clear).
static constexpr uint32_t kNoStyleSlot = 0xFFFFFFFFu;

//! Slot value of operations that only use the global alpha (image blits).
static constexpr uint32_t kGlobalAlphaSlot = 0xFFFFFFFEu;

//! Quantizes `alpha` (0..1) to 8 bits. The alpha is NOT multiplied into the color: like the CPU context the shader
//! multiplies it into the coverage mask, which matters for operators whose result depends on the destination
//! (SRC_COPY is `src * m + dst * (1 - m)`, not an overwrite with a faint color).
static uint32_t quantize_alpha(double alpha) noexcept {
  if (alpha >= 1.0)
    return 255u;
  if (alpha <= 0.0)
    return 0u;
  return uint32_t(Math::round_to_int(alpha * 255.0));
}

static BL_INLINE double alpha_of(const BLD3D12ContextImpl* ci, uint32_t slot) noexcept {
  return ci->internal_state.global_alpha * ci->internal_state.style_alpha[slot];
}

// bl::D3D12Engine - ContextImpl - Styles
// ======================================

static BL_INLINE void update_final_transform(BLD3D12ContextImpl* ci) noexcept {
  TransformInternal::multiply(ci->internal_state.final_transform, ci->internal_state.user_transform, ci->internal_state.meta_transform);
}

static void style_from_rgba32(BLD3D12Style* out, uint32_t rgba32) noexcept {
  *out = BLD3D12Style {};
  out->rgba32 = rgba32;
  out->prgb32 = premultiply_argb32(rgba32);
}

static void style_from_rgba64(BLD3D12Style* out, uint64_t rgba64) noexcept {
  *out = BLD3D12Style {};
  out->rgba64 = rgba64;
  out->prgb32 = premultiply_argb32(BLRgba32(BLRgba64(rgba64)).value);
}

static void style_from_rgba(BLD3D12Style* out, const BLRgba& rgba) noexcept {
  *out = BLD3D12Style {};
  out->rgba[0] = bl_clamp(rgba.r, 0.0f, 1.0f);
  out->rgba[1] = bl_clamp(rgba.g, 0.0f, 1.0f);
  out->rgba[2] = bl_clamp(rgba.b, 0.0f, 1.0f);
  out->rgba[3] = bl_clamp(rgba.a, 0.0f, 1.0f);
  out->prgb32 = premultiply_rgba(out->rgba);
}

static BLResult BL_CDECL get_style_impl(const BLContextImpl* impl, BLContextStyleSlot slot, bool transformed, BLVarCore* style_out) noexcept {
  const BLD3D12ContextImpl* ci = ctx_of(impl);
  bl_unused(transformed);

  if (BL_UNLIKELY(slot > BL_CONTEXT_STYLE_SLOT_MAX_VALUE)) {
    bl_var_assign_null(style_out);
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  }

  BLObjectType type = BLObjectType(ci->internal_state.style_type[slot]);
  const BLD3D12Style& style = ci->style[slot];

  if (type == BL_OBJECT_TYPE_RGBA32)
    return bl_var_assign_rgba32(style_out, style.rgba32);
  if (type == BL_OBJECT_TYPE_RGBA64)
    return bl_var_assign_rgba64(style_out, style.rgba64);
  if (type == BL_OBJECT_TYPE_RGBA) {
    BLRgba rgba(style.rgba[0], style.rgba[1], style.rgba[2], style.rgba[3]);
    return bl_var_assign_rgba(style_out, &rgba);
  }
  if (type == BL_OBJECT_TYPE_PATTERN)
    return bl_var_assign_weak(style_out, &style.pattern);
  if (type == BL_OBJECT_TYPE_GRADIENT)
    return bl_var_assign_weak(style_out, &style.gradient);
  return bl_var_assign_null(style_out);
}

static BLResult BL_CDECL disable_style_impl(BLContextImpl* impl, BLContextStyleSlot slot) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  if (BL_UNLIKELY(slot > BL_CONTEXT_STYLE_SLOT_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ci->internal_state.style_type[slot] = uint8_t(BL_OBJECT_TYPE_NULL);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_style_rgba32_impl(BLContextImpl* impl, BLContextStyleSlot slot, uint32_t rgba32) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  if (BL_UNLIKELY(slot > BL_CONTEXT_STYLE_SLOT_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  style_from_rgba32(&ci->style[slot], rgba32);
  ci->internal_state.style_type[slot] = uint8_t(BL_OBJECT_TYPE_RGBA32);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_style_rgba64_impl(BLContextImpl* impl, BLContextStyleSlot slot, uint64_t rgba64) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  if (BL_UNLIKELY(slot > BL_CONTEXT_STYLE_SLOT_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  style_from_rgba64(&ci->style[slot], rgba64);
  ci->internal_state.style_type[slot] = uint8_t(BL_OBJECT_TYPE_RGBA64);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_style_rgba_impl(BLContextImpl* impl, BLContextStyleSlot slot, const BLRgba* rgba) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  if (BL_UNLIKELY(slot > BL_CONTEXT_STYLE_SLOT_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // Same as the raster context: an invalid (NaN) color disables the style.
  if (Math::is_nan(rgba->r, rgba->g, rgba->b, rgba->a))
    return disable_style_impl(impl, slot);

  style_from_rgba(&ci->style[slot], *rgba);
  ci->internal_state.style_type[slot] = uint8_t(BL_OBJECT_TYPE_RGBA);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_style_impl(BLContextImpl* impl, BLContextStyleSlot slot, const BLObjectCore* style, BLContextStyleTransformMode transform_mode) noexcept {
  BLObjectType type = style->_d.get_type();

  if (type <= BL_OBJECT_TYPE_NULL) {
    if (type == BL_OBJECT_TYPE_RGBA32)
      return set_style_rgba32_impl(impl, slot, style->_d.rgba32.value);
    if (type == BL_OBJECT_TYPE_RGBA64)
      return set_style_rgba64_impl(impl, slot, style->_d.rgba64.value);
    if (type == BL_OBJECT_TYPE_RGBA)
      return set_style_rgba_impl(impl, slot, &style->_d.rgba);
    return disable_style_impl(impl, slot);
  }

  if (BL_UNLIKELY(slot > BL_CONTEXT_STYLE_SLOT_MAX_VALUE || type > BL_OBJECT_TYPE_MAX_STYLE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  if (type != BL_OBJECT_TYPE_PATTERN && type != BL_OBJECT_TYPE_GRADIENT)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  if (BL_UNLIKELY(uint32_t(transform_mode) > BL_CONTEXT_STYLE_TRANSFORM_MODE_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLD3D12ContextImpl* ci = ctx_of(impl);
  BLD3D12Style& dst = ci->style[slot];
  dst = BLD3D12Style {};
  if (type == BL_OBJECT_TYPE_PATTERN)
    BL_PROPAGATE(bl_pattern_assign_weak(&dst.pattern, static_cast<const BLPatternCore*>(style)));
  else
    BL_PROPAGATE(bl_gradient_assign_weak(&dst.gradient, static_cast<const BLGradientCore*>(style)));
  dst.transform_mode = uint8_t(transform_mode);
  ci->internal_state.style_type[slot] = uint8_t(type);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_style_alpha_impl(BLContextImpl* impl, BLContextStyleSlot slot, double alpha) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  if (BL_UNLIKELY(slot > BL_CONTEXT_STYLE_SLOT_MAX_VALUE || Math::is_nan(alpha)))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ci->internal_state.style_alpha[slot] = bl_clamp(alpha, 0.0, 1.0);
  return BL_SUCCESS;
}

static BLResult BL_CDECL swap_styles_impl(BLContextImpl* impl, BLContextStyleSwapMode mode) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  if (BL_UNLIKELY(uint32_t(mode) > BL_CONTEXT_STYLE_SWAP_MODE_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLD3D12Style tmp = ci->style[0];
  ci->style[0] = ci->style[1];
  ci->style[1] = tmp;
  BLInternal::swap(ci->internal_state.style_type[0], ci->internal_state.style_type[1]);

  if (mode == BL_CONTEXT_STYLE_SWAP_MODE_STYLES_WITH_ALPHA)
    BLInternal::swap(ci->internal_state.style_alpha[0], ci->internal_state.style_alpha[1]);
  return BL_SUCCESS;
}

//! What a draw paints with: a premultiplied solid color, an image (blit or pattern style) or a gradient.
//!
//! `image` keeps the pixels alive while the draw is recorded, `desc.pixels` points into it. `gradient` keeps the
//! gradient (and so its cached table, `grad.lut`) alive.
struct Source {
  uint32_t color = 0;
  bool is_image = false;
  bool is_gradient = false;
  BLImage image;
  BLD3D12ImageSource desc {};
  BLGradient gradient;
  BLD3D12GradientSource grad {};
};

//! True when `m` moves pixels by whole numbers without scaling or rotating them, so no filter can change the result.
static bool is_pixel_aligned(const BLMatrix2D& m) noexcept {
  return m.m00 == 1.0 && m.m01 == 0.0 && m.m10 == 0.0 && m.m11 == 1.0 &&
         m.m20 == Math::floor(m.m20) && m.m21 == Math::floor(m.m21);
}

//! Prepares `out` to sample `area` of `image`, `forward` maps image pixels (relative to `area`) to device pixels.
//!
//! Sets `nop` when nothing can be drawn (empty area, singular matrix). Returns `BL_ERROR_NOT_IMPLEMENTED` for what the
//! shader can't do yet: formats other than PRGB32 / XRGB32 (and bicubic quality, which Blend2D doesn't have yet).
static BLResult make_image_source(const BLD3D12ContextImpl* ci, Source* out, const BLImageCore* image, const BLRectI& area, BLExtendMode extend, const BLMatrix2D& forward, bool* nop) noexcept {
  *nop = true;

  if (area.w <= 0 || area.h <= 0)
    return BL_SUCCESS;

  BLImageData data {};
  BL_PROPAGATE(bl_image_get_data(image, &data));
  if (!data.pixel_data || data.size.w <= 0 || data.size.h <= 0)
    return BL_SUCCESS;

  if (area.x < 0 || area.y < 0 || int64_t(area.x) + area.w > data.size.w || int64_t(area.y) + area.h > data.size.h)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  if (data.format != BL_FORMAT_PRGB32 && data.format != BL_FORMAT_XRGB32)
    return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

  if (uint32_t(extend) > BL_EXTEND_MODE_COMPLEX_MAX_VALUE)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  if (ci->internal_state.hints.pattern_quality > BL_PATTERN_QUALITY_BILINEAR)
    return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

  BLMatrix2D inv;
  if (bl_matrix2d_invert(&inv, &forward) != BL_SUCCESS)
    return BL_SUCCESS;

  // A whole pixel shift gives the same result with every filter, so the cheaper nearest sampling is used.
  uint32_t filter = ci->internal_state.hints.pattern_quality == BL_PATTERN_QUALITY_BILINEAR && !is_pixel_aligned(forward) ? 1u : 0u;

  // A pure translation: the CPU pattern fetcher works with the offset in 1/256 pixels. Nearest rounds it (half up) to a
  // whole pixel instead of sampling at the pixel center, which differs for a fractional part of exactly 0.5. Bilinear
  // quantizes it to 1/256 (the weights come from those 8 bits). Same rules here.
  if (Math::is_near_one(inv.m00) && Math::is_near_zero(inv.m01) && Math::is_near_zero(inv.m10) && Math::is_near_one(inv.m11)) {
    const int64_t tx64 = Math::floor_to_int64(-inv.m20 * 256.0);
    const int64_t ty64 = Math::floor_to_int64(-inv.m21 * 256.0);
    if (filter == 0u) {
      inv = BLMatrix2D(1.0, 0.0, 0.0, 1.0,
                       double(-int(tx64 >> 8) - int((tx64 & 0xFF) >= 128)),
                       double(-int(ty64 >> 8) - int((ty64 & 0xFF) >= 128)));
    }
    else {
      inv = BLMatrix2D(1.0, 0.0, 0.0, 1.0, -double(tx64) / 256.0, -double(ty64) / 256.0);
    }
  }

  bl_image_assign_weak(&out->image, image);
  out->is_image = true;
  out->desc.pixels = static_cast<const uint8_t*>(data.pixel_data) + intptr_t(area.y) * data.stride + size_t(area.x) * 4u;
  out->desc.stride = size_t(data.stride);
  out->desc.width = uint32_t(area.w);
  out->desc.height = uint32_t(area.h);
  out->desc.format = uint32_t(data.format);
  out->desc.extend = uint32_t(extend);
  out->desc.filter = filter;
  out->desc.m[0] = float(inv.m00);
  out->desc.m[1] = float(inv.m01);
  out->desc.m[2] = float(inv.m10);
  out->desc.m[3] = float(inv.m11);
  out->desc.m[4] = float(inv.m20);
  out->desc.m[5] = float(inv.m21);
  *nop = false;
  return BL_SUCCESS;
}

//! Style transform of `mode`, like `transform_ptrs` of the raster context.
static const BLMatrix2D& style_transform(const BLD3D12ContextImpl* ci, uint32_t mode) noexcept {
  if (mode == BL_CONTEXT_STYLE_TRANSFORM_MODE_USER)
    return ci->internal_state.final_transform;
  if (mode == BL_CONTEXT_STYLE_TRANSFORM_MODE_META)
    return ci->internal_state.meta_transform;
  return TransformInternal::identity_transform;
}

static BLResult make_pattern_source(const BLD3D12ContextImpl* ci, Source* out, const BLPatternCore* pattern, uint32_t transform_mode, bool* nop) noexcept {
  BLImage image;
  BLRectI area {};
  BLMatrix2D pattern_matrix;
  BL_PROPAGATE(bl_pattern_get_image(pattern, &image));
  BL_PROPAGATE(bl_pattern_get_area(pattern, &area));
  BL_PROPAGATE(bl_pattern_get_transform(pattern, &pattern_matrix));

  BLMatrix2D forward;
  TransformInternal::multiply(forward, pattern_matrix, style_transform(ci, transform_mode));
  return make_image_source(ci, out, &image, area, bl_pattern_get_extend_mode(pattern), forward, nop);
}

// Coefficients of the conic gradient's atan approximation for a 256 entry table, the same numbers as
// `conic_gradient_q_coeff_256` in pipedefs.cpp (the CPU scales them by the table size and the repeat count).
static constexpr double kConicQCoeff256[4] = {
  4.071421038552e+1, -1.311160794048e+1, 6.017670215625, -1.623253505085
};

//! Prepares `out` to paint `gradient`. The parameters are computed exactly like `init_linear_gradient()`,
//! `init_radial_gradient()` and `init_conic_gradient()` of the CPU pipeline (`pipedefs.cpp`) and the table is the
//! one the CPU context uses (same size, same quality), so the shader can reproduce the CPU's arithmetic.
//!
//! Sets `nop` when nothing can be drawn (no stops, singular matrix). A gradient whose stops are all one color is a
//! solid fill with the last stop, like on the CPU.
static BLResult make_gradient_source(const BLD3D12ContextImpl* ci, Source* out, const BLGradientCore* gradient, uint32_t transform_mode, bool* nop) noexcept {
  *nop = true;

  BLGradientPrivateImpl* impl = GradientInternal::get_impl(gradient);
  BLGradientInfo info = GradientInternal::ensure_info(impl);
  if (info.is_empty())
    return BL_SUCCESS;

  if (info.solid) {
    out->color = PixelOps::Scalar::cvt_prgb32_8888_from_argb32_8888(RgbaInternal::rgba32FromRgba64(impl->stops[impl->size - 1].rgba.value));
    *nop = false;
    return BL_SUCCESS;
  }

  BLMatrix2D transform;
  TransformInternal::multiply(transform, impl->transform, style_transform(ci, transform_mode));

  const bool dither = ci->internal_state.hints.gradient_quality >= BL_GRADIENT_QUALITY_DITHER;
  const uint32_t lut_size = info.lut_size(dither);
  BLGradientLUT* lut = dither ? GradientInternal::ensure_lut64(impl, lut_size) : GradientInternal::ensure_lut32(impl, lut_size);
  if (!lut)
    return bl_make_error(BL_ERROR_OUT_OF_MEMORY);

  const BLGradientType type = GradientInternal::get_gradient_type(gradient);
  const BLExtendMode extend_mode = GradientInternal::get_extend_mode(gradient);

  BLD3D12GradientSource& g = out->grad;
  g = BLD3D12GradientSource {};
  g.type = uint32_t(type);
  g.lut = lut->data();
  g.lut_size = lut_size;
  g.dither = dither ? 1u : 0u;
  g.extend = uint32_t(extend_mode);
  g.maxi = extend_mode == BL_EXTEND_MODE_REFLECT ? lut_size * 2u - 1u : lut_size - 1u;
  g.rori = extend_mode == BL_EXTEND_MODE_REFLECT ? g.maxi : 0u;

  if (type == BL_GRADIENT_TYPE_LINEAR) {
    const BLLinearGradientValues& values = impl->linear;
    BLMatrix2D inv;
    if (BLMatrix2D::invert(inv, transform) != BL_SUCCESS)
      return BL_SUCCESS;

    BLPoint p0(values.x0, values.y0);
    BLPoint p1(values.x1, values.y1);

    double ax = p1.x - p0.x;
    double ay = p1.y - p0.y;
    double dist = ax * ax + ay * ay;

    BLPoint o = BLPoint(0.5, 0.5) - transform.map_point(p0);

    double dt = ax * inv.m00 + ay * inv.m01;
    double dy = ax * inv.m10 + ay * inv.m11;

    double scale = double(int64_t(uint64_t(lut_size) << 32)) / dist;
    double offset = o.x * dt + o.y * dy;

    g.dy = uint64_t(Math::floor_to_int64(dy * scale));
    g.dt = uint64_t(Math::floor_to_int64(dt * scale));
    g.pt = uint64_t(Math::floor_to_int64(offset * scale));
  }
  else if (type == BL_GRADIENT_TYPE_RADIAL) {
    const BLRadialGradientValues& values = impl->radial;
    BLMatrix2D inv;
    if (BLMatrix2D::invert(inv, transform) != BL_SUCCESS)
      return BL_SUCCESS;

    BLPoint cp = BLPoint(values.x0, values.y0);
    BLPoint fp = BLPoint(values.x1, values.y1);
    double cr = values.r0;
    double fr = values.r1;

    BLPoint dp = cp - fp;
    double dr = cr - fr;

    double sq_dx_plus_dy = Math::square(dp.x) + Math::square(dp.y);
    double dx_plus_dy = Math::sqrt(sq_dx_plus_dy);

    // The CPU moves a focal point that is very close to the border slightly away from it (numerical stability).
    double dist_from_border = bl_abs(dx_plus_dy - dr);
    constexpr double dist_limit = 0.5;

    if (dist_from_border < dist_limit) {
      BLPoint dp0 = (dp * (dr - dist_limit)) / dx_plus_dy;
      BLPoint dp1 = (dp * (dr + dist_limit)) / dx_plus_dy;

      double dp0_dist = bl_abs(Math::square(dp0.x) + Math::square(dp0.y) - sq_dx_plus_dy);
      double dp1_dist = bl_abs(Math::square(dp1.x) + Math::square(dp1.y) - sq_dx_plus_dy);

      dp = (dp0_dist < dp1_dist) ? dp0 : dp1;
      fp = cp - dp;
      sq_dx_plus_dy = Math::square(dp.x) + Math::square(dp.y);
    }

    double a = Math::square(dr) - sq_dx_plus_dy;
    double inv2a = (double(lut_size) * 0.5) / a;

    // Pixel (0, 0) relative to the focal point, computed like the CPU (which adds (m00 + m01) / 2 to x).
    BLPoint tp = BLPoint(inv.m20 + (inv.m00 + inv.m01) * 0.5, inv.m21 + (inv.m10 + inv.m11) * 0.5) - fp;

    g.g[0] = float(tp.x);
    g.g[1] = float(tp.y);
    g.g[2] = float(inv.m00);
    g.g[3] = float(inv.m01);
    g.g[4] = float(inv.m10);
    g.g[5] = float(inv.m11);
    g.g[6] = float(dp.x);
    g.g[7] = float(dp.y);
    g.g[8] = float(dr * fr);
    g.g[9] = float(a * 4.0);
    g.g[10] = float(Math::square(fr));
    g.g[11] = float(inv2a);
  }
  else {
    const BLConicGradientValues& values = impl->conic;
    BLPoint c(values.x0, values.y0);
    double angle = values.angle;
    double repeat = values.repeat;

    c = BLPoint(0.5, 0.5) - transform.map_point(c);

    BLPoint v = transform.map_vector(BLPoint(1.0, 0.0));
    double matrix_angle = atan2(v.y, v.x);

    BLMatrix2D updated_transform(transform);
    updated_transform.rotate(-matrix_angle, c);

    angle += matrix_angle;
    double off = Math::frac(angle / -Math::kPI_MUL_2);
    if (off != 0.0)
      off = -1.0 + off;

    BLMatrix2D inv;
    if (BLMatrix2D::invert(inv, updated_transform) != BL_SUCCESS)
      return BL_SUCCESS;

    double repeated_lut_size = double(int(lut_size)) * repeat;
    double q_scale = repeated_lut_size / 256.0;

    g.extend = 1u;             // Not used by the conic fetcher, its index is always masked.
    g.maxi = 0x7FFFFFFFu;
    g.rori = lut_size - 1u;

    g.g[0] = float(c.x * inv.m00 + c.y * inv.m10);
    g.g[1] = float(c.x * inv.m01 + c.y * inv.m11);
    g.g[2] = float(inv.m00);
    g.g[3] = float(inv.m10);
    g.g[4] = float(inv.m11);
    g.g[5] = float(repeated_lut_size);
    g.g[6] = float(repeated_lut_size * 0.5);
    g.g[7] = float(repeated_lut_size * 0.25);
    for (uint32_t i = 0; i < 4; i++)
      g.g[8 + i] = float(kConicQCoeff256[i] * q_scale);
    g.g[12] = float(off * repeated_lut_size - 0.5);
  }

  bl_gradient_assign_weak(&out->gradient, gradient);
  out->is_gradient = true;
  *nop = false;
  return BL_SUCCESS;
}

//! Resolves the source of an operation. The style alpha is not applied here, it is a draw parameter.
//!
//! Sets `nop` when the operation draws nothing (disabled style).
static BLResult resolve_style(const BLD3D12ContextImpl* ci, uint32_t slot, Source* out, bool* nop) noexcept {
  BLObjectType type = BLObjectType(ci->internal_state.style_type[slot]);
  if (type == BL_OBJECT_TYPE_PATTERN)
    return make_pattern_source(ci, out, &ci->style[slot].pattern, ci->style[slot].transform_mode, nop);
  if (type == BL_OBJECT_TYPE_GRADIENT)
    return make_gradient_source(ci, out, &ci->style[slot].gradient, ci->style[slot].transform_mode, nop);

  if (type != BL_OBJECT_TYPE_RGBA32 && type != BL_OBJECT_TYPE_RGBA64 && type != BL_OBJECT_TYPE_RGBA) {
    *nop = true;
    return BL_SUCCESS;
  }

  *nop = false;
  out->color = ci->style[slot].prgb32;
  return BL_SUCCESS;
}

static BLResult resolve_style(const BLD3D12ContextImpl*, uint32_t, Source* out, bool* nop, uint32_t rgba32) noexcept {
  *nop = false;
  out->color = premultiply_argb32(rgba32);
  return BL_SUCCESS;
}

static BLResult resolve_style(const BLD3D12ContextImpl* ci, uint32_t, Source* out, bool* nop, const BLObjectCore* style) noexcept {
  BLObjectType type = style->_d.get_type();
  BLD3D12Style solid;

  if (type == BL_OBJECT_TYPE_RGBA32) {
    style_from_rgba32(&solid, style->_d.rgba32.value);
  }
  else if (type == BL_OBJECT_TYPE_RGBA64) {
    style_from_rgba64(&solid, style->_d.rgba64.value);
  }
  else if (type == BL_OBJECT_TYPE_RGBA) {
    if (Math::is_nan(style->_d.rgba.r, style->_d.rgba.g, style->_d.rgba.b, style->_d.rgba.a)) {
      *nop = true;
      return BL_SUCCESS;
    }
    style_from_rgba(&solid, style->_d.rgba);
  }
  else if (type <= BL_OBJECT_TYPE_NULL) {
    *nop = true;
    return BL_SUCCESS;
  }
  else if (type > BL_OBJECT_TYPE_MAX_STYLE) {
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  }
  else if (type == BL_OBJECT_TYPE_PATTERN) {
    // Explicit styles use the user transform, like the raster context.
    return make_pattern_source(ci, out, static_cast<const BLPatternCore*>(style), BL_CONTEXT_STYLE_TRANSFORM_MODE_USER, nop);
  }
  else {
    return make_gradient_source(ci, out, static_cast<const BLGradientCore*>(style), BL_CONTEXT_STYLE_TRANSFORM_MODE_USER, nop);
  }

  *nop = false;
  out->color = solid.prgb32;
  return BL_SUCCESS;
}

// bl::D3D12Engine - ContextImpl - Draw
// ====================================

//! Segments the flatten pass splits a curve into, plus one: the same Wang's formula as `segment_count()` in
//! flatten.hlsl (`n = ceil(sqrt(k * M / tolerance))`, k = 1/4 for quads and 3/4 for cubics, M = the largest second
//! difference of the control polygon), evaluated in double. The shader evaluates it in float, the extra segment covers
//! the rounding difference at a boundary. Never more than the shader's limit (+1).
static uint64_t curve_segment_bound(double k, double m, double tolerance) noexcept {
  const double n = Math::ceil(Math::sqrt(k * m / tolerance));
  if (!(n < double(BL_D3D12_FLATTEN_MAX_SUBDIVISIONS)))
    return BL_D3D12_FLATTEN_MAX_SUBDIVISIONS + 1u;
  return uint64_t(n < 1.0 ? 1.0 : n) + 1u;
}

static double second_difference(const BLPoint& a, const BLPoint& b, const BLPoint& c) noexcept {
  const double x = a.x - 2.0 * b.x + c.x;
  const double y = a.y - 2.0 * b.y + c.y;
  return Math::sqrt(x * x + y * y);
}

//! Upper bound of the segments the flatten pass emits for `view` with `tolerance`: one per line and per implicit or
//! explicit closing line, and per curve the count of `curve_segment_bound()`. Never smaller than the real count, so
//! the capacity can't overflow. (Before Task 6.7 every curve reserved the 256 segment limit, which made a line of
//! text reserve ~128k segments.)
//!
//! `bbox` receives the bounding box of the vertices (the curves are inside their control polygons), empty when the
//! path has no finite vertex.
static uint32_t segment_bound(const BLPathView& view, double tolerance, BLBox* bbox) noexcept {
  const uint8_t* cmd = view.command_data;
  const BLPoint* vtx = view.vertex_data;
  const size_t n = view.size;

  // The shader gets the tolerance as a float.
  tolerance = double(float(tolerance));

  double x0 = Math::inf<double>(), y0 = Math::inf<double>();
  double x1 = -Math::inf<double>(), y1 = -Math::inf<double>();
  for (size_t i = 0; i < n; i++) {
    if (cmd[i] != BL_PATH_CMD_CLOSE && Math::is_finite(vtx[i].x, vtx[i].y)) {
      x0 = bl_min(x0, vtx[i].x);
      y0 = bl_min(y0, vtx[i].y);
      x1 = bl_max(x1, vtx[i].x);
      y1 = bl_max(y1, vtx[i].y);
    }
  }
  *bbox = BLBox(x0, y0, x1, y1);

  uint64_t bound = 0;
  BLPoint cur {};
  BLPoint start {};
  for (size_t i = 0; i < n; i++) {
    switch (cmd[i]) {
      case BL_PATH_CMD_MOVE:
        // Also covers the implicit close of the previous subpath.
        bound += 1;
        cur = vtx[i];
        start = cur;
        break;

      case BL_PATH_CMD_QUAD:
        if (i + 1 < n) {
          bound += curve_segment_bound(0.25, second_difference(cur, vtx[i], vtx[i + 1]), tolerance);
          cur = vtx[i + 1];
          i += 1;
        }
        else {
          bound += BL_D3D12_FLATTEN_MAX_SUBDIVISIONS;
        }
        break;

      case BL_PATH_CMD_CUBIC:
        if (i + 2 < n) {
          const double m = bl_max(second_difference(cur, vtx[i], vtx[i + 1]), second_difference(vtx[i], vtx[i + 1], vtx[i + 2]));
          bound += curve_segment_bound(0.75, m, tolerance);
          cur = vtx[i + 2];
          i += 2;
        }
        else {
          bound += BL_D3D12_FLATTEN_MAX_SUBDIVISIONS;
        }
        break;

      case BL_PATH_CMD_CLOSE:
        bound += 1;
        cur = start;
        break;

      case BL_PATH_CMD_WEIGHT:
        break;

      default:
        bound += 1;
        cur = vtx[i];
        break;
    }
    if (bound >= BL_D3D12_CONTEXT_MAX_SEGMENTS)
      return BL_D3D12_CONTEXT_MAX_SEGMENTS;
  }
  return bound ? uint32_t(bound) : 1u;
}

// bl::D3D12Engine - ContextImpl - Batches
// =======================================
//
// The batches (command list, slots, submit and drain) live in the surface, see `d3d12surface.cpp`. A draw is appended
// to the open batch; the batch is submitted by `flush()`, when it holds `BL_D3D12_CONTEXT_MAX_BATCH_DRAWS` draws, or
// when the transient memory is exhausted. Counter overflows can only be detected once the GPU has finished, so they
// are reported by the next `flush()`.

//! Tile box of a draw (Task 6.9a): the tiles of the path's bounding box `bbox` (device pixels) with one tile of margin
//! on every side, intersected with the tiles of the clip box. The binning and raster passes only cover this box, so
//! a small draw no longer clears, scans and dispatches over every tile of the target (measured in
//! docs/benchmark-task-6.9.md: 21 us of GPU time and 64 KB of scratch per small draw at 1280x800).
//!
//! The margin absorbs the float rounding of the GPU's vertices against the double `bbox` (the curves are inside their
//! control polygons, which `bbox` covers). Parts of the path left of the box (cut by the clip) are binned into its
//! first column, which keeps their winding; parts above, below or right of it can't change a pixel inside it.
//!
//! Returns false when the box is empty: nothing of the draw can be visible (a closed path has no winding outside its
//! bounds). A `bbox` without finite vertices gives the whole clip box.
static bool draw_tile_box(const BLD3D12ContextImpl* ci, const BLBox& bbox, BLD3D12TileBox* out) noexcept {
  const uint32_t ts = BL_D3D12_BINNING_TILE_SIZE;
  const BLBoxI& clip = ci->clip_box;

  uint32_t x0 = uint32_t(clip.x0) / ts;
  uint32_t y0 = uint32_t(clip.y0) / ts;
  uint32_t x1 = (uint32_t(clip.x1) + ts - 1u) / ts;
  uint32_t y1 = (uint32_t(clip.y1) + ts - 1u) / ts;

  if (bbox.x0 <= bbox.x1 && bbox.y0 <= bbox.y1) {
    // Clamped in double first, the coordinates may be far outside of the target (or of the int range).
    const double lim = double(bl_max(x1, y1)) + 2.0;
    const double bx0 = bl_clamp(Math::floor(bbox.x0 / ts) - 1.0, 0.0, lim);
    const double by0 = bl_clamp(Math::floor(bbox.y0 / ts) - 1.0, 0.0, lim);
    const double bx1 = bl_clamp(Math::floor(bbox.x1 / ts) + 2.0, 0.0, lim);
    const double by1 = bl_clamp(Math::floor(bbox.y1 / ts) + 2.0, 0.0, lim);
    x0 = bl_max(x0, uint32_t(bx0));
    y0 = bl_max(y0, uint32_t(by0));
    x1 = bl_min(x1, uint32_t(bx1));
    y1 = bl_min(y1, uint32_t(by1));
  }

  if (x0 >= x1 || y0 >= y1)
    return false;

  *out = BLD3D12TileBox { x0, y0, x1, y1 };
  return true;
}

//! Capacity of the bin entries of a draw with `segments` segments binned into `box`: a segment touches at most
//! `2 * (tiles_x + tiles_y) + 4` tiles of it (closed tiles count a segment through a corner in four of them), so a
//! small path doesn't reserve the 32MB that `BL_D3D12_CONTEXT_MAX_BIN_ENTRIES` stands for and many draws fit in a
//! batch. Overflow of the (capped) estimate is still detected by the counter check. (Task 6.7 limited this to the
//! path's bounding box; since 6.9a the binning grid itself is that box.)
static uint32_t bin_entry_capacity(uint32_t segments, const BLD3D12TileBox& box) noexcept {
  const uint64_t tiles_x = box.x1 - box.x0;
  const uint64_t tiles_y = box.y1 - box.y0;
  const uint64_t bound = uint64_t(segments) * (2u * (tiles_x + tiles_y) + 4u);
  return bound < BL_D3D12_CONTEXT_MAX_BIN_ENTRIES ? uint32_t(bound) : BL_D3D12_CONTEXT_MAX_BIN_ENTRIES;
}

//! Records the passes of one draw into the open batch (no-op for an empty path).
static BLResult record_draw(BLD3D12ContextImpl* ci, const BLPathView& view, uint32_t fill_rule, uint32_t comp_op, const Source& src, uint32_t slot) noexcept {
  BLD3D12SurfaceImpl* sf = ci->surface;
  ID3D12GraphicsCommandList* list = sf->list.Get();

  BLD3D12FlattenOutput flat {};
  BLD3D12BinningOutput bins {};
  uint32_t alpha = 255u;
  if (slot == kGlobalAlphaSlot)
    alpha = quantize_alpha(ci->internal_state.global_alpha);
  else if (slot != kNoStyleSlot)
    alpha = quantize_alpha(alpha_of(ci, slot));

  BLD3D12RasterParams params { fill_rule, comp_op, src.color, alpha };
  params.image = src.is_image ? &src.desc : nullptr;
  params.gradient = src.is_gradient ? &src.grad : nullptr;
  params.clip_x0 = uint32_t(ci->clip_box.x0);
  params.clip_y0 = uint32_t(ci->clip_box.y0);
  params.clip_x1 = uint32_t(ci->clip_box.x1);
  params.clip_y1 = uint32_t(ci->clip_box.y1);
  float tolerance = float(ci->internal_state.approximation_options.flatten_tolerance);

  BLBox bbox;
  const uint32_t segments = segment_bound(view, double(tolerance), &bbox);

  BLD3D12TileBox box;
  if (!draw_tile_box(ci, bbox, &box))
    return BL_SUCCESS; // Nothing of the draw is inside the clip.

  const uint32_t entry_capacity = bin_entry_capacity(segments, box);

  // Merged draws (Task 6.9b): the draw joins the batch's open group and is recorded with it. A draw that is too large
  // for a group on its own takes the per-draw passes below, after the group recorded so far (draw order).
  if (sf->merge_draws) {
    BLD3D12MergeDraw md { &view, tolerance, segments, entry_capacity, box, &params };
    bool per_draw = false;
    BL_PROPAGATE(bl_d3d12_merge_add_draw(sf, &md, &per_draw));
    if (!per_draw)
      return BL_SUCCESS;
    BL_PROPAGATE(bl_d3d12_merge_close_group(sf));
  }

  // Profiling timestamps (no-op unless enabled, see d3d12profile_p.h) go to the slot of the check entry being recorded.
  // When the draw records nothing or fails, the next one overwrites them.
  BLD3D12BatchSlot* batch = &sf->batch[sf->batch_current];
  const uint32_t stamp = batch->check_count * BL_D3D12_PROFILE_DRAW_STAMPS;

  bl_d3d12_surface_timestamp(sf, stamp);
  BL_PROPAGATE(bl_d3d12_flatten_path(&sf->flatten_pipeline, &sf->transient, list, &view, tolerance, segments, &flat));
  bl_d3d12_surface_timestamp(sf, stamp + 1u);
  BL_PROPAGATE(bl_d3d12_bin_segments(&sf->binning_pipeline, &sf->transient, list, &flat, sf->target.width, sf->target.height, entry_capacity, &bins, &box));
  bl_d3d12_surface_timestamp(sf, stamp + 2u);
  BL_PROPAGATE(bl_d3d12_raster_tiles(&sf->raster_pipeline, &sf->transient, list, &flat, &bins, &sf->target, &params));
  bl_d3d12_surface_timestamp(sf, stamp + 3u);

  if (flat.record_count != 0) {
    batch->draw_count++;
    if (sf->profiler.enabled)
      sf->profiler.data.per_draw_draws++;
    BLD3D12DrawCheck& check = batch->draws[batch->check_count++];
    check.counter_offset = flat.counter.offset;
    check.total_offset = bins.total.offset;
    check.segment_capacity = flat.capacity;
    check.entry_capacity = bins.entry_capacity;
  }
  return BL_SUCCESS;
}

//! Draws `ci->device_path` (device space, `final_transform` already applied) with the GPU pipeline.
//!
//! The flatten, bin and raster passes are appended to the open batch, the call returns without waiting for the GPU.
//! The counters of the first two are inspected later (see `retire_batch()` in `d3d12surface.cpp`), an overflow of a capacity is then
//! reported by `flush()` as `BL_ERROR_OUT_OF_MEMORY` and the target contains what was stored, which is not a faithful
//! rendering.
static BLResult render_device_path(BLD3D12ContextImpl* ci, uint32_t fill_rule, uint32_t comp_op, const Source& src, uint32_t slot) noexcept {
  const BLPathView view = ci->device_path.view();
  if (view.size == 0)
    return BL_SUCCESS;

  if (!bl_d3d12_comp_op_supported(comp_op))
    return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

  // Everything is clipped away.
  if (ci->clip_box.x0 >= ci->clip_box.x1)
    return BL_SUCCESS;

  BLD3D12SurfaceImpl* sf = ci->surface;
  BL_PROPAGATE(bl_d3d12_surface_open_batch(sf));
  const bool batch_had_work = bl_d3d12_surface_batch_has_work(sf);

  BLResult result = record_draw(ci, view, fill_rule, comp_op, src, slot);

  // The transient memory is held by the whole batch. When it runs out, submit what was recorded so far and record the
  // draw again: the ring then waits for the oldest batch to complete. Whatever the failed attempt recorded only wrote
  // to scratch memory (every allocation precedes the commands that touch the target), so executing it is harmless.
  if (result == bl_make_error(BL_ERROR_OUT_OF_MEMORY) && batch_had_work) {
    if (sf->profiler.enabled)
      sf->profiler.data.out_of_memory_submits++;
    BL_PROPAGATE(bl_d3d12_surface_submit_batch(sf));
    BL_PROPAGATE(bl_d3d12_surface_open_batch(sf));
    result = record_draw(ci, view, fill_rule, comp_op, src, slot);
  }

  // A failed draw has no entry in the batch, so it is never executed on its own; what it recorded before failing stays
  // in the (still open) batch, which is harmless for the reason above.
  BL_PROPAGATE(result);

  if (sf->batch[sf->batch_current].draw_count >= BL_D3D12_CONTEXT_MAX_BATCH_DRAWS)
    return bl_d3d12_surface_submit_batch(sf);
  return BL_SUCCESS;
}

// bl::D3D12Engine - ContextImpl - Draw - Fill
// ===========================================

// Entry points are templates over an optional trailing style argument: none (the current fill / stroke style), an
// `rgba32` value or a `BLObjectCore*` style object. `resolve_style()` has an overload for each.

template<typename... Style>
static BLResult BL_CDECL fill_path_d_impl(BLContextImpl* impl, const BLPoint* origin, const BLPathCore* path, Style... style) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  Source src;
  bool nop = false;
  BL_PROPAGATE(resolve_style(ci, BL_CONTEXT_STYLE_SLOT_FILL, &src, &nop, style...));
  if (nop)
    return BL_SUCCESS;

  BLMatrix2D m = ci->internal_state.final_transform;
  m.translate(origin->x, origin->y);

  ci->device_path.clear();
  BL_PROPAGATE(bl_path_add_transformed_path(&ci->device_path, path, nullptr, &m));
  return render_device_path(ci, ci->internal_state.fill_rule, ci->internal_state.comp_op, src, BL_CONTEXT_STYLE_SLOT_FILL);
}

template<typename... Style>
static BLResult BL_CDECL fill_geometry_impl(BLContextImpl* impl, BLGeometryType type, const void* data, Style... style) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  Source src;
  bool nop = false;
  BL_PROPAGATE(resolve_style(ci, BL_CONTEXT_STYLE_SLOT_FILL, &src, &nop, style...));
  if (nop)
    return BL_SUCCESS;

  ci->device_path.clear();
  BL_PROPAGATE(bl_path_add_geometry(&ci->device_path, type, data, &ci->internal_state.final_transform, BL_GEOMETRY_DIRECTION_CW));
  return render_device_path(ci, ci->internal_state.fill_rule, ci->internal_state.comp_op, src, BL_CONTEXT_STYLE_SLOT_FILL);
}

template<typename... Style>
static BLResult BL_CDECL fill_rect_i_impl(BLContextImpl* impl, const BLRectI* rect, Style... style) noexcept {
  return fill_geometry_impl<Style...>(impl, BL_GEOMETRY_TYPE_RECTI, rect, style...);
}

template<typename... Style>
static BLResult BL_CDECL fill_rect_d_impl(BLContextImpl* impl, const BLRect* rect, Style... style) noexcept {
  return fill_geometry_impl<Style...>(impl, BL_GEOMETRY_TYPE_RECTD, rect, style...);
}

template<typename... Style>
static BLResult BL_CDECL fill_all_impl(BLContextImpl* impl, Style... style) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  Source src;
  bool nop = false;
  BL_PROPAGATE(resolve_style(ci, BL_CONTEXT_STYLE_SLOT_FILL, &src, &nop, style...));
  if (nop)
    return BL_SUCCESS;

  // The whole target in device space, the transformation doesn't apply to `fill_all()`.
  BLBox box(0.0, 0.0, ci->internal_state.target_size.w, ci->internal_state.target_size.h);
  ci->device_path.clear();
  BL_PROPAGATE(bl_path_add_box_d(&ci->device_path, &box, BL_GEOMETRY_DIRECTION_CW));
  return render_device_path(ci, BL_FILL_RULE_NON_ZERO, ci->internal_state.comp_op, src, BL_CONTEXT_STYLE_SLOT_FILL);
}

// bl::D3D12Engine - ContextImpl - Draw - Clear
// ============================================

static BLResult BL_CDECL clear_all_impl(BLContextImpl* impl) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  BLBox box(0.0, 0.0, ci->internal_state.target_size.w, ci->internal_state.target_size.h);
  ci->device_path.clear();
  BL_PROPAGATE(bl_path_add_box_d(&ci->device_path, &box, BL_GEOMETRY_DIRECTION_CW));
  return render_device_path(ci, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_CLEAR, Source {}, kNoStyleSlot);
}

static BLResult clear_geometry(BLD3D12ContextImpl* ci, BLGeometryType type, const void* data) noexcept {
  ci->device_path.clear();
  BL_PROPAGATE(bl_path_add_geometry(&ci->device_path, type, data, &ci->internal_state.final_transform, BL_GEOMETRY_DIRECTION_CW));
  return render_device_path(ci, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_CLEAR, Source {}, kNoStyleSlot);
}

static BLResult BL_CDECL clear_recti_impl(BLContextImpl* impl, const BLRectI* rect) noexcept {
  return clear_geometry(ctx_of(impl), BL_GEOMETRY_TYPE_RECTI, rect);
}

static BLResult BL_CDECL clear_rectd_impl(BLContextImpl* impl, const BLRect* rect) noexcept {
  return clear_geometry(ctx_of(impl), BL_GEOMETRY_TYPE_RECTD, rect);
}

// bl::D3D12Engine - ContextImpl - Draw - Stroke
// =============================================

//! Strokes `ci->device_path` and renders the outline with the non-zero rule. The stroker is the CPU's
//! `bl_path_add_stroked_path()`, a GPU stroker is planned work.
//!
//! The frames are those of the raster context (`add_stroked_path_edges()` / `add_stroked_glyph_run_edges()` in
//! rastercontextops_p.h), because the stroker's join decisions depend on the absolute coordinates (Task 6.7 measured
//! 29 levels on glyph inner joins otherwise):
//!
//!   - `ci->device_path` holds the path in user units WITHOUT the origin (`origin` is passed separately).
//!   - AFTER order: the path is stroked as is; BEFORE order: it is first mapped by the 2x2 part of the user transform
//!     (no translation), unless `user_applied` says the caller already did that.
//!   - The approximation options are used unscaled.
//!   - The outline is mapped by the 2x2 part of the final (AFTER) or meta (BEFORE) transform with the device origin
//!     (`final_transform` applied to `origin`) as translation.
//!
//! Before Task 6.7b the path was stroked with the origin applied, BEFORE stroked in full device space and AFTER scaled
//! the tolerance by the transform.
static BLResult stroke_and_render(BLD3D12ContextImpl* ci, const Source& src, const BLPoint& origin, bool user_applied = false) noexcept {
  const BLMatrix2D& final_m = ci->internal_state.final_transform;
  const BLPoint origin_device = final_m.map_point(origin);

  BLMatrix2D post_m;
  if (ci->internal_state.stroke_options.transform_order == BL_STROKE_TRANSFORM_ORDER_AFTER) {
    post_m = BLMatrix2D(final_m.m00, final_m.m01, final_m.m10, final_m.m11, origin_device.x, origin_device.y);
  }
  else {
    const BLMatrix2D& user_m = ci->internal_state.user_transform;
    const BLMatrix2D& meta_m = ci->internal_state.meta_transform;
    if (!user_applied) {
      const BLMatrix2D user_2x2(user_m.m00, user_m.m01, user_m.m10, user_m.m11, 0.0, 0.0);
      BL_PROPAGATE(bl_path_transform(&ci->device_path, nullptr, &user_2x2));
    }
    post_m = BLMatrix2D(meta_m.m00, meta_m.m01, meta_m.m10, meta_m.m11, origin_device.x, origin_device.y);
  }

  BLApproximationOptions approx = ci->internal_state.approximation_options;
  ci->stroke_path.clear();
  BL_PROPAGATE(bl_path_add_stroked_path(&ci->stroke_path, &ci->device_path, nullptr, &ci->internal_state.stroke_options, &approx));

  ci->device_path.clear();
  BL_PROPAGATE(bl_path_add_transformed_path(&ci->device_path, &ci->stroke_path, nullptr, &post_m));
  return render_device_path(ci, BL_FILL_RULE_NON_ZERO, ci->internal_state.comp_op, src, BL_CONTEXT_STYLE_SLOT_STROKE);
}

template<typename... Style>
static BLResult BL_CDECL stroke_path_d_impl(BLContextImpl* impl, const BLPoint* origin, const BLPathCore* path, Style... style) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  Source src;
  bool nop = false;
  BL_PROPAGATE(resolve_style(ci, BL_CONTEXT_STYLE_SLOT_STROKE, &src, &nop, style...));
  if (nop)
    return BL_SUCCESS;

  ci->device_path.clear();
  BL_PROPAGATE(bl_path_add_path(&ci->device_path, path, nullptr));
  return stroke_and_render(ci, src, *origin);
}

template<typename... Style>
static BLResult BL_CDECL stroke_geometry_impl(BLContextImpl* impl, BLGeometryType type, const void* data, Style... style) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  Source src;
  bool nop = false;
  BL_PROPAGATE(resolve_style(ci, BL_CONTEXT_STYLE_SLOT_STROKE, &src, &nop, style...));
  if (nop)
    return BL_SUCCESS;

  ci->device_path.clear();
  BL_PROPAGATE(bl_path_add_geometry(&ci->device_path, type, data, nullptr, BL_GEOMETRY_DIRECTION_CW));
  return stroke_and_render(ci, src, BLPoint(0.0, 0.0));
}

// bl::D3D12Engine - ContextImpl - Draw - Text
// ===========================================
//
// Like the raster context (`fill_unclipped_text()` / `stroke_unclipped_text()` in rastercontext.cpp): text is shaped
// into a glyph run, the outlines of the whole run are fetched with `bl_font_get_glyph_run_outlines()` and drawn as ONE
// path - filled with the non-zero rule whatever the context's fill rule is, or stroked. A label is one draw.

//! Returns the glyph run of a text operation: text (`op` is a `BLTextEncoding`) is shaped into `ci->glyph_buffer`,
//! `BL_CONTEXT_RENDER_TEXT_OP_GLYPH_RUN` passes the caller's run through.
static BLResult glyph_run_of(BLD3D12ContextImpl* ci, const BLFontCore* font, BLContextRenderTextOp op, const void* data, const BLGlyphRun** out) noexcept {
  if (op <= BLContextRenderTextOp(BL_TEXT_ENCODING_MAX_VALUE)) {
    const BLDataView* view = static_cast<const BLDataView*>(data);
    BL_PROPAGATE(ci->glyph_buffer.set_text(view->data, view->size, BLTextEncoding(op)));
    BL_PROPAGATE(font->dcast().shape(ci->glyph_buffer));
    *out = &ci->glyph_buffer.glyph_run();
    return BL_SUCCESS;
  }

  if (op == BL_CONTEXT_RENDER_TEXT_OP_GLYPH_RUN) {
    *out = static_cast<const BLGlyphRun*>(data);
    return BL_SUCCESS;
  }

  return bl_make_error(BL_ERROR_INVALID_VALUE);
}

template<typename... Style>
static BLResult BL_CDECL fill_text_op_d_impl(BLContextImpl* impl, const BLPoint* origin, const BLFontCore* font, BLContextRenderTextOp op, const void* data, Style... style) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  if (!font->dcast().is_valid())
    return bl_make_error(BL_ERROR_FONT_NOT_INITIALIZED);

  Source src;
  bool nop = false;
  BL_PROPAGATE(resolve_style(ci, BL_CONTEXT_STYLE_SLOT_FILL, &src, &nop, style...));
  if (nop)
    return BL_SUCCESS;

  const BLGlyphRun* glyph_run = nullptr;
  BL_PROPAGATE(glyph_run_of(ci, font, op, data, &glyph_run));
  if (glyph_run->is_empty())
    return BL_SUCCESS;

  // The outlines go straight to device space, like `final_transform_fixed(origin)` of the raster context.
  BLMatrix2D m = ci->internal_state.final_transform;
  m.translate(origin->x, origin->y);

  ci->device_path.clear();
  BL_PROPAGATE(bl_font_get_glyph_run_outlines(font, glyph_run, &m, &ci->device_path, nullptr, nullptr));
  return render_device_path(ci, BL_FILL_RULE_NON_ZERO, ci->internal_state.comp_op, src, BL_CONTEXT_STYLE_SLOT_FILL);
}

template<typename... Style>
static BLResult BL_CDECL fill_text_op_i_impl(BLContextImpl* impl, const BLPointI* origin, const BLFontCore* font, BLContextRenderTextOp op, const void* data, Style... style) noexcept {
  BLPoint origin_d(origin->x, origin->y);
  return fill_text_op_d_impl(impl, &origin_d, font, op, data, style...);
}

template<typename... Style>
static BLResult BL_CDECL stroke_text_op_d_impl(BLContextImpl* impl, const BLPoint* origin, const BLFontCore* font, BLContextRenderTextOp op, const void* data, Style... style) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  if (!font->dcast().is_valid())
    return bl_make_error(BL_ERROR_FONT_NOT_INITIALIZED);

  Source src;
  bool nop = false;
  BL_PROPAGATE(resolve_style(ci, BL_CONTEXT_STYLE_SLOT_STROKE, &src, &nop, style...));
  if (nop)
    return BL_SUCCESS;

  const BLGlyphRun* glyph_run = nullptr;
  BL_PROPAGATE(glyph_run_of(ci, font, op, data, &glyph_run));
  if (glyph_run->is_empty())
    return BL_SUCCESS;

  // Same frames as `add_stroked_glyph_run_edges()` of the raster context (see `stroke_and_render()`): with BEFORE the
  // 2x2 part of the user transform goes into the outline transform, like the CPU passes it to
  // `bl_font_get_glyph_run_outlines()` (combined with the font matrix, so the vertices match exactly).
  BLMatrix2D outline_m;
  const bool before = ci->internal_state.stroke_options.transform_order != BL_STROKE_TRANSFORM_ORDER_AFTER;
  if (before) {
    const BLMatrix2D& user_m = ci->internal_state.user_transform;
    outline_m = BLMatrix2D(user_m.m00, user_m.m01, user_m.m10, user_m.m11, 0.0, 0.0);
  }
  else {
    outline_m.reset();
  }

  ci->device_path.clear();
  BL_PROPAGATE(bl_font_get_glyph_run_outlines(font, glyph_run, &outline_m, &ci->device_path, nullptr, nullptr));
  return stroke_and_render(ci, src, *origin, before);
}

template<typename... Style>
static BLResult BL_CDECL stroke_text_op_i_impl(BLContextImpl* impl, const BLPointI* origin, const BLFontCore* font, BLContextRenderTextOp op, const void* data, Style... style) noexcept {
  BLPoint origin_d(origin->x, origin->y);
  return stroke_text_op_d_impl(impl, &origin_d, font, op, data, style...);
}

// bl::D3D12Engine - ContextImpl - Blit Image
// ==========================================

//! Valid area of a blit: the whole image or `area`, which must lie within it.
static BLResult blit_area(const BLImageCore* img, const BLRectI* area, BLRectI* out) noexcept {
  BLImageData data {};
  BL_PROPAGATE(bl_image_get_data(img, &data));
  out->reset(0, 0, data.size.w, data.size.h);

  if (area) {
    unsigned max_w = unsigned(out->w) - unsigned(area->x);
    unsigned max_h = unsigned(out->h) - unsigned(area->y);
    if ((max_w > unsigned(out->w)) | (unsigned(area->w) > max_w) | (max_h > unsigned(out->h)) | (unsigned(area->h) > max_h))
      return bl_make_error(BL_ERROR_INVALID_VALUE);
    *out = *area;
  }
  return BL_SUCCESS;
}

//! Fills `dst` (user space) with `area` of `img`; `image_to_user` maps the pixels of the area to user space. Only the
//! global alpha applies to a blit, like the raster context.
static BLResult blit_impl(BLD3D12ContextImpl* ci, const BLImageCore* img, const BLRectI& area, const BLRect& dst, const BLMatrix2D& image_to_user) noexcept {
  if (area.w <= 0 || area.h <= 0)
    return BL_SUCCESS;

  BLMatrix2D forward;
  TransformInternal::multiply(forward, image_to_user, ci->internal_state.final_transform);

  Source src;
  bool nop = false;
  BL_PROPAGATE(make_image_source(ci, &src, img, area, BL_EXTEND_MODE_PAD, forward, &nop));
  if (nop)
    return BL_SUCCESS;

  ci->device_path.clear();
  BL_PROPAGATE(bl_path_add_geometry(&ci->device_path, BL_GEOMETRY_TYPE_RECTD, &dst, &ci->internal_state.final_transform, BL_GEOMETRY_DIRECTION_CW));
  return render_device_path(ci, BL_FILL_RULE_NON_ZERO, ci->internal_state.comp_op, src, kGlobalAlphaSlot);
}

static BLResult BL_CDECL blit_image_d_impl(BLContextImpl* impl, const BLPoint* origin, const BLImageCore* img, const BLRectI* img_area) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  BLRectI area;
  BL_PROPAGATE(blit_area(img, img_area, &area));

  BLMatrix2D image_to_user(1.0, 0.0, 0.0, 1.0, origin->x, origin->y);
  return blit_impl(ci, img, area, BLRect(origin->x, origin->y, double(area.w), double(area.h)), image_to_user);
}

static BLResult BL_CDECL blit_image_i_impl(BLContextImpl* impl, const BLPointI* origin, const BLImageCore* img, const BLRectI* img_area) noexcept {
  BLPoint origin_d(*origin);
  return blit_image_d_impl(impl, &origin_d, img, img_area);
}

static BLResult BL_CDECL blit_scaled_image_d_impl(BLContextImpl* impl, const BLRect* rect, const BLImageCore* img, const BLRectI* img_area) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  BLRectI area;
  BL_PROPAGATE(blit_area(img, img_area, &area));

  // Same size: an unscaled blit, like the raster context.
  if (rect->w == double(area.w) && rect->h == double(area.h))
    return blit_image_d_impl(impl, reinterpret_cast<const BLPoint*>(rect), img, img_area);

  if (area.w <= 0 || area.h <= 0)
    return BL_SUCCESS;

  BLMatrix2D image_to_user(rect->w / double(area.w), 0.0, 0.0, rect->h / double(area.h), rect->x, rect->y);
  return blit_impl(ci, img, area, *rect, image_to_user);
}

static BLResult BL_CDECL blit_scaled_image_i_impl(BLContextImpl* impl, const BLRectI* rect, const BLImageCore* img, const BLRectI* img_area) noexcept {
  BLRect rect_d(double(rect->x), double(rect->y), double(rect->w), double(rect->h));
  return blit_scaled_image_d_impl(impl, &rect_d, img, img_area);
}

// bl::D3D12Engine - ContextImpl - Flush
// =====================================

//! Finishes all recorded drawing (submits the open batch and waits for the GPU) and copies the target into the pixels
//! of the destination image if it has drawing that is not yet there. Returns the first failure, including a counter
//! overflow of any draw since the last call.
static BLResult sync_image(BLD3D12ContextImpl* ci) noexcept {
  BLD3D12SurfaceImpl* sf = ci->surface;
  BLResult result = bl_d3d12_surface_drain_batches(sf);

  // Only a context created for an image has somewhere to copy to, a surface keeps its pixels on the GPU.
  if (sf->dirty && ci->dst_data.pixel_data) {
    BLResult r = bl_d3d12_render_target_read_back_raw(&sf->target, ci->dst_data.pixel_data, ci->dst_data.stride);
    if (r == BL_SUCCESS)
      sf->dirty = false;
    else if (result == BL_SUCCESS)
      result = r;
  }
  return result;
}

static BLResult BL_CDECL flush_impl(BLContextImpl* impl, BLContextFlushFlags flags) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  // SYNC waits for the GPU and copies the result into the image. Without it the recorded draws are only handed to the
  // GPU, and a failure found in a batch that was already retired is reported.
  if (flags & BL_CONTEXT_FLUSH_SYNC)
    return sync_image(ci);

  BLD3D12SurfaceImpl* sf = ci->surface;
  BLResult result = bl_d3d12_surface_submit_batch(sf);
  if (result == BL_SUCCESS) {
    result = sf->deferred_result;
    sf->deferred_result = BL_SUCCESS;
  }
  return result;
}

// bl::D3D12Engine - ContextImpl - Save & Restore
// ==============================================

static BLResult BL_CDECL save_impl(BLContextImpl* impl, BLContextCookie* cookie) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  BLContextState& s = ci->internal_state;

  if (BL_UNLIKELY(s.saved_state_count >= BL_D3D12_CONTEXT_MAX_SAVED_STATES))
    return bl_make_error(BL_ERROR_TOO_MANY_SAVED_STATES);

  BLD3D12SavedState& saved = ci->saved_states[s.saved_state_count];
  saved.state_id = kNoStateId;
  saved.hints = s.hints;
  saved.comp_op = s.comp_op;
  saved.fill_rule = s.fill_rule;
  saved.style_type[0] = s.style_type[0];
  saved.style_type[1] = s.style_type[1];
  saved.global_alpha = s.global_alpha;
  saved.style_alpha[0] = s.style_alpha[0];
  saved.style_alpha[1] = s.style_alpha[1];
  saved.approximation_options = s.approximation_options;
  saved.meta_transform = s.meta_transform;
  saved.user_transform = s.user_transform;
  saved.style[0] = ci->style[0];
  saved.style[1] = ci->style[1];
  saved.clip_box = ci->clip_box;
  BL_PROPAGATE(bl_stroke_options_init_weak(&saved.stroke_options, &s.stroke_options));

  if (cookie) {
    saved.state_id = ++ci->next_state_id;
    cookie->reset(ci->origin_id, saved.state_id);
  }

  s.saved_state_count++;
  return BL_SUCCESS;
}

static BLResult BL_CDECL restore_impl(BLContextImpl* impl, const BLContextCookie* cookie) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  BLContextState& s = ci->internal_state;

  if (BL_UNLIKELY(s.saved_state_count == 0))
    return bl_make_error(BL_ERROR_NO_STATES_TO_RESTORE);

  // Number of states to pop, a state saved with a cookie can only be restored with that cookie, which also pops every
  // state saved after it.
  uint32_t n = 1;
  if (cookie) {
    if (BL_UNLIKELY(cookie->data[0] != ci->origin_id))
      return bl_make_error(BL_ERROR_NO_MATCHING_COOKIE);

    n = 0;
    for (uint32_t i = s.saved_state_count; i != 0; i--) {
      uint64_t id = ci->saved_states[i - 1].state_id;
      if (id <= cookie->data[1]) {
        if (id == cookie->data[1])
          n = s.saved_state_count - (i - 1);
        break;
      }
    }

    if (BL_UNLIKELY(n == 0))
      return bl_make_error(BL_ERROR_NO_MATCHING_COOKIE);
  }
  else if (ci->saved_states[s.saved_state_count - 1].state_id != kNoStateId) {
    return bl_make_error(BL_ERROR_NO_MATCHING_COOKIE);
  }

  // The oldest of the popped states holds the values to go back to.
  uint32_t first = s.saved_state_count - n;
  const BLD3D12SavedState& saved = ci->saved_states[first];

  s.hints = saved.hints;
  s.comp_op = saved.comp_op;
  s.fill_rule = saved.fill_rule;
  s.style_type[0] = saved.style_type[0];
  s.style_type[1] = saved.style_type[1];
  s.global_alpha = saved.global_alpha;
  s.style_alpha[0] = saved.style_alpha[0];
  s.style_alpha[1] = saved.style_alpha[1];
  s.approximation_options = saved.approximation_options;
  s.meta_transform = saved.meta_transform;
  s.user_transform = saved.user_transform;
  ci->style[0] = saved.style[0];
  ci->style[1] = saved.style[1];
  ci->clip_box = saved.clip_box;
  update_final_transform(ci);

  // Strong failure is impossible here, assigning weakly only shares the dash array.
  bl_stroke_options_assign_weak(&s.stroke_options, &saved.stroke_options);

  for (uint32_t i = first; i < s.saved_state_count; i++)
    bl_stroke_options_destroy(&ci->saved_states[i].stroke_options);

  s.saved_state_count = first;
  return BL_SUCCESS;
}

//! Destroys the stroke options of every saved state, used when the context is destroyed with states still saved.
static void discard_saved_states(BLD3D12ContextImpl* ci) noexcept {
  for (uint32_t i = 0; i < ci->internal_state.saved_state_count; i++)
    bl_stroke_options_destroy(&ci->saved_states[i].stroke_options);
  ci->internal_state.saved_state_count = 0;
}

// bl::D3D12Engine - ContextImpl - Transformations
// ===============================================

static BLResult BL_CDECL apply_transform_op_impl(BLContextImpl* impl, BLTransformOp op_type, const void* op_data) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  BL_PROPAGATE(bl_matrix2d_apply_op(&ci->internal_state.user_transform, op_type, op_data));
  update_final_transform(ci);
  return BL_SUCCESS;
}

static BLResult BL_CDECL user_to_meta_impl(BLContextImpl* impl) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  ci->internal_state.meta_transform = ci->internal_state.final_transform;
  ci->internal_state.user_transform.reset();
  return BL_SUCCESS;
}

// bl::D3D12Engine - ContextImpl - Hints & Approximation Options
// =============================================================

static BLResult BL_CDECL set_hint_impl(BLContextImpl* impl, BLContextHint hint_type, uint32_t value) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  switch (hint_type) {
    case BL_CONTEXT_HINT_RENDERING_QUALITY:
      if (BL_UNLIKELY(value > BL_RENDERING_QUALITY_MAX_VALUE))
        return bl_make_error(BL_ERROR_INVALID_VALUE);
      ci->internal_state.hints.rendering_quality = uint8_t(value);
      return BL_SUCCESS;

    case BL_CONTEXT_HINT_GRADIENT_QUALITY:
      if (BL_UNLIKELY(value > BL_GRADIENT_QUALITY_MAX_VALUE))
        return bl_make_error(BL_ERROR_INVALID_VALUE);
      ci->internal_state.hints.gradient_quality = uint8_t(value);
      return BL_SUCCESS;

    case BL_CONTEXT_HINT_PATTERN_QUALITY:
      if (BL_UNLIKELY(value > BL_PATTERN_QUALITY_MAX_VALUE))
        return bl_make_error(BL_ERROR_INVALID_VALUE);
      ci->internal_state.hints.pattern_quality = uint8_t(value);
      return BL_SUCCESS;

    default:
      return bl_make_error(BL_ERROR_INVALID_VALUE);
  }
}

static BLResult BL_CDECL set_hints_impl(BLContextImpl* impl, const BLContextHints* hints) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  if (BL_UNLIKELY(hints->rendering_quality > BL_RENDERING_QUALITY_MAX_VALUE ||
                  hints->pattern_quality   > BL_PATTERN_QUALITY_MAX_VALUE   ||
                  hints->gradient_quality  > BL_GRADIENT_QUALITY_MAX_VALUE  ))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ci->internal_state.hints.rendering_quality = hints->rendering_quality;
  ci->internal_state.hints.pattern_quality = hints->pattern_quality;
  ci->internal_state.hints.gradient_quality = hints->gradient_quality;
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_flatten_mode_impl(BLContextImpl* impl, BLFlattenMode mode) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  if (BL_UNLIKELY(uint32_t(mode) > BL_FLATTEN_MODE_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ci->internal_state.approximation_options.flatten_mode = uint8_t(mode);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_flatten_tolerance_impl(BLContextImpl* impl, double tolerance) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  if (BL_UNLIKELY(Math::is_nan(tolerance)))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ci->internal_state.approximation_options.flatten_tolerance = bl_clamp(tolerance, ContextInternal::kMinimumTolerance, ContextInternal::kMaximumTolerance);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_approximation_options_impl(BLContextImpl* impl, const BLApproximationOptions* options) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  if (BL_UNLIKELY(options->flatten_mode > BL_FLATTEN_MODE_MAX_VALUE ||
                  options->offset_mode > BL_OFFSET_MODE_MAX_VALUE ||
                  Math::is_nan(options->flatten_tolerance) ||
                  Math::is_nan(options->offset_parameter)))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLApproximationOptions& dst = ci->internal_state.approximation_options;
  dst.flatten_mode = options->flatten_mode;
  dst.offset_mode = options->offset_mode;
  dst.flatten_tolerance = bl_clamp(options->flatten_tolerance, ContextInternal::kMinimumTolerance, ContextInternal::kMaximumTolerance);
  dst.offset_parameter = options->offset_parameter;
  return BL_SUCCESS;
}

// bl::D3D12Engine - ContextImpl - Composition & Fill Options
// ==========================================================

static BLResult BL_CDECL set_global_alpha_impl(BLContextImpl* impl, double alpha) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  if (BL_UNLIKELY(Math::is_nan(alpha)))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ci->internal_state.global_alpha = bl_clamp(alpha, 0.0, 1.0);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_comp_op_impl(BLContextImpl* impl, BLCompOp comp_op) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  if (BL_UNLIKELY(uint32_t(comp_op) > BL_COMP_OP_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // Operators the shader doesn't composite yet are accepted here and rejected by the draw call.
  ci->internal_state.comp_op = uint8_t(comp_op);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_fill_rule_impl(BLContextImpl* impl, BLFillRule fill_rule) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);

  if (BL_UNLIKELY(uint32_t(fill_rule) > BL_FILL_RULE_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ci->internal_state.fill_rule = uint8_t(fill_rule);
  return BL_SUCCESS;
}

// bl::D3D12Engine - ContextImpl - Stroke Options
// ==============================================

static BLResult BL_CDECL set_stroke_width_impl(BLContextImpl* impl, double width) noexcept {
  ctx_of(impl)->internal_state.stroke_options.width = width;
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_stroke_miter_limit_impl(BLContextImpl* impl, double miter_limit) noexcept {
  ctx_of(impl)->internal_state.stroke_options.miter_limit = miter_limit;
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_stroke_cap_impl(BLContextImpl* impl, BLStrokeCapPosition position, BLStrokeCap stroke_cap) noexcept {
  if (BL_UNLIKELY(uint32_t(position) > BL_STROKE_CAP_POSITION_MAX_VALUE || uint32_t(stroke_cap) > BL_STROKE_CAP_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ctx_of(impl)->internal_state.stroke_options.caps[position] = uint8_t(stroke_cap);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_stroke_caps_impl(BLContextImpl* impl, BLStrokeCap stroke_cap) noexcept {
  if (BL_UNLIKELY(uint32_t(stroke_cap) > BL_STROKE_CAP_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLStrokeOptionsCore& options = ctx_of(impl)->internal_state.stroke_options;
  for (uint32_t i = 0; i <= BL_STROKE_CAP_POSITION_MAX_VALUE; i++)
    options.caps[i] = uint8_t(stroke_cap);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_stroke_join_impl(BLContextImpl* impl, BLStrokeJoin stroke_join) noexcept {
  if (BL_UNLIKELY(uint32_t(stroke_join) > BL_STROKE_JOIN_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ctx_of(impl)->internal_state.stroke_options.join = uint8_t(stroke_join);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_stroke_dash_offset_impl(BLContextImpl* impl, double dash_offset) noexcept {
  ctx_of(impl)->internal_state.stroke_options.dash_offset = dash_offset;
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_stroke_dash_array_impl(BLContextImpl* impl, const BLArrayCore* dash_array) noexcept {
  if (BL_UNLIKELY(dash_array->_d.raw_type() != BL_OBJECT_TYPE_ARRAY_FLOAT64))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  return bl_array_assign_weak(&ctx_of(impl)->internal_state.stroke_options.dash_array, dash_array);
}

static BLResult BL_CDECL set_stroke_transform_order_impl(BLContextImpl* impl, BLStrokeTransformOrder transform_order) noexcept {
  if (BL_UNLIKELY(uint32_t(transform_order) > BL_STROKE_TRANSFORM_ORDER_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ctx_of(impl)->internal_state.stroke_options.transform_order = uint8_t(transform_order);
  return BL_SUCCESS;
}

static BLResult BL_CDECL set_stroke_options_impl(BLContextImpl* impl, const BLStrokeOptionsCore* options) noexcept {
  if (BL_UNLIKELY(options->start_cap > BL_STROKE_CAP_MAX_VALUE ||
                  options->end_cap > BL_STROKE_CAP_MAX_VALUE ||
                  options->join > BL_STROKE_JOIN_MAX_VALUE ||
                  options->transform_order > BL_STROKE_TRANSFORM_ORDER_MAX_VALUE))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  return bl_stroke_options_assign_weak(&ctx_of(impl)->internal_state.stroke_options, options);
}

// bl::D3D12Engine - ContextImpl - Clipping
// ========================================

// The clip is a pixel aligned box in device space (`ci->clip_box`), applied by the fine rasterizer: pixels outside it are
// not touched. Inside an aligned box the coverage of a shape is that of the shape itself, so nothing else changes.
// Path based clips and boxes with fractional edges are not implemented (reported, the clip is left unchanged).

//! Distance from an integer under which a clip edge is taken as pixel aligned (the CPU context keeps 1/256 pixel).
static constexpr double kClipAlignTolerance = 1.0 / 512.0;

static bool snap_clip_edge(double v, int* out) noexcept {
  double r = Math::floor(v + 0.5);
  if (!(bl_abs(v - r) <= kClipAlignTolerance) || !(r >= -1073741824.0 && r <= 1073741824.0))
    return false;
  *out = int(r);
  return true;
}

//! Intersects the clip with `box` (device space). An empty result is a valid clip that hides everything.
static BLResult clip_to_device_box(BLD3D12ContextImpl* ci, const BLBox& box) noexcept {
  BLBoxI b {};
  // NaN edges fail the snap and are rejected, a box with swapped edges is empty like in the CPU context.
  if (!snap_clip_edge(box.x0, &b.x0) || !snap_clip_edge(box.y0, &b.y0) || !snap_clip_edge(box.x1, &b.x1) || !snap_clip_edge(box.y1, &b.y1))
    return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

  BLBoxI& c = ci->clip_box;
  c.reset(bl_max(c.x0, b.x0), bl_max(c.y0, b.y0), bl_min(c.x1, b.x1), bl_min(c.y1, b.y1));
  if (c.x0 >= c.x1 || c.y0 >= c.y1)
    c.reset(0, 0, 0, 0);
  return BL_SUCCESS;
}

static BLResult BL_CDECL clip_to_rect_d_impl(BLContextImpl* impl, const BLRect* rect) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  BLBox input(rect->x, rect->y, rect->x + rect->w, rect->y + rect->h);
  return clip_to_device_box(ci, TransformInternal::map_box(ci->internal_state.final_transform, input));
}

static BLResult BL_CDECL clip_to_rect_i_impl(BLContextImpl* impl, const BLRectI* rect) noexcept {
  BLRect rect_d(double(rect->x), double(rect->y), double(rect->w), double(rect->h));
  return clip_to_rect_d_impl(impl, &rect_d);
}

//! Goes back to the clip of the most recent `save()`, or to the whole target when nothing is saved.
static BLResult BL_CDECL restore_clipping_impl(BLContextImpl* impl) noexcept {
  BLD3D12ContextImpl* ci = ctx_of(impl);
  const uint32_t count = ci->internal_state.saved_state_count;
  if (count)
    ci->clip_box = ci->saved_states[count - 1].clip_box;
  else
    ci->clip_box.reset(0, 0, int(ci->surface->target.width), int(ci->surface->target.height));
  return BL_SUCCESS;
}

// bl::D3D12Engine - ContextImpl - Destroy
// =======================================

static BLResult BL_CDECL destroy_impl(BLObjectImpl* impl) noexcept {
  BLD3D12ContextImpl* ci = static_cast<BLD3D12ContextImpl*>(impl);

  BLD3D12SurfaceImpl* sf = ci->surface;

  if (ci->owns_surface) {
    // Pixels drawn since the last flush go to the image first. There is nobody to report a failure to here.
    sync_image(ci);
  }
  else if (sf) {
    // A borrowed surface keeps its pixels, the recorded work is only handed to the GPU, without waiting: a consumer
    // on the same queue is ordered after it and the batches are retired when their slot is reused. A failure to
    // submit has nobody to be reported to, like above.
    bl_d3d12_surface_submit_batch(sf);
  }

  // Detach the image like the raster context does: if the user released it while it was attached it's our job to free
  // it, in every other case this is just the end of the writer.
  if (ci->dst_image._d.impl) {
    BLImagePrivateImpl* image_impl = ImageInternal::get_impl(&ci->dst_image);
    if (bl_atomic_fetch_sub_strong(&image_impl->writer_count) == 1)
      if (ObjectInternal::get_impl_ref_count(image_impl) == 0)
        ImageInternal::free_impl(image_impl);
    ci->dst_image._d.impl = nullptr;
    ci->dst_data.reset();
  }

  discard_saved_states(ci);
  ContextInternal::destroy_state(&ci->internal_state);

  // A private surface goes away with the context (it waits for the GPU first), a borrowed one is free again.
  if (ci->owns_surface)
    bl_d3d12_surface_delete(sf);
  else if (sf)
    sf->context_active = false;
  ci->surface = nullptr;

  ci->~BLD3D12ContextImpl();
  return bl_object_free_impl(ci);
}

// bl::D3D12Engine - ContextImpl - Virtual Function Table
// ======================================================

static void init_virt(BLContextVirt* virt) noexcept {
  virt->base.destroy                = destroy_impl;
  virt->base.get_property           = bl_object_impl_get_property;
  virt->base.set_property           = bl_object_impl_set_property;
  virt->flush                       = flush_impl;

  virt->save                        = save_impl;
  virt->restore                     = restore_impl;

  virt->apply_transform_op          = apply_transform_op_impl;
  virt->user_to_meta                = user_to_meta_impl;

  virt->set_hint                    = set_hint_impl;
  virt->set_hints                   = set_hints_impl;

  virt->set_flatten_mode            = set_flatten_mode_impl;
  virt->set_flatten_tolerance       = set_flatten_tolerance_impl;
  virt->set_approximation_options   = set_approximation_options_impl;

  virt->get_style                   = get_style_impl;
  virt->set_style                   = set_style_impl;
  virt->set_style_rgba              = set_style_rgba_impl;
  virt->set_style_rgba32            = set_style_rgba32_impl;
  virt->set_style_rgba64            = set_style_rgba64_impl;
  virt->disable_style               = disable_style_impl;
  virt->set_style_alpha             = set_style_alpha_impl;
  virt->swap_styles                 = swap_styles_impl;

  virt->set_global_alpha            = set_global_alpha_impl;
  virt->set_comp_op                 = set_comp_op_impl;

  virt->set_fill_rule               = set_fill_rule_impl;
  virt->set_stroke_width            = set_stroke_width_impl;
  virt->set_stroke_miter_limit      = set_stroke_miter_limit_impl;
  virt->set_stroke_cap              = set_stroke_cap_impl;
  virt->set_stroke_caps             = set_stroke_caps_impl;
  virt->set_stroke_join             = set_stroke_join_impl;
  virt->set_stroke_dash_offset      = set_stroke_dash_offset_impl;
  virt->set_stroke_dash_array       = set_stroke_dash_array_impl;
  virt->set_stroke_transform_order  = set_stroke_transform_order_impl;
  virt->set_stroke_options          = set_stroke_options_impl;

  virt->clip_to_rect_i              = clip_to_rect_i_impl;
  virt->clip_to_rect_d              = clip_to_rect_d_impl;
  virt->restore_clipping            = restore_clipping_impl;

  virt->clear_all                   = clear_all_impl;
  virt->clear_recti                 = clear_recti_impl;
  virt->clear_rectd                 = clear_rectd_impl;

  virt->fill_all                    = fill_all_impl<>;
  virt->fill_all_rgba32             = fill_all_impl<uint32_t>;
  virt->fill_all_ext                = fill_all_impl<const BLObjectCore*>;

  virt->fill_rect_i                 = fill_rect_i_impl<>;
  virt->fill_rect_i_rgba32          = fill_rect_i_impl<uint32_t>;
  virt->fill_rect_i_ext             = fill_rect_i_impl<const BLObjectCore*>;

  virt->fill_rect_d                 = fill_rect_d_impl<>;
  virt->fill_rect_d_rgba32          = fill_rect_d_impl<uint32_t>;
  virt->fill_rect_d_ext             = fill_rect_d_impl<const BLObjectCore*>;

  virt->fill_path_d                 = fill_path_d_impl<>;
  virt->fill_path_d_rgba32          = fill_path_d_impl<uint32_t>;
  virt->fill_path_d_ext             = fill_path_d_impl<const BLObjectCore*>;

  virt->fill_geometry               = fill_geometry_impl<>;
  virt->fill_geometry_rgba32        = fill_geometry_impl<uint32_t>;
  virt->fill_geometry_ext           = fill_geometry_impl<const BLObjectCore*>;

  virt->fill_text_op_i              = fill_text_op_i_impl<>;
  virt->fill_text_op_i_rgba32       = fill_text_op_i_impl<uint32_t>;
  virt->fill_text_op_i_ext          = fill_text_op_i_impl<const BLObjectCore*>;

  virt->fill_text_op_d              = fill_text_op_d_impl<>;
  virt->fill_text_op_d_rgba32       = fill_text_op_d_impl<uint32_t>;
  virt->fill_text_op_d_ext          = fill_text_op_d_impl<const BLObjectCore*>;

  virt->fill_mask_i                 = not_implemented_impl;
  virt->fill_mask_i_rgba32          = not_implemented_impl;
  virt->fill_mask_i_ext             = not_implemented_impl;

  virt->fill_mask_d                 = not_implemented_impl;
  virt->fill_mask_d_Rgba32          = not_implemented_impl;
  virt->fill_mask_d_ext             = not_implemented_impl;

  virt->stroke_path_d               = stroke_path_d_impl<>;
  virt->stroke_path_d_rgba32        = stroke_path_d_impl<uint32_t>;
  virt->stroke_path_d_ext           = stroke_path_d_impl<const BLObjectCore*>;

  virt->stroke_geometry             = stroke_geometry_impl<>;
  virt->stroke_geometry_rgba32      = stroke_geometry_impl<uint32_t>;
  virt->stroke_geometry_ext         = stroke_geometry_impl<const BLObjectCore*>;

  virt->stroke_text_op_i            = stroke_text_op_i_impl<>;
  virt->stroke_text_op_i_rgba32     = stroke_text_op_i_impl<uint32_t>;
  virt->stroke_text_op_i_ext        = stroke_text_op_i_impl<const BLObjectCore*>;

  virt->stroke_text_op_d            = stroke_text_op_d_impl<>;
  virt->stroke_text_op_d_rgba32     = stroke_text_op_d_impl<uint32_t>;
  virt->stroke_text_op_d_ext        = stroke_text_op_d_impl<const BLObjectCore*>;

  virt->blit_image_i                = blit_image_i_impl;
  virt->blit_image_d                = blit_image_d_impl;

  virt->blit_scaled_image_i         = blit_scaled_image_i_impl;
  virt->blit_scaled_image_d         = blit_scaled_image_d_impl;
}

} // {bl::D3D12Engine}

// bl::D3D12Engine - ContextImpl - Runtime Registration
// ====================================================

//! Allocates the context implementation and sets its default state. `ci_out` is set once `self` holds the impl.
static BLResult alloc_context(BLContextCore* self, BLD3D12ContextImpl** ci_out) noexcept {
  using namespace bl::D3D12Engine;

  BLObjectInfo info = BLObjectInfo::from_type_with_marker(BL_OBJECT_TYPE_CONTEXT);
  BL_PROPAGATE(bl::ObjectInternal::alloc_impl_aligned_t<BLD3D12ContextImpl>(self, info, BLObjectImplSize{sizeof(BLD3D12ContextImpl)}, 64));

  BLD3D12ContextImpl* ci = static_cast<BLD3D12ContextImpl*>(self->_d.impl);
  bl_call_ctor(*ci, &bl::D3D12Engine::d3d12_impl_virt);
  ci->origin_id = BLUniqueIdGenerator::generate_id(BLUniqueIdGenerator::Domain::kContext);

  // Defaults of the style state: opaque black solid color in both slots, like the raster context.
  for (uint32_t slot = 0; slot < 2; slot++) {
    style_from_rgba32(&ci->style[slot], 0xFF000000u);
    ci->internal_state.style_type[slot] = uint8_t(BL_OBJECT_TYPE_RGBA32);
  }
  ci->internal_state.hints.pattern_quality = BL_PATTERN_QUALITY_BILINEAR;

  *ci_out = ci;
  return BL_SUCCESS;
}

BLResult bl_d3d12_context_init_impl(BLContextCore* self, BLImageCore* image, const BLD3D12ContextCreateInfo* d3d12_cci) noexcept {
  using namespace bl::D3D12Engine;

  if (!image)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLImageData image_data;
  BL_PROPAGATE(bl_image_get_data(image, &image_data));

  BLD3D12ContextImpl* ci = nullptr;
  BL_PROPAGATE(alloc_context(self, &ci));

  // A private surface of the size and format of the image, deleted with the context.
  BLResult result = BL_SUCCESS;
  ci->surface = bl_d3d12_surface_new();
  if (!ci->surface) {
    result = bl_make_error(BL_ERROR_OUT_OF_MEMORY);
  }
  else {
    ci->owns_surface = true;
    ci->surface->context_active = true;

    void* device = d3d12_cci ? d3d12_cci->device : nullptr;
    void* queue = d3d12_cci ? d3d12_cci->command_queue : nullptr;
    result = bl_d3d12_surface_init(ci->surface, device, queue, uint32_t(image_data.size.w), uint32_t(image_data.size.h), BLFormat(image_data.format));
  }

  // Make the image mutable and show the GPU what is in it, so that drawing composites over the existing pixels.
  if (result == BL_SUCCESS)
    result = bl_image_make_mutable(image, &ci->dst_data);
  if (result == BL_SUCCESS)
    result = bl_d3d12_render_target_upload_raw(&ci->surface->target, ci->dst_data.pixel_data, ci->dst_data.stride);

  if (result != BL_SUCCESS) {
    ci->dst_data.reset();
    ci->virt->base.destroy(ci);
    self->_d.impl = nullptr;
    return result;
  }

  // Attach the image the way the raster context does: the reference is not counted, but the image can't be freed or
  // detached while `writer_count` is non-zero, so the pixels stay valid until the context is destroyed.
  BLImagePrivateImpl* image_impl = bl::ImageInternal::get_impl(image);
  bl_atomic_fetch_add_relaxed(&image_impl->writer_count);
  ci->dst_image._d = image->_d;

  ci->clip_box.reset(0, 0, image_data.size.w, image_data.size.h);
  ci->internal_state.target_image = &ci->dst_image;
  ci->internal_state.target_size.reset(double(image_data.size.w), double(image_data.size.h));
  return BL_SUCCESS;
}

BLResult bl_d3d12_context_init_surface_impl(BLContextCore* self, BLD3D12SurfaceCore* surface_core) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* surface = surface_core ? static_cast<BLD3D12SurfaceImpl*>(surface_core->impl) : nullptr;
  if (!surface)
    return bl_make_error(BL_ERROR_INVALID_STATE); // Not created.
  if (surface->context_active)
    return bl_make_error(BL_ERROR_INVALID_STATE); // One context at a time.

  BLD3D12ContextImpl* ci = nullptr;
  BL_PROPAGATE(alloc_context(self, &ci));

  // The pixels in the surface stay as the previous context left them, nothing is uploaded.
  ci->surface = surface;
  surface->context_active = true;

  const uint32_t w = surface->target.width;
  const uint32_t h = surface->target.height;
  ci->clip_box.reset(0, 0, int(w), int(h));
  ci->internal_state.target_size.reset(double(w), double(h));
  return BL_SUCCESS;
}

void bl_d3d12_context_on_init(BLRuntimeContext* rt) noexcept {
  bl_unused(rt);
  bl::D3D12Engine::init_virt(&bl::D3D12Engine::d3d12_impl_virt);
}

#endif // BL_BUILD_OPT_GPU_D3D12
