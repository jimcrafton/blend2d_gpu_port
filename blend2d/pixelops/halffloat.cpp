// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>
#include <blend2d/pixelops/halffloat_p.h>

namespace bl::PixelOps::HalfFloat {

void BL_CDECL convert_rgba16f_from_rgba32f(void* dst, const void* src, size_t pixel_count) noexcept {
  uint8_t* d = static_cast<uint8_t*>(dst);
  const uint8_t* s = static_cast<const uint8_t*>(src);

  for (size_t i = 0; i < pixel_count; i++, d += 8, s += 16) {
    uint32_t f32[4];
    memcpy(f32, s, sizeof(f32));

    uint16_t f16[4];
    for (size_t j = 0; j < 4; j++)
      f16[j] = half_from_f32_bits(f32[j]);
    memcpy(d, f16, sizeof(f16));
  }
}

} // {bl::PixelOps::HalfFloat}
