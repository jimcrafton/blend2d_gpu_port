// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST)

#include <blend2d/core/gradient.h>
#include <blend2d/core/matrix_p.h>
#include <blend2d/core/random_p.h>
#include <blend2d/core/runtime_p.h>
#include <blend2d/pipeline/pipedefs_p.h>
#include <blend2d/pipeline/float/f32pixel_p.h>
#include <blend2d/pipeline/float/f32piperuntime_p.h>
#include <blend2d/support/bitops_p.h>

#include <limits>

// bl::Pipeline - Float - PipeFuncs - Tests
// ========================================

namespace bl {
namespace Tests {

using namespace Pipeline;

#ifdef BL_BUILD_OPT_AVX2

// Runs the same fill by two implementations of the same pipeline and verifies that both produce the same pixels.
class PipeFuncsComparator {
public:
  static constexpr uint32_t kMaxWidth = 150;
  static constexpr uint32_t kMaxHeight = 3;
  static constexpr uint32_t kMaxImageSize = 160;
  static constexpr uint32_t kMaxStops = 6;

  // One more pixel at the end of each scanline, which must stay untouched.
  static constexpr uint32_t kDstWidth = kMaxWidth + 1;
  // Pixels are stored at an address that is only aligned to 4 bytes.
  static constexpr uint32_t kDstMisalignment = 1;
  static constexpr uint32_t kDstFloatCount = kDstWidth * kMaxHeight * 4 + kDstMisalignment;

  // The rasterizer can write a cell that follows the last pixel.
  static constexpr uint32_t kCellsPerLine = kMaxWidth + 1;
  static constexpr uint32_t kBitWordsPerLine = 3;

  static constexpr uint32_t kMaxCommandsPerLine = 8;

  // Range of values stored in pixels.
  enum class Values : uint32_t { kNormal, kHDR, kSpecial, kCount };

  enum class Source : uint32_t { kSolid, kLinear, kRadial, kConic, kBlit, kAligned, kNearest, kBilinear, kCount };

  struct FillBuffers {
    float dst[kDstFloatCount];
    BLBitWord bits[kBitWordsPerLine * kMaxHeight];
    uint32_t cells[kCellsPerLine * kMaxHeight];
    MaskCommand commands[(kMaxCommandsPerLine + 1) * kMaxHeight];
  };

  BLRandom rnd;
  Float::GetPipeFuncs get_funcs_a;
  Float::GetPipeFuncs get_funcs_b;

  FetchData fetch_data;
  BLGradientStop stops[kMaxStops];
  BLRgba stop_colors[kMaxStops];
  uint8_t image[kMaxImageSize * kMaxHeight * 16];
  uint8_t masks[kMaxWidth * kMaxHeight];

  FillBuffers initial;
  FillBuffers a;
  FillBuffers b;

  PipeFuncsComparator(Float::GetPipeFuncs get_funcs_a, Float::GetPipeFuncs get_funcs_b) noexcept
    : rnd(0x9876),
      get_funcs_a(get_funcs_a),
      get_funcs_b(get_funcs_b) {}

  uint32_t random(uint32_t n) noexcept { return rnd.next_uint32() % n; }
  double random_double(double min, double max) noexcept { return min + (max - min) * rnd.next_double(); }

  // Returns a value in [0, 1] range, both ends are likely.
  float random_unit() noexcept {
    uint32_t r = random(8);
    return r == 0 ? 0.0f : r == 1 ? 1.0f : float(rnd.next_double());
  }

  void random_pixel(float out[4], Values values) noexcept {
    static const float special[] = {
      0.0f, -0.0f, 1.0f, -1.0f, 1e-40f, 1e-30f, 1e30f,
      std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()
    };

    float alpha = random_unit();
    out[3] = alpha;

    for (uint32_t i = 0; i < 3; i++)
      out[i] = values == Values::kNormal ? random_unit() * alpha : float(random_double(-1.0, 8.0));

    if (values == Values::kSpecial && random(3) == 0)
      out[random(4)] = special[random(BL_ARRAY_SIZE(special))];
  }

  BLMatrix2D random_matrix() noexcept {
    BLMatrix2D m = BLMatrix2D::make_identity();
    if (random(2))
      m.rotate(random_double(-4.0, 4.0));
    m.scale(random_double(0.2, 4.0), random_double(0.2, 4.0));
    m.post_translate(random_double(-100.0, 200.0), random_double(-20.0, 20.0));
    return m;
  }

  // Initializes `fetch_data` and returns a signature that only describes the source.
  Signature init_source(Source source, FormatExt format, Values values) noexcept {
    fetch_data = FetchData{};

    switch (source) {
      case Source::kSolid: {
        random_pixel(fetch_data.solid.prgb128f, values);
        return Signature::from_src_format(FormatExt::kPRGB128F) | Signature::from_fetch_type(FetchType::kSolid);
      }

      case Source::kLinear:
      case Source::kRadial:
      case Source::kConic:
        return init_gradient(source, values);

      default:
        return init_pattern(source, format, values);
    }
  }

  Signature init_gradient(Source source, Values values) noexcept {
    // Stops must be sorted, some of them have the same offset.
    size_t stop_count = 1 + random(kMaxStops);
    double offset = random(2) ? 0.0 : random_double(0.0, 0.3);

    for (size_t i = 0; i < stop_count; i++) {
      stops[i] = BLGradientStop(offset, BLRgba64((uint64_t(rnd.next_uint32()) << 32) | rnd.next_uint32()));
      stop_colors[i] = BLRgba(float(random_double(-1.0, 8.0)), float(random_double(0.0, 1.0)), float(random_double(0.0, 100.0)), random_unit());
      if (random(4))
        offset = bl_min(offset + random_double(0.0, 0.5), 1.0);
    }

    BLExtendMode extend_mode = BLExtendMode(random(3));
    const BLRgba* colors = values == Values::kNormal ? nullptr : stop_colors;

    BLGradientType type;
    BLLinearGradientValues linear;
    BLRadialGradientValues radial;
    BLConicGradientValues conic;
    const void* gradient_values;

    if (source == Source::kLinear) {
      type = BL_GRADIENT_TYPE_LINEAR;
      linear = BLLinearGradientValues(random_double(0.0, 150.0), random_double(0.0, 9.0), random_double(0.0, 150.0), random_double(0.0, 9.0));
      gradient_values = &linear;
    }
    else if (source == Source::kRadial) {
      // The focal circle can be both inside and outside of the outer circle.
      type = BL_GRADIENT_TYPE_RADIAL;
      double x = random_double(0.0, 150.0);
      double y = random_double(-20.0, 20.0);
      double r = random_double(5.0, 100.0);
      double d = random(4) ? r * 0.6 : r * 1.5;
      radial = BLRadialGradientValues(x, y, x + random_double(-d, d), y + random_double(-d, d), r, random(2) ? 0.0 : random_double(0.0, r * 1.2));
      gradient_values = &radial;
    }
    else {
      type = BL_GRADIENT_TYPE_CONIC;
      conic = BLConicGradientValues(random_double(0.0, 150.0), random_double(-5.0, 5.0), random_double(-7.0, 7.0), double(1 + random(4)));
      gradient_values = &conic;
    }

    Signature signature = FetchUtils::init_gradient_f32(fetch_data.gradient, type, extend_mode, gradient_values, stops, colors, stop_count, random_matrix());
    return signature | Signature::from_src_format(FormatExt::kPRGB128F);
  }

  Signature init_pattern(Source source, FormatExt format, Values values) noexcept {
    uint32_t bpp = format == FormatExt::kPRGB128F ? 16u : format == FormatExt::kA8 ? 1u : 4u;

    // Blits only fetch pixels that are inside of the image.
    uint32_t w = source == Source::kBlit ? kMaxImageSize : 1u + random(kMaxImageSize);
    uint32_t h = source == Source::kBlit ? kMaxHeight : 1u + random(kMaxHeight);

    if (format == FormatExt::kPRGB128F) {
      for (uint32_t i = 0; i < w * h; i++) {
        float pixel[4];
        random_pixel(pixel, values);
        memcpy(image + i * 16u, pixel, 16);
      }
    }
    else {
      for (uint32_t i = 0; i < w * h * bpp; i++)
        image[i] = uint8_t(random(6) == 0 ? 255u : random(256));
    }

    FetchData::Pattern& d = fetch_data.pattern;
    d.src.pixel_data = image;
    d.src.stride = intptr_t(w * bpp);
    d.src.size.reset(int(w), int(h));

    Signature signature = Signature::from_src_format(format);
    if (source == Source::kBlit)
      return signature | Signature::from_fetch_type(FetchType::kPatternAlignedBlit);

    if (source == Source::kAligned) {
      // Translations that are close to zero are important as only pixels inside of the image are fetched together.
      d.f32.extend_x = random(3);
      d.f32.extend_y = random(3);
      d.f32.tx = double(int(random(10)) - 5) * (random(2) ? 1.0 : 50.0);
      d.f32.ty = double(int(random(10)) - 5);
      return signature | Signature::from_fetch_type(FetchType::kPatternAlignedPad);
    }

    BLPatternQuality quality = source == Source::kBilinear ? BL_PATTERN_QUALITY_BILINEAR : BL_PATTERN_QUALITY_NEAREST;
    return signature | FetchUtils::init_pattern_f32(d, BLExtendMode(random(BL_EXTEND_MODE_MAX_VALUE + 1)), quality, random_matrix());
  }

  void init_mask_commands(uint32_t x0, uint32_t x1, uint32_t y1, bool is_8bpc) noexcept {
    for (uint8_t& m : masks)
      m = uint8_t(random(4) == 0 ? 255u : random(4) == 0 ? 0u : random(256));

    // Use either a single line that is repeated or lines that are all different.
    uint32_t repeat_count = random(2) ? y1 : 1u;
    MaskCommand* cmd = initial.commands;

    for (uint32_t y = 0; y < y1; y += repeat_count) {
      uint32_t x = x0;
      for (uint32_t i = 0; i < kMaxCommandsPerLine && x < x1; i++) {
        uint32_t end = bl_min(x + 1u + random(100), x1);
        const uint8_t* mask_data = masks + y * kMaxWidth + x;
        switch (random(is_8bpc ? 4 : 3)) {
          case 0: break;
          case 1: {
            if (is_8bpc)
              (cmd++)->init_cmask_a8(x, end, random(4) == 0 ? 255u : random(256));
            else
              (cmd++)->init_cmask_f32(x, end, random_unit());
            break;
          }
          case 2: (cmd++)->init_vmask_a8_without_ga(x, end, mask_data, intptr_t(kMaxWidth)); break;
          case 3: (cmd++)->init_vmask_a8_with_ga(x, end, mask_data, intptr_t(kMaxWidth)); break;
        }
        x = end;
      }
      (cmd++)->init_repeat(repeat_count);
    }
  }

  void init_cells(uint32_t x1, uint32_t y1) noexcept {
    constexpr int kFullCoverage = 1 << (A8Info::kShift * 2u + 1u);
    memset(initial.bits, 0, sizeof(initial.bits));
    memset(initial.cells, 0, sizeof(initial.cells));

    for (uint32_t y = 0; y < y1; y++) {
      BLBitWord* bits = initial.bits + y * kBitWordsPerLine;
      uint32_t* cells = initial.cells + y * kCellsPerLine;

      // Each bit marks a group of cells, there is one more cell after the last one.
      uint32_t density = 1u + random(4);
      for (uint32_t i = 0; i * BL_PIPE_PIXELS_PER_ONE_BIT < x1; i++) {
        if (random(4) >= density)
          continue;

        PrivateBitWordOps::bit_array_set_bit(bits, i);
        uint32_t cell_start = i * BL_PIPE_PIXELS_PER_ONE_BIT;
        uint32_t cell_end = bl_min<uint32_t>(cell_start + BL_PIPE_PIXELS_PER_ONE_BIT, x1);
        for (uint32_t x = cell_start; x <= cell_end; x++)
          cells[x] = random(2) ? uint32_t(int(random(uint32_t(kFullCoverage) * 2u)) - kFullCoverage) : 0u;
      }
    }
  }

  static uint32_t bpp_of(FormatExt format) noexcept {
    return format == FormatExt::kPRGB128F ? 16u : format == FormatExt::kA8 ? 1u : 4u;
  }

  static void run(FillBuffers& buffers, const Float::PipeFuncs& funcs, FormatExt dst_format, FillType fill_type, const BLBoxI& box, PipeValue32 alpha, uint32_t fill_rule, const FetchData& fetch_data) noexcept {
    ContextData ctx_data{};
    ctx_data.dst.pixel_data = buffers.dst + kDstMisalignment;
    ctx_data.dst.stride = intptr_t(kDstWidth * bpp_of(dst_format));
    ctx_data.dst.size.reset(int(kDstWidth), int(kMaxHeight));
    ctx_data.dst.format = uint32_t(dst_format);
    ctx_data.fetch_func = funcs.fetch_func;

    FillData fill_data;
    fill_data.reset();

    if (fill_type == FillType::kMask)
      fill_data.mask.mask_command_data = buffers.commands;

    if (fill_type == FillType::kAnalytic)
      fill_data.init_analytic(0, fill_rule, buffers.bits, kBitWordsPerLine * sizeof(BLBitWord), buffers.cells, kCellsPerLine * sizeof(uint32_t));

    fill_data.common.box = box;
    fill_data.common.alpha = alpha;
    funcs.fill_func(&ctx_data, &fill_data, &fetch_data);
  }

  void compare(FormatExt dst_format, CompOpExt comp_op, FillType fill_type, Source source, FormatExt format, Values values) noexcept {
    bool is_8bpc = dst_format != FormatExt::kPRGB128F;
    Signature signature = init_source(source, format, values);
    EXPECT_FALSE(signature.has_pending_flag());

    signature |= Signature::from_dst_format(dst_format) | Signature::from_comp_op(comp_op) | Signature::from_fill_type(fill_type);
    Float::PipeFuncs funcs_a = get_funcs_a(signature);
    Float::PipeFuncs funcs_b = get_funcs_b(signature);

    EXPECT_NE(funcs_a.fill_func, nullptr);
    EXPECT_NE(funcs_a.fetch_func, nullptr);
    EXPECT_NE(funcs_b.fill_func, nullptr);
    EXPECT_NE(funcs_b.fetch_func, nullptr);

    // Short spans are the most interesting ones, but spans that are longer than `kMaxSpanSize` must be tested as well.
    uint32_t w = 1u + random(random(2) ? 9u : kMaxWidth);
    uint32_t x0 = fill_type == FillType::kAnalytic ? 0u : random(kMaxWidth - w + 1u);
    uint32_t h = 1u + random(kMaxHeight);

    initial.dst[0] = 0.0f;
    if (is_8bpc) {
      memset(initial.dst, 0, sizeof(initial.dst));
      uint8_t* bytes = reinterpret_cast<uint8_t*>(initial.dst + kDstMisalignment);
      for (uint32_t i = 0; i < kDstWidth * kMaxHeight * bpp_of(dst_format); i++)
        bytes[i] = uint8_t(random(256));
    }
    else {
      for (uint32_t i = 0; i < kDstWidth * kMaxHeight; i++)
        random_pixel(initial.dst + kDstMisalignment + i * 4u, values);
    }

    if (fill_type == FillType::kMask)
      init_mask_commands(x0, x0 + w, h, is_8bpc);

    if (fill_type == FillType::kAnalytic)
      init_cells(w, h);

    memcpy(static_cast<void*>(&a), static_cast<const void*>(&initial), sizeof(initial));
    memcpy(static_cast<void*>(&b), static_cast<const void*>(&initial), sizeof(initial));

    BLBoxI box(int(x0), 0, int(x0 + w), int(h));
    PipeValue32 alpha;
    if (is_8bpc)
      alpha.u = random(4) == 0 ? 255u : random(256);
    else
      alpha.f = random_unit();
    uint32_t fill_rule = random(2) ? BL_FILL_RULE_NON_ZERO : BL_FILL_RULE_EVEN_ODD;

    run(a, funcs_a, dst_format, fill_type, box, alpha, fill_rule, fetch_data);
    run(b, funcs_b, dst_format, fill_type, box, alpha, fill_rule, fetch_data);

    if (is_8bpc) {
      EXPECT_EQ(memcmp(a.dst, b.dst, sizeof(a.dst)), 0)
        .message("Output is different [dst_format=%u comp_op=%u fill_type=%u source=%u values=%u box=%u..%u alpha=%u]",
          unsigned(dst_format), unsigned(comp_op), unsigned(fill_type), unsigned(source), unsigned(values), x0, x0 + w, alpha.u);
    }

    for (uint32_t i = 0; i < kDstFloatCount && !is_8bpc; i++) {
      // NaNs are considered equal as their sign and payload are not defined.
      bool is_same = memcmp(&a.dst[i], &b.dst[i], 4) == 0 || (a.dst[i] != a.dst[i] && b.dst[i] != b.dst[i]);
      if (!is_same) {
        uint32_t component = i - kDstMisalignment;
        uint32_t pixel = component / 4u;
        EXPECT_TRUE(is_same)
          .message("Pixel [%u, %u] component %u is %.9g, expected %.9g [comp_op=%u fill_type=%u source=%u format=%u values=%u box=%u..%u alpha=%.9g]",
            pixel % kDstWidth, pixel / kDstWidth, component % 4u, double(b.dst[i]), double(a.dst[i]),
            unsigned(comp_op), unsigned(fill_type), unsigned(source), unsigned(format), unsigned(values), x0, x0 + w, double(alpha.f));
      }
    }

    // Everything that was not filled must stay untouched.
    for (uint32_t i = 0; i < kDstWidth * kMaxHeight; i++) {
      uint32_t x = i % kDstWidth;
      uint32_t y = i / kDstWidth;
      if (x < x0 || x >= x0 + w || y >= h) {
        uint32_t bpp = bpp_of(dst_format);
        const uint8_t* pixel = reinterpret_cast<const uint8_t*>(b.dst + kDstMisalignment) + i * bpp;
        EXPECT_EQ(memcmp(pixel, reinterpret_cast<const uint8_t*>(initial.dst + kDstMisalignment) + i * bpp, bpp), 0)
          .message("Pixel [%u, %u] is outside of the box %u..%u, but it was changed", x, y, x0, x0 + w);
      }
    }

    // Shadow bits and cells must be zeroed.
    if (fill_type == FillType::kAnalytic) {
      for (BLBitWord bits : b.bits)
        EXPECT_EQ(bits, 0u);
      for (uint32_t cell : b.cells)
        EXPECT_EQ(cell, 0u);
    }
  }

  // Verifies that both implementations provide the same pipelines.
  void test_signatures() noexcept {
    for (uint32_t formats = 0; formats < 256; formats++) {
      FormatExt dst_format = FormatExt(formats >> 4);
      FormatExt src_format = FormatExt(formats & 15u);

      for (uint32_t comp_op = 0; comp_op < kCompOpExtCount; comp_op++) {
        for (uint32_t fill_type = 0; fill_type <= uint32_t(FillType::_kMaxValue); fill_type++) {
          for (uint32_t fetch_type = 0; fetch_type <= uint32_t(FetchType::_kMaxValue); fetch_type++) {
            Signature signature =
              Signature::from_dst_format(dst_format) |
              Signature::from_src_format(src_format) |
              Signature::from_comp_op(CompOpExt(comp_op)) |
              Signature::from_fill_type(FillType(fill_type)) |
              Signature::from_fetch_type(FetchType(fetch_type));

            Float::PipeFuncs funcs_a = get_funcs_a(signature);
            Float::PipeFuncs funcs_b = get_funcs_b(signature);
            EXPECT_EQ(funcs_a.fill_func == nullptr, funcs_b.fill_func == nullptr);
            EXPECT_EQ(funcs_a.fetch_func == nullptr, funcs_b.fetch_func == nullptr);

            // Either the target or the source must be floating point.
            if (dst_format != FormatExt::kPRGB128F && src_format != FormatExt::kPRGB128F)
              EXPECT_EQ(funcs_b.fill_func, nullptr);
          }
        }
      }
    }
  }

  void test_pipelines(FormatExt dst_format, uint32_t count) noexcept {
    static const FormatExt formats[] = { FormatExt::kPRGB128F, FormatExt::kPRGB32, FormatExt::kXRGB32, FormatExt::kA8 };
    bool is_8bpc = dst_format != FormatExt::kPRGB128F;

    for (uint32_t op = 0; op <= BL_COMP_OP_MAX_VALUE; op++) {
      // These are always simplified to a different operator.
      if (op == BL_COMP_OP_DST_COPY || op == BL_COMP_OP_CLEAR)
        continue;

      for (uint32_t fill_type = uint32_t(FillType::kBoxA); fill_type <= uint32_t(FillType::kAnalytic); fill_type++) {
        for (uint32_t source = 0; source < uint32_t(Source::kCount); source++) {
          // 8-bit targets only use these pipelines if the source is floating point.
          uint32_t format_count = source >= uint32_t(Source::kBlit) && !is_8bpc ? uint32_t(BL_ARRAY_SIZE(formats)) : 1u;
          for (uint32_t format = 0; format < format_count; format++) {
            for (uint32_t i = 0; i < count; i++) {
              compare(dst_format, CompOpExt(op), FillType(fill_type), Source(source), formats[format], Values(i % uint32_t(Values::kCount)));
            }
          }
        }
      }
    }
  }
};

UNIT(pipeline_float_pipe_funcs, BL_TEST_GROUP_RENDERING_UTILITIES) {
  if (!bl_runtime_has_avx2(&bl_runtime_context)) {
    INFO("AVX2 is not available, floating point pipelines have only one implementation");
    return;
  }

  INFO("Testing whether AVX2 pipelines are used by the runtime");
  EXPECT_TRUE(PipeFloatRuntime::_global->_get_pipe_funcs == Float::get_pipe_funcs_avx2);

  PipeFuncsComparator comparator(Float::get_pipe_funcs, Float::get_pipe_funcs_avx2);

  INFO("Testing whether AVX2 implements the same floating point pipelines");
  comparator.test_signatures();

  INFO("Testing whether AVX2 floating point pipelines have the same output");
  comparator.test_pipelines(FormatExt::kPRGB128F, 60);

  INFO("Testing whether AVX2 floating point pipelines that draw into 8-bit targets have the same output");
  comparator.test_pipelines(FormatExt::kPRGB32, 60);
  comparator.test_pipelines(FormatExt::kXRGB32, 60);
  comparator.test_pipelines(FormatExt::kA8, 60);
}

#endif // BL_BUILD_OPT_AVX2

} // {Tests}
} // {bl}

#endif // BL_TEST
