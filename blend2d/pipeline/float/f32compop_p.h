// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32COMPOP_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32COMPOP_P_H_INCLUDED

#include <blend2d/pipeline/float/f32pixel_p.h>
#include <blend2d/support/math_p.h>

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
// Color components can be outside of [0, 1] range, so they are only clamped by operators that would not make sense without
// clamping. Alpha must always be in [0, 1] range. SRC_COPY, SRC_OVER, other Porter-Duff operators, and PLUS are well
// defined for all colors. Blending operators (MULTIPLY and others that follow it) are only well defined if colors are in
// [0, 1] range, but they never divide by zero and never return NaN if the input is finite and the output doesn't overflow.

//! SRC_COPY: `Dca' = Sca.m + Dca.(1 - m)`.
struct CompOp_SrcCopy {
  static BL_INLINE F32Pixel op(const F32Pixel& d, const F32Pixel& s) noexcept {
    bl_unused(d);
    return s;
  }

  static BL_INLINE F32Pixel op(const F32Pixel& d, const F32Pixel& s, float m) noexcept {
    // Full mask must replace the destination even when it's not finite.
    if (m == 1.0f)
      return s;

    float n = 1.0f - m;
    return F32Pixel{s.r * m + d.r * n, s.g * m + d.g * n, s.b * m + d.b * n, s.a * m + d.a * n};
  }
};

//! SRC_OVER: `Dca' = Sca.m + Dca.(1 - Sa.m)`.
struct CompOp_SrcOver {
  static BL_INLINE F32Pixel op(const F32Pixel& d, const F32Pixel& s) noexcept {
    float n = 1.0f - s.a;
    return F32Pixel{s.r + d.r * n, s.g + d.g * n, s.b + d.b * n, s.a + d.a * n};
  }

  static BL_INLINE F32Pixel op(const F32Pixel& d, const F32Pixel& s, float m) noexcept {
    return op(d, F32Pixel{s.r * m, s.g * m, s.b * m, s.a * m});
  }
};

// Formulas of other operators, see `compopsimplifyimpl_p.h` for the legend. Each of them provides two functions:
//
//   - `color(dc, sc, da, sa)` - returns `Dca'` (all color components are premultiplied).
//   - `alpha(da, sa)`         - returns `Da'`.

struct Formula_SrcIn {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { bl_unused(dc, sa); return sc * da; }
  static BL_INLINE float alpha(float da, float sa) noexcept { return sa * da; }
};

struct Formula_SrcOut {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { bl_unused(dc, sa); return sc * (1.0f - da); }
  static BL_INLINE float alpha(float da, float sa) noexcept { return sa * (1.0f - da); }
};

struct Formula_SrcAtop {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { return sc * da + dc * (1.0f - sa); }
  static BL_INLINE float alpha(float da, float sa) noexcept { bl_unused(sa); return da; }
};

struct Formula_DstOver {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { bl_unused(sa); return dc + sc * (1.0f - da); }
  static BL_INLINE float alpha(float da, float sa) noexcept { return da + sa * (1.0f - da); }
};

struct Formula_DstIn {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { bl_unused(sc, da); return dc * sa; }
  static BL_INLINE float alpha(float da, float sa) noexcept { return da * sa; }
};

struct Formula_DstOut {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { bl_unused(sc, da); return dc * (1.0f - sa); }
  static BL_INLINE float alpha(float da, float sa) noexcept { return da * (1.0f - sa); }
};

struct Formula_DstAtop {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { return dc * sa + sc * (1.0f - da); }
  static BL_INLINE float alpha(float da, float sa) noexcept { bl_unused(da); return sa; }
};

struct Formula_Xor {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { return dc * (1.0f - sa) + sc * (1.0f - da); }
  static BL_INLINE float alpha(float da, float sa) noexcept { return da * (1.0f - sa) + sa * (1.0f - da); }
};

//! Only alpha is clamped.
struct Formula_Plus {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { bl_unused(da, sa); return dc + sc; }
  static BL_INLINE float alpha(float da, float sa) noexcept { return bl_min(da + sa, 1.0f); }
};

struct Formula_Modulate {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { bl_unused(da, sa); return dc * sc; }
  static BL_INLINE float alpha(float da, float sa) noexcept { return da * sa; }
};

//! Base of operators that calculate alpha the same way as SRC_OVER.
struct Formula_Blend {
  static BL_INLINE float alpha(float da, float sa) noexcept { return da + sa * (1.0f - da); }

  //! Returns the part of the output, which is not covered by both the source and the destination.
  static BL_INLINE float outside(float dc, float sc, float da, float sa) noexcept { return sc * (1.0f - da) + dc * (1.0f - sa); }
};

struct Formula_Minus : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { bl_unused(sa); return bl_max(dc - sc, 0.0f) + sc * (1.0f - da); }
};

struct Formula_Multiply : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { return dc * sc + outside(dc, sc, da, sa); }
};

struct Formula_Screen : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { bl_unused(da, sa); return dc + sc * (1.0f - dc); }
};

struct Formula_HardLight : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept {
    float v = 2.0f * sc <= sa ? 2.0f * sc * dc : sa * da - 2.0f * (da - dc) * (sa - sc);
    return v + outside(dc, sc, da, sa);
  }
};

struct Formula_Overlay : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { return Formula_HardLight::color(sc, dc, sa, da); }
};

struct Formula_Darken : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { return bl_min(sc * da, dc * sa) + outside(dc, sc, da, sa); }
};

struct Formula_Lighten : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { return bl_max(sc * da, dc * sa) + outside(dc, sc, da, sa); }
};

struct Formula_ColorDodge : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept {
    // The divisor is always greater than zero if the quotient is less than `Sa.Da`.
    float v = 0.0f;
    if (dc > 0.0f)
      v = dc * sa >= da * (sa - sc) ? sa * da : dc * sa / (sa - sc) * sa;
    return v + outside(dc, sc, da, sa);
  }
};

struct Formula_ColorBurn : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept {
    // The divisor is always greater than zero if the quotient is less than `Sa.Da`.
    float v = sa * da;
    if (dc < da)
      v = (da - dc) * sa >= da * sc ? 0.0f : v - (da - dc) * sa / sc * sa;
    return v + outside(dc, sc, da, sa);
  }
};

struct Formula_LinearBurn : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { return bl_max(dc + sc - sa * da, 0.0f); }
};

struct Formula_LinearLight : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept {
    float v = dc * sa + 2.0f * sc * da - sa * da;
    return bl_min(bl_max(v, 0.0f), sa * da) + outside(dc, sc, da, sa);
  }
};

struct Formula_PinLight : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept {
    float v = 2.0f * sc <= sa ? bl_min(dc * sa, 2.0f * sc * da) : bl_max(dc * sa, (2.0f * sc - sa) * da);
    return v + outside(dc, sc, da, sa);
  }
};

struct Formula_SoftLight : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept {
    // Clamping handles both a zero alpha and colors that are outside of [0, 1] - the result is the same as if the source
    // was neutral as `v` is zero at both ends.
    float x = da > 0.0f ? bl_min(bl_max(dc / da, 0.0f), 1.0f) : 0.0f;
    float k = 2.0f * sc - sa;
    float v;

    if (k <= 0.0f)
      v = x * (1.0f - x);
    else if (x <= 0.25f)
      v = ((16.0f * x - 12.0f) * x + 3.0f) * x;
    else
      v = Math::sqrt(x) - x;

    return dc + sc * (1.0f - da) + k * da * v;
  }
};

struct Formula_Difference : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { return dc + sc - 2.0f * bl_min(sc * da, dc * sa); }
};

struct Formula_Exclusion : public Formula_Blend {
  static BL_INLINE float color(float dc, float sc, float da, float sa) noexcept { bl_unused(da, sa); return dc + sc - 2.0f * sc * dc; }
};

//! Type A operator, see \ref CompOpFlags - the source is multiplied by the mask.
template<typename Formula>
struct CompOp_TypeA {
  static BL_INLINE F32Pixel op(const F32Pixel& d, const F32Pixel& s) noexcept {
    return F32Pixel{
      Formula::color(d.r, s.r, d.a, s.a),
      Formula::color(d.g, s.g, d.a, s.a),
      Formula::color(d.b, s.b, d.a, s.a),
      Formula::alpha(d.a, s.a)
    };
  }

  static BL_INLINE F32Pixel op(const F32Pixel& d, const F32Pixel& s, float m) noexcept {
    return op(d, F32Pixel{s.r * m, s.g * m, s.b * m, s.a * m});
  }
};

//! Type B or C operator, see \ref CompOpFlags - the output is interpolated by the mask.
template<typename Formula>
struct CompOp_TypeB {
  static BL_INLINE F32Pixel op(const F32Pixel& d, const F32Pixel& s) noexcept {
    return CompOp_TypeA<Formula>::op(d, s);
  }

  static BL_INLINE F32Pixel op(const F32Pixel& d, const F32Pixel& s, float m) noexcept {
    return CompOp_SrcCopy::op(d, op(d, s), m);
  }
};

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32COMPOP_P_H_INCLUDED
