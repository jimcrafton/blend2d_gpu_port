// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32COMPOP_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32COMPOP_P_H_INCLUDED

#include <blend2d/pipeline/float/f32pixel_p.h>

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
// Color components are never clamped as they can be outside of [0, 1] range.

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

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32COMPOP_P_H_INCLUDED
