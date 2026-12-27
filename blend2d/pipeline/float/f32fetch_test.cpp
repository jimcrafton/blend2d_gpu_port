// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST)

#include <blend2d/core/matrix_p.h>
#include <blend2d/core/random_p.h>
#include <blend2d/core/runtime_p.h>
#include <blend2d/pipeline/pipedefs_p.h>
#include <blend2d/pipeline/float/f32fetch_p.h>
#include <blend2d/pipeline/float/f32piperuntime_p.h>

#include <cmath>
#include <limits>

// bl::Pipeline - Float - Fetch - Tests
// ====================================

namespace bl {
namespace Tests {

using namespace Pipeline;

// A straightforward implementation of pattern fetchers that has no fast paths. Optimized fetchers must return exactly
// the same pixels, so the order of floating point operations matters here.
struct ReferenceAxis {
  int64_t size;
  int64_t period;

  ReferenceAxis(int size, uint32_t extend_mode) noexcept
    : size(size),
      period(extend_mode == BL_EXTEND_MODE_PAD ? 0 : extend_mode == BL_EXTEND_MODE_REPEAT ? size : size * 2) {}

  double normalize(double v) const noexcept {
    if (!period)
      return v > -1.0 ? bl_min(v, double(size)) : -1.0;

    double p = double(period);
    if (v >= 0.0 && v < p)
      return v;

    v -= std::floor(v / p) * p;
    return v >= 0.0 && v < p ? v : 0.0;
  }

  intptr_t index(int64_t i) const noexcept {
    if (!period)
      return intptr_t(bl_clamp<int64_t>(i, 0, size - 1));

    i %= period;
    return intptr_t(i < size ? i : period - 1 - i);
  }
};

static double reference_lerp(double a, double b, double t) noexcept {
  return t == 0.0 ? a : a * (1.0 - t) + b * t;
}

template<FormatExt kFormat>
static void reference_fetch(const FetchData::Pattern& d, bool bilinear, float out[4], int x, int y) noexcept {
  using Source = Float::SourcePixel<kFormat>;

  ReferenceAxis axis_x(d.src.size.w, d.f32.extend_x);
  ReferenceAxis axis_y(d.src.size.h, d.f32.extend_y);

  double tx = double(y) * d.f32.yx + d.f32.tx;
  double ty = double(y) * d.f32.yy + d.f32.ty;
  double px = axis_x.normalize(double(x) * d.f32.xx + tx);
  double py = axis_y.normalize(double(x) * d.f32.xy + ty);

  int64_t ix = int64_t(std::floor(px));
  int64_t iy = int64_t(std::floor(py));

  auto load = [&](int64_t pixel_x, int64_t pixel_y, float dst[4]) noexcept {
    const uint8_t* p = d.src.pixel_data + axis_y.index(pixel_y) * d.src.stride + axis_x.index(pixel_x) * intptr_t(Source::kBPP);
    Float::F32Pixel pixel;
    Float::store_f32x4(&pixel, Source::load(p));
    memcpy(dst, &pixel, 16);
  };

  if (!bilinear) {
    load(ix, iy, out);
    return;
  }

  float p[4][4];
  load(ix + 0, iy + 0, p[0]);
  load(ix + 1, iy + 0, p[1]);
  load(ix + 0, iy + 1, p[2]);
  load(ix + 1, iy + 1, p[3]);

  double wx = px - double(ix);
  double wy = py - double(iy);

  for (int c = 0; c < 4; c++) {
    double v0 = reference_lerp(double(p[0][c]), double(p[1][c]), wx);
    double v1 = reference_lerp(double(p[2][c]), double(p[3][c]), wx);
    out[c] = float(reference_lerp(v0, v1, wy));
  }
}

static bool is_same_component(float a, float b) noexcept {
  // NaNs are considered equal as their sign and payload are not defined.
  return memcmp(&a, &b, 4) == 0 || (a != a && b != b);
}

template<FormatExt kFormat>
struct PatternFetchTester {
  static constexpr int kMaxSize = 17;
  static constexpr size_t kMaxSpan = 64;
  static constexpr size_t kBPP = Float::SourcePixel<kFormat>::kBPP;

  BLRandom rnd;
  const char* format_name;
  uint8_t pixels[kMaxSize * kMaxSize * 16];
  FetchData::Pattern pattern;
  FetchFunc nearest_func;
  FetchFunc bilinear_func;

  PatternFetchTester(const char* format_name, Float::GetPipeFuncs get_pipe_funcs) noexcept
    : rnd(0x1234),
      format_name(format_name) {
    Signature signature = Signature::from_dst_format(FormatExt::kPRGB128F) | Signature::from_src_format(kFormat);
    nearest_func = get_pipe_funcs(signature | Signature::from_fetch_type(FetchType::kPatternAffineNNAny)).fetch_func;
    bilinear_func = get_pipe_funcs(signature | Signature::from_fetch_type(FetchType::kPatternAffineBIAny)).fetch_func;
  }

  uint32_t random(uint32_t n) noexcept { return rnd.next_uint32() % n; }
  double random_double(double a, double b) noexcept { return a + (b - a) * rnd.next_double(); }

  void init_source() noexcept {
    int w = int(1 + random(uint32_t(kMaxSize)));
    int h = int(1 + random(uint32_t(kMaxSize)));

    if constexpr (kFormat == FormatExt::kPRGB128F) {
      for (int i = 0; i < w * h * 4; i++) {
        float v = float(random_double(-1.0, 8.0));
        if (random(40) == 0)
          v = std::numeric_limits<float>::infinity();
        memcpy(pixels + i * 4, &v, 4);
      }
    }
    else {
      for (uint8_t& p : pixels)
        p = uint8_t(random(256));
    }

    pattern = FetchData::Pattern{};
    pattern.src.pixel_data = pixels;
    pattern.src.stride = intptr_t(size_t(w) * kBPP);
    pattern.src.size.reset(w, h);

    // Images can be stored upside down.
    if (random(4) == 0) {
      pattern.src.pixel_data += intptr_t(h - 1) * pattern.src.stride;
      pattern.src.stride = -pattern.src.stride;
    }
  }

  void verify_span(bool bilinear, int x, int y, size_t n) noexcept {
    Float::F32Pixel span[kMaxSpan + 1];
    memset(static_cast<void*>(span), 0xCD, sizeof(span));

    FetchFunc fetch_func = bilinear ? bilinear_func : nearest_func;
    fetch_func(nullptr, &pattern, span, x, y, n);

    for (size_t i = 0; i < n; i++) {
      float expected[4];
      float actual[4];
      reference_fetch<kFormat>(pattern, bilinear, expected, x + int(i), y);
      memcpy(actual, &span[i], 16);

      for (int c = 0; c < 4; c++) {
        EXPECT_TRUE(is_same_component(actual[c], expected[c]))
          .message("Pixel [%d, %d] component %d is %.9g, expected %.9g [format=%s %s size=%dx%d extend=%u,%u span=%d..%d xx=%.17g xy=%.17g yx=%.17g yy=%.17g tx=%.17g ty=%.17g]",
            x + int(i), y, c, double(actual[c]), double(expected[c]),
            format_name, bilinear ? "bilinear" : "nearest",
            pattern.src.size.w, pattern.src.size.h, unsigned(pattern.f32.extend_x), unsigned(pattern.f32.extend_y), x, x + int(n),
            pattern.f32.xx, pattern.f32.xy, pattern.f32.yx, pattern.f32.yy, pattern.f32.tx, pattern.f32.ty);
      }
    }

    // Pixels after the span must stay untouched.
    for (size_t i = 0; i < 16; i++)
      EXPECT_EQ(reinterpret_cast<const uint8_t*>(span + n)[i], 0xCDu);
  }

  void verify_random_spans(bool bilinear) noexcept {
    for (uint32_t i = 0; i < 3; i++)
      verify_span(bilinear, int(random(4000)) - 500, int(random(4000)) - 500, 1 + random(uint32_t(kMaxSpan)));
  }

  // Transformations as provided by the rendering context.
  void test_transformations(uint32_t count) noexcept {
    static const double scales[] = { 0.25, 0.5, 0.75, 1.0, 24.0 / 32.0, 32.0 / 24.0, 2.0, 4.0 };

    for (uint32_t i = 0; i < count; i++) {
      init_source();

      BLMatrix2D m = BLMatrix2D::make_identity();
      switch (random(5)) {
        case 0: m.scale(scales[random(8)], scales[random(8)]); break;
        case 1: m.scale(random_double(0.05, 9.0), random_double(0.05, 9.0)); break;
        case 2: m.scale(-random_double(0.05, 9.0), random_double(0.05, 9.0)); break;
        case 3: m.rotate(random_double(-4.0, 4.0)); break;
        case 4: m.rotate(random_double(-4.0, 4.0)); m.scale(random_double(0.1, 4.0)); break;
      }

      if (random(2))
        m.post_translate(double(random(900)), double(random(900)));
      else
        m.post_translate(random_double(-2000.0, 2000.0), random_double(-2000.0, 2000.0));

      BLExtendMode extend_mode = BLExtendMode(random(BL_EXTEND_MODE_MAX_VALUE + 1));
      bool bilinear = random(2) != 0;

      Signature signature = FetchUtils::init_pattern_f32(pattern, extend_mode, bilinear ? BL_PATTERN_QUALITY_BILINEAR : BL_PATTERN_QUALITY_NEAREST, m);
      EXPECT_FALSE(signature.has_pending_flag());
      verify_random_spans(bilinear);
    }
  }

  // Positions that are at, or very close to, boundaries of pixels, images, and periods.
  void test_boundaries(uint32_t count) noexcept {
    static const double increments[] = { 0.0, 0.25, 0.5, 1.0, 1.0 / 3.0, 3.0, -0.25, -1.0, -1.0 / 3.0, 1e-9, -1e-9 };
    static const double distances[] = { 0.0, 1e-300, 1e-17, 1e-15, 1e-12, 1e-6, 0.5 };

    for (uint32_t i = 0; i < count; i++) {
      init_source();

      auto boundary = [&](int size) noexcept {
        double d = distances[random(7)];
        return double(int(random(9)) - 4) * double(size) + double(int(random(3)) - 1) + (random(2) ? d : -d);
      };

      pattern.f32.extend_x = random(3);
      pattern.f32.extend_y = random(3);
      pattern.f32.xx = increments[random(11)];
      pattern.f32.xy = random(2) ? 0.0 : increments[random(11)];
      pattern.f32.yx = random(2) ? 0.0 : increments[random(11)];
      pattern.f32.yy = increments[random(11)];
      pattern.f32.tx = boundary(pattern.src.size.w);
      pattern.f32.ty = boundary(pattern.src.size.h);

      bool bilinear = random(2) != 0;
      verify_span(bilinear, 0, 0, kMaxSpan);
      verify_random_spans(bilinear);
    }
  }

  void test() noexcept {
    INFO("  Source format %s", format_name);
    test_transformations(4000);
    test_boundaries(4000);
  }
};

static void test_pattern_fetchers(Float::GetPipeFuncs get_pipe_funcs) noexcept {
  PatternFetchTester<FormatExt::kPRGB32>("PRGB32", get_pipe_funcs).test();
  PatternFetchTester<FormatExt::kXRGB32>("XRGB32", get_pipe_funcs).test();
  PatternFetchTester<FormatExt::kA8>("A8", get_pipe_funcs).test();
  PatternFetchTester<FormatExt::kPRGB128F>("PRGB128F", get_pipe_funcs).test();
}

UNIT(pipeline_float_fetch_pattern, BL_TEST_GROUP_RENDERING_UTILITIES) {
  INFO("Testing pattern fetchers of floating point targets");
  test_pattern_fetchers(Float::get_pipe_funcs);

#ifdef BL_BUILD_OPT_AVX2
  if (bl_runtime_has_avx2(&bl_runtime_context)) {
    INFO("Testing pattern fetchers of floating point targets [AVX2]");
    test_pattern_fetchers(Float::get_pipe_funcs_avx2);
  }
#endif
}

} // {Tests}
} // {bl}

#endif // BL_TEST
