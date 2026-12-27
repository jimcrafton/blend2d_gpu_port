// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>
#include <blend2d/core/runtime_p.h>
#include <blend2d/pixelops/funcs_p.h>
#include <blend2d/pixelops/halffloat_p.h>

namespace bl::PixelOps { Funcs funcs; }

// bl::PixelOps - Runtime Registration
// ===================================

void bl_pixel_ops_rt_init(BLRuntimeContext* rt) noexcept {
  // Maybe unused, if no architecture dependent optimizations are available.
  bl_unused(rt);

  bl::PixelOps::Funcs& funcs = bl::PixelOps::funcs;

  // Initialize gradient ops.
  funcs.interpolate_prgb32 = bl::PixelOps::Interpolation::interpolate_prgb32;
  funcs.interpolate_prgb64 = bl::PixelOps::Interpolation::interpolate_prgb64;

  // Initialize half-float ops.
  funcs.convert_rgba16f_from_rgba32f = bl::PixelOps::HalfFloat::convert_rgba16f_from_rgba32f;

#ifdef BL_BUILD_OPT_SSE2
  if (bl_runtime_has_sse2(rt)) {
    funcs.interpolate_prgb32 = bl::PixelOps::Interpolation::interpolate_prgb32_sse2;
  }
#endif

#ifdef BL_BUILD_OPT_AVX2
  if (bl_runtime_has_avx2(rt)) {
    funcs.interpolate_prgb32 = bl::PixelOps::Interpolation::interpolate_prgb32_avx2;

    // F16C is a separate CPU feature, which is not implied by AVX2.
    if (rt->optimization_info.has_f16c()) {
      funcs.convert_rgba16f_from_rgba32f = bl::PixelOps::HalfFloat::convert_rgba16f_from_rgba32f_avx2;
    }
  }
#endif
}
