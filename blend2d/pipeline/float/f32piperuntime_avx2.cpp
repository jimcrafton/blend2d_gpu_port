// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>
#ifdef BL_TARGET_OPT_AVX2

#include <blend2d/pipeline/float/f32pipefuncs_p.h>

namespace bl::Pipeline::Float {

PipeFuncs BL_CDECL get_pipe_funcs_avx2(Signature signature) noexcept {
  return select_pipe_funcs(signature);
}

} // {bl::Pipeline::Float}

#endif // BL_TARGET_OPT_AVX2
