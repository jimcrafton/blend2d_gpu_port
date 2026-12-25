
// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>
#include <blend2d/core/gradient_p.h>
#include <blend2d/core/image_p.h>
#include <blend2d/raster/rastercontext_p.h>
#include <blend2d/raster/renderfetchdata_p.h>

namespace bl::RasterEngine {

// RasterEngine - RenderTargetInfo - Table
// =======================================

const RenderTargetInfo render_target_info_by_component_type[RenderTargetInfo::kPixelComponentCount] = {
  #define ROW(PixelComponentType, FpBits, FullAlpha, FullAlphaBits) { \
    RenderTargetInfo::PixelComponentType,                             \
    {},                                                               \
                                                                      \
    uint32_t(FullAlphaBits),                                          \
    int(FpBits),                                                      \
    int(1 << FpBits),                                                 \
    int((1 << FpBits) - 1),                                           \
                                                                      \
    double(FullAlpha),                                                \
    double(1 << FpBits)                                               \
  }

  ROW(kPixelComponentUInt8, 8, 255, 255),
  ROW(kPixelComponentUInt16, 16, 65535, 65535),

  // The rasterizer always uses 8 fixed point bits, 0x3F800000 is a binary representation of 1.0f.
  ROW(kPixelComponentFloat32, 8, 1.0, 0x3F800000u)

  #undef ROW
};

} // {bl::RasterEngine}
