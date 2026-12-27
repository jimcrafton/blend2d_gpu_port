// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32PIXEL_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32PIXEL_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>

//! \cond INTERNAL
//! \addtogroup blend2d_pipeline_float
//! \{

namespace bl::Pipeline::Float {

//! A single premultiplied \ref BL_FORMAT_PRGB128F pixel.
struct F32Pixel {
  float r, g, b, a;
};

BL_STATIC_ASSERT(sizeof(F32Pixel) == 16);

//! Maximum number of pixels fetched at once - fetched pixels are stored on stack (1kB).
static constexpr size_t kMaxSpanSize = 64;

} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32PIXEL_P_H_INCLUDED
