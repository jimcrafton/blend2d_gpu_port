// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32COMPOP_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32COMPOP_P_H_INCLUDED

#include <blend2d/pipeline/float/f32simd_p.h>

//! \cond INTERNAL
//! \addtogroup blend2d_pipeline_float
//! \{

namespace bl::Pipeline::Float {
namespace {

// Composition operators provide the following functions:
//
//   - `op(d, s)`    - composites `s` over `d` without a mask.
//   - `op(d, s, m)` - composites `s` over `d` with a mask `m` in [0, 1] range, which includes a global alpha.
//
// Each vector is a single pixel, all its components are calculated at once.
//
// Color components can be outside of [0, 1] range, so they are only clamped by operators that would not make sense without
// clamping. Alpha must always be in [0, 1] range. SRC_COPY, SRC_OVER, other Porter-Duff operators, and PLUS are well
// defined for all colors. Blending operators (MULTIPLY and others that follow it) are only well defined if colors are in
// [0, 1] range, but they never divide by zero and never return NaN if the input is finite and the output doesn't overflow.

//! SRC_COPY: `Dca' = Sca.m + Dca.(1 - m)`.
struct CompOp_SrcCopy {
  static BL_INLINE F32x4 op(const F32x4& d, const F32x4& s) noexcept {
    bl_unused(d);
    return s;
  }

  static BL_INLINE F32x4 op(const F32x4& d, const F32x4& s, float m) noexcept {
    // Full mask must replace the destination even when it's not finite.
    F32x4 one = splat_f32(1.0f);
    F32x4 vm = splat_f32(m);
    return select(cmp_eq(vm, one), s, s * vm + d * (one - vm));
  }
};

//! SRC_OVER: `Dca' = Sca.m + Dca.(1 - Sa.m)`.
struct CompOp_SrcOver {
  static BL_INLINE F32x4 op(const F32x4& d, const F32x4& s) noexcept {
    return s + d * (splat_f32(1.0f) - splat_alpha(s));
  }

  static BL_INLINE F32x4 op(const F32x4& d, const F32x4& s, float m) noexcept {
    return op(d, s * splat_f32(m));
  }
};

// Formulas of other operators, see `compopsimplifyimpl_p.h` for the legend. Each of them provides:
//
//   - `color(dc, sc, da, sa)` - returns `Dca'` (all color components are premultiplied).
//   - `kSameAlpha`            - true if `color()` also returns `Da'` in the last element, which holds alpha.
//   - `alpha(da, sa)`         - returns `Da'` if `kSameAlpha` is false, only the last element is used.

//! Base of operators that calculate alpha the same way as color components, so there is no `alpha()`.
struct Formula_SameAlpha { static constexpr bool kSameAlpha = true; };

//! Base of operators that have a different formula for alpha.
struct Formula_OwnAlpha { static constexpr bool kSameAlpha = false; };

struct Formula_SrcIn : public Formula_SameAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { bl_unused(dc, sa); return sc * da; }
};

struct Formula_SrcOut : public Formula_SameAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { bl_unused(dc, sa); return sc * (splat_f32(1.0f) - da); }
};

struct Formula_SrcAtop : public Formula_OwnAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { return sc * da + dc * (splat_f32(1.0f) - sa); }
  static BL_INLINE F32x4 alpha(const F32x4& da, const F32x4& sa) noexcept { bl_unused(sa); return da; }
};

struct Formula_DstOver : public Formula_SameAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { bl_unused(sa); return dc + sc * (splat_f32(1.0f) - da); }
};

struct Formula_DstIn : public Formula_SameAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { bl_unused(sc, da); return dc * sa; }
};

struct Formula_DstOut : public Formula_SameAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { bl_unused(sc, da); return dc * (splat_f32(1.0f) - sa); }
};

struct Formula_DstAtop : public Formula_OwnAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { return dc * sa + sc * (splat_f32(1.0f) - da); }
  static BL_INLINE F32x4 alpha(const F32x4& da, const F32x4& sa) noexcept { bl_unused(da); return sa; }
};

struct Formula_Xor : public Formula_SameAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { return dc * (splat_f32(1.0f) - sa) + sc * (splat_f32(1.0f) - da); }
};

//! Only alpha is clamped.
struct Formula_Plus : public Formula_SameAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept {
    bl_unused(da, sa);
    return min(dc + sc, combine_color_alpha(splat_f32(Math::inf<float>()), splat_f32(1.0f)));
  }
};

struct Formula_Modulate : public Formula_SameAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { bl_unused(da, sa); return dc * sc; }
};

//! Base of operators that calculate alpha the same way as SRC_OVER.
struct Formula_Blend : public Formula_OwnAlpha {
  static BL_INLINE F32x4 alpha(const F32x4& da, const F32x4& sa) noexcept { return da + sa * (splat_f32(1.0f) - da); }

  //! Returns the part of the output, which is not covered by both the source and the destination.
  static BL_INLINE F32x4 outside(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { return sc * (splat_f32(1.0f) - da) + dc * (splat_f32(1.0f) - sa); }
};

struct Formula_Minus : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { bl_unused(sa); return max(dc - sc, splat_f32(0.0f)) + sc * (splat_f32(1.0f) - da); }
};

struct Formula_Multiply : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { return dc * sc + outside(dc, sc, da, sa); }
};

struct Formula_Screen : public Formula_SameAlpha {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { bl_unused(da, sa); return dc + sc * (splat_f32(1.0f) - dc); }
};

struct Formula_HardLight : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept {
    F32x4 two = splat_f32(2.0f);
    F32x4 v = select(cmp_le(two * sc, sa), two * sc * dc, sa * da - two * (da - dc) * (sa - sc));
    return v + outside(dc, sc, da, sa);
  }
};

struct Formula_Overlay : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { return Formula_HardLight::color(sc, dc, sa, da); }
};

struct Formula_Darken : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { return min(sc * da, dc * sa) + outside(dc, sc, da, sa); }
};

struct Formula_Lighten : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { return max(sc * da, dc * sa) + outside(dc, sc, da, sa); }
};

struct Formula_ColorDodge : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept {
    // The quotient is only used if it's less than `Sa.Da`, in that case the divisor is always greater than zero.
    F32x4 n = dc * sa;
    F32x4 v = select(cmp_le(da * (sa - sc), n), sa * da, n / (sa - sc) * sa);
    return zero_unless(cmp_lt(splat_f32(0.0f), dc), v) + outside(dc, sc, da, sa);
  }
};

struct Formula_ColorBurn : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept {
    // The quotient is only used if it's less than `Sa.Da`, in that case the divisor is always greater than zero.
    F32x4 n = (da - dc) * sa;
    F32x4 v = select(cmp_le(da * sc, n), splat_f32(0.0f), sa * da - n / sc * sa);
    return select(cmp_lt(dc, da), v, sa * da) + outside(dc, sc, da, sa);
  }
};

struct Formula_LinearBurn : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { return max(dc + sc - sa * da, splat_f32(0.0f)); }
};

struct Formula_LinearLight : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept {
    F32x4 v = dc * sa + splat_f32(2.0f) * sc * da - sa * da;
    return min(max(v, splat_f32(0.0f)), sa * da) + outside(dc, sc, da, sa);
  }
};

struct Formula_PinLight : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept {
    F32x4 sc2 = splat_f32(2.0f) * sc;
    F32x4 v = select(cmp_le(sc2, sa), min(dc * sa, sc2 * da), max(dc * sa, (sc2 - sa) * da));
    return v + outside(dc, sc, da, sa);
  }
};

struct Formula_SoftLight : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept {
    // Clamping handles both a zero alpha and colors that are outside of [0, 1] - the result is the same as if the source
    // was neutral as `v` is zero at both ends.
    F32x4 zero = splat_f32(0.0f);
    F32x4 one = splat_f32(1.0f);
    F32x4 x = zero_unless(cmp_lt(zero, da), min(max(dc / da, zero), one));
    F32x4 k = splat_f32(2.0f) * sc - sa;

    F32x4 v0 = x * (one - x);
    F32x4 v1 = ((splat_f32(16.0f) * x - splat_f32(12.0f)) * x + splat_f32(3.0f)) * x;
    F32x4 v2 = sqrt(x) - x;
    F32x4 v = select(cmp_le(k, zero), v0, select(cmp_le(x, splat_f32(0.25f)), v1, v2));

    return dc + sc * (splat_f32(1.0f) - da) + k * da * v;
  }
};

struct Formula_Difference : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { return dc + sc - splat_f32(2.0f) * min(sc * da, dc * sa); }
};

struct Formula_Exclusion : public Formula_Blend {
  static BL_INLINE F32x4 color(const F32x4& dc, const F32x4& sc, const F32x4& da, const F32x4& sa) noexcept { bl_unused(da, sa); return dc + sc - splat_f32(2.0f) * sc * dc; }
};

//! Type A operator, see \ref CompOpFlags - the source is multiplied by the mask.
template<typename Formula>
struct CompOp_TypeA {
  static BL_INLINE F32x4 op(const F32x4& d, const F32x4& s) noexcept {
    F32x4 da = splat_alpha(d);
    F32x4 sa = splat_alpha(s);
    F32x4 color = Formula::color(d, s, da, sa);

    if constexpr (Formula::kSameAlpha)
      return color;
    else
      return combine_color_alpha(color, Formula::alpha(da, sa));
  }

  static BL_INLINE F32x4 op(const F32x4& d, const F32x4& s, float m) noexcept {
    return op(d, s * splat_f32(m));
  }
};

//! Type B or C operator, see \ref CompOpFlags - the output is interpolated by the mask.
template<typename Formula>
struct CompOp_TypeB {
  static BL_INLINE F32x4 op(const F32x4& d, const F32x4& s) noexcept {
    return CompOp_TypeA<Formula>::op(d, s);
  }

  static BL_INLINE F32x4 op(const F32x4& d, const F32x4& s, float m) noexcept {
    return CompOp_SrcCopy::op(d, op(d, s), m);
  }
};

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32COMPOP_P_H_INCLUDED
