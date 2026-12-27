// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST)

#include <blend2d/core/runtime_p.h>
#include <blend2d/pixelops/funcs_p.h>
#include <blend2d/pixelops/halffloat_p.h>

#include <cmath>

// bl::PixelOps - HalfFloat - Tests
// ================================

namespace bl {
namespace Tests {

typedef void (BL_CDECL* HalfFromFloatFunc)(void* dst, const void* src, size_t pixel_count) noexcept;

static uint32_t bits_from_f32(float x) noexcept { uint32_t u; memcpy(&u, &x, 4); return u; }
static float f32_from_bits(uint32_t u) noexcept { float x; memcpy(&x, &u, 4); return x; }

// Converts a finite 16-bit float to a 32-bit float, which is always exact.
static float f32_from_half(uint32_t h) noexcept {
  int exponent = int((h >> 10) & 0x1Fu);
  int mantissa = int(h & 0x3FFu);

  float x = exponent ? std::ldexp(float(mantissa + 1024), exponent - 25) : std::ldexp(float(mantissa), -24);
  return (h & 0x8000u) ? -x : x;
}

// Collects values and their expected results, which are then converted together.
struct HalfFloatVerifier {
  static constexpr size_t kPixelCount = 512;
  static constexpr size_t kCapacity = kPixelCount * 4u;

  HalfFromFloatFunc func;
  size_t size = 0;
  uint32_t src[kCapacity] {};
  uint16_t expected[kCapacity] {};

  explicit HalfFloatVerifier(HalfFromFloatFunc func) noexcept : func(func) {}

  void add(uint32_t f32_bits, uint32_t expected_half) noexcept {
    src[size] = f32_bits;
    expected[size] = uint16_t(expected_half);
    if (++size == kCapacity)
      flush();
  }

  // Adds a value having both signs.
  void add_both(float value, uint32_t expected_half) noexcept {
    add(bits_from_f32(value), expected_half);
    add(bits_from_f32(value) | 0x80000000u, expected_half | 0x8000u);
  }

  void flush() noexcept {
    uint16_t dst[kCapacity];
    func(dst, src, (size + 3u) / 4u);
    for (size_t i = 0; i < size; i++)
      EXPECT_EQ(dst[i], expected[i]).message("Float 0x%08X converted to half 0x%04X, expected 0x%04X", src[i], dst[i], expected[i]);
    size = 0;
  }
};

static void test_half_from_f32(HalfFromFloatFunc func) noexcept {
  HalfFloatVerifier v(func);

  INFO("  All 16-bit values");
  for (uint32_t h = 0; h < 0x10000u; h++) {
    bool is_finite = (h & 0x7C00u) != 0x7C00u;
    if (is_finite)
      v.add(bits_from_f32(f32_from_half(h)), h);
    else if ((h & 0x3FFu) == 0)
      v.add(((h & 0x8000u) << 16) | 0x7F800000u, h);
    else
      v.add(((h & 0x8000u) << 16) | 0x7F800000u | ((h & 0x3FFu) << 13), h | 0x0200u); // Signaling NaN becomes quiet.
  }

  INFO("  Rounding at and next to the middle of each two neighbors");
  for (uint32_t h = 0; h < 0x7C00u; h++) {
    // The last iteration uses 65536, which would follow the greatest finite value and is represented by infinity.
    float a = f32_from_half(h);
    float b = h == 0x7BFFu ? 65536.0f : f32_from_half(h + 1u);
    float mid = a + (b - a) * 0.5f;

    v.add_both(std::nextafter(a, b), h);
    v.add_both(std::nextafter(mid, a), h);
    v.add_both(mid, h + (h & 1u));
    v.add_both(std::nextafter(mid, b), h + 1u);
    v.add_both(std::nextafter(b, a), h + 1u);
  }

  INFO("  Limits");
  v.add_both(0.0f, 0x0000u);
  v.add_both(f32_from_bits(0x00000001u), 0x0000u);
  v.add_both(f32_from_bits(0x007FFFFFu), 0x0000u);
  v.add_both(f32_from_bits(0x32FFFFFFu), 0x0000u);  // Below 2^-25.
  v.add_both(f32_from_bits(0x33000000u), 0x0000u);  // 2^-25 is a half of the smallest subnormal, ties to even.
  v.add_both(f32_from_bits(0x33000001u), 0x0001u);
  v.add_both(f32_from_bits(0x387FFFFFu), 0x0400u);  // Rounds up to the smallest normal number.
  v.add_both(1.0f, 0x3C00u);
  v.add_both(65504.0f, 0x7BFFu);
  v.add_both(f32_from_bits(0x477FEFFFu), 0x7BFFu);  // Below 65520.
  v.add_both(65520.0f, 0x7C00u);
  v.add_both(131072.0f, 0x7C00u);
  v.add_both(1e20f, 0x7C00u);
  v.add_both(f32_from_bits(0x7F7FFFFFu), 0x7C00u);  // FLT_MAX.
  v.add_both(f32_from_bits(0x7F800000u), 0x7C00u);
  v.add_both(f32_from_bits(0x7F800001u), 0x7E00u);  // Payload is lost, but it must stay NaN.
  v.add_both(f32_from_bits(0x7FFFFFFFu), 0x7FFFu);
  v.flush();

  INFO("  Pixel counts and unaligned data");
  for (size_t n = 0; n <= 19; n++) {
    for (size_t offset = 0; offset < 4; offset++) {
      uint8_t src[20 * 16 + 4];
      uint8_t dst[20 * 8 + 4];

      for (size_t i = 0; i < n * 4u; i++) {
        float x = float(i);
        memcpy(src + offset + i * 4u, &x, 4);
      }

      memset(dst, 0xCD, sizeof(dst));
      func(dst + offset, src + offset, n);

      for (size_t i = 0; i < n * 4u; i++) {
        uint16_t h;
        memcpy(&h, dst + offset + i * 2u, 2);
        EXPECT_EQ(f32_from_half(h), float(i));
      }

      for (size_t i = 0; i < sizeof(dst); i++) {
        if (i < offset || i >= offset + n * 8u) {
          EXPECT_EQ(dst[i], 0xCDu);
        }
      }
    }
  }
}

UNIT(pixelops_half_float, BL_TEST_GROUP_IMAGE_PIXEL_OPS) {
  using namespace PixelOps;

  INFO("Testing conversion to 16-bit floats [portable]");
  test_half_from_f32(HalfFloat::convert_rgba16f_from_rgba32f);

  HalfFromFloatFunc expected_func = HalfFloat::convert_rgba16f_from_rgba32f;

#ifdef BL_BUILD_OPT_AVX2
  if (bl_runtime_has_avx2(&bl_runtime_context) && bl_runtime_context.optimization_info.has_f16c()) {
    expected_func = HalfFloat::convert_rgba16f_from_rgba32f_avx2;

    INFO("Testing conversion to 16-bit floats [F16C]");
    test_half_from_f32(HalfFloat::convert_rgba16f_from_rgba32f_avx2);

    // Not all bit patterns are tested to make the test fast, 251 is a prime.
    INFO("Testing that both implementations give the same results");
    constexpr size_t kPixelCount = 256;
    constexpr size_t kCount = kPixelCount * 4u;

    uint64_t bits = 0;
    while (bits <= 0xFFFFFFFFu) {
      uint32_t src[kCount];
      uint16_t a[kCount];
      uint16_t b[kCount];

      for (size_t i = 0; i < kCount; i++, bits += 251u)
        src[i] = uint32_t(bits & 0xFFFFFFFFu);

      HalfFloat::convert_rgba16f_from_rgba32f(a, src, kPixelCount);
      HalfFloat::convert_rgba16f_from_rgba32f_avx2(b, src, kPixelCount);
      EXPECT_EQ(memcmp(a, b, sizeof(a)), 0).message("Results differ in a block starting with 0x%08X", src[0]);
    }
  }
  else {
    INFO("F16C is not available, only the portable implementation was tested");
  }
#endif

  EXPECT_TRUE(funcs.convert_rgba16f_from_rgba32f == expected_func);
}

} // {Tests}
} // {bl}

#endif // BL_TEST
