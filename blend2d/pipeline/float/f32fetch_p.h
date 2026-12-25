// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED

#include <blend2d/pipeline/pipedefs_p.h>
#include <blend2d/pipeline/float/f32pixel_p.h>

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

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32FETCH_P_H_INCLUDED
