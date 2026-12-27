// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIXELOPS_HALFFLOAT_P_H_INCLUDED
#define BLEND2D_PIXELOPS_HALFFLOAT_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>

//! \cond INTERNAL
//! \addtogroup blend2d_internal
//! \{

namespace bl::PixelOps::HalfFloat {

//! Converts bits of a 32-bit float to bits of a 16-bit float, rounds to nearest, ties to even.
//!
//! Finite values that round beyond the range of a 16-bit float (65520 and greater) become infinity. The result is always
//! the same as the result of F16C instructions, including the payload of NaNs, which are always quiet.
static BL_INLINE uint16_t half_from_f32_bits(uint32_t bits) noexcept {
  uint32_t sign = (bits >> 16) & 0x8000u;
  uint32_t x = bits & 0x7FFFFFFFu;

  // Infinity and NaN.
  if (x >= 0x7F800000u)
    return uint16_t(sign | 0x7C00u | (x > 0x7F800000u ? 0x0200u | ((x >> 13) & 0x03FFu) : 0u));

  // Overflow - 65520 is in the middle of 65504, which is the greatest finite value, and 65536, which is even.
  if (x >= 0x477FF000u)
    return uint16_t(sign | 0x7C00u);

  // Normal numbers, a carry out of the mantissa correctly increments the exponent.
  if (x >= 0x38800000u) {
    x -= uint32_t(127 - 15) << 23;
    return uint16_t(sign | ((x + 0x0FFFu + ((x >> 13) & 1u)) >> 13));
  }

  // Zero and everything that is less than a half of the smallest subnormal number.
  if (x < 0x33000000u)
    return uint16_t(sign);

  // Subnormal numbers.
  uint32_t shift = 126u - (x >> 23);
  uint32_t mantissa = (x & 0x007FFFFFu) | 0x00800000u;
  uint32_t result = mantissa >> shift;
  uint32_t remainder = mantissa & ((1u << shift) - 1u);
  uint32_t half = 1u << (shift - 1u);

  result += uint32_t(remainder > half || (remainder == half && (result & 1u) != 0u));
  return uint16_t(sign | result);
}

//! Converts pixels that have four 32-bit float components to pixels that have four 16-bit float components.
//!
//! \note Neither `dst` nor `src` have to be aligned.
BL_HIDDEN void BL_CDECL convert_rgba16f_from_rgba32f(void* dst, const void* src, size_t pixel_count) noexcept;

#ifdef BL_BUILD_OPT_AVX2
//! \note Requires F16C, which is not implied by AVX2, see \ref BLRuntimeOptimizationInfo::has_f16c().
BL_HIDDEN void BL_CDECL convert_rgba16f_from_rgba32f_avx2(void* dst, const void* src, size_t pixel_count) noexcept;
#endif

} // {bl::PixelOps::HalfFloat}

//! \}
//! \endcond

#endif // BLEND2D_PIXELOPS_HALFFLOAT_P_H_INCLUDED
