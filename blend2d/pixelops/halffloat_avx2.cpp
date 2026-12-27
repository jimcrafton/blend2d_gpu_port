// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>
#ifdef BL_TARGET_OPT_AVX2

#include <blend2d/pixelops/halffloat_p.h>

#include <immintrin.h>

namespace bl::PixelOps::HalfFloat {

// NOTE: Rounding is a part of the instruction, so the result doesn't depend on the state of MXCSR register.
void BL_CDECL convert_rgba16f_from_rgba32f_avx2(void* dst, const void* src, size_t pixel_count) noexcept {
  uint8_t* d = static_cast<uint8_t*>(dst);
  const uint8_t* s = static_cast<const uint8_t*>(src);

  size_t i = pixel_count;
  while (i >= 2) {
    __m256 pixels = _mm256_loadu_ps(reinterpret_cast<const float*>(s));
    _mm_storeu_si128(reinterpret_cast<__m128i*>(d), _mm256_cvtps_ph(pixels, _MM_FROUND_TO_NEAREST_INT));

    d += 16;
    s += 32;
    i -= 2;
  }

  if (i) {
    __m128 pixel = _mm_loadu_ps(reinterpret_cast<const float*>(s));
    _mm_storel_epi64(reinterpret_cast<__m128i*>(d), _mm_cvtps_ph(pixel, _MM_FROUND_TO_NEAREST_INT));
  }
}

} // {bl::PixelOps::HalfFloat}

#endif // BL_TARGET_OPT_AVX2
