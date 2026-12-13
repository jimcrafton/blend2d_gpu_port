// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/core/context.h>
#include <blend2d/core/gradient.h>
#include <blend2d/core/image.h>
#include <blend2d/core/path.h>
#include <blend2d/core/pattern.h>
#include <blend2d/d3d12/d3d12device_p.h>

#include <math.h>

// Blend modes after PLUS (Task 6.12, docs/design-proposal-blend-modes.md): the D3D12 context against the CPU context.

namespace bl {
namespace Tests {

// bl::Tests - D3D12 Composition - Utilities
// =========================================

static constexpr uint32_t kBlendFirst = BL_COMP_OP_MINUS;
static constexpr uint32_t kBlendLast = BL_COMP_OP_EXCLUSION;
static constexpr uint32_t kBlendCount = kBlendLast - kBlendFirst + 1u;

static const char* blend_op_name(uint32_t op) noexcept {
  static const char* const names[kBlendCount] = {
    "MINUS", "MODULATE", "MULTIPLY", "SCREEN", "OVERLAY", "DARKEN", "LIGHTEN", "COLOR_DODGE", "COLOR_BURN",
    "LINEAR_BURN", "LINEAR_LIGHT", "PIN_LIGHT", "HARD_LIGHT", "SOFT_LIGHT", "DIFFERENCE", "EXCLUSION"
  };
  return op >= kBlendFirst && op <= kBlendLast ? names[op - kBlendFirst] : "?";
}

// The operators the CPU computes in float (division, square root): GPU division and square root are not correctly
// rounded, a result on a rounding boundary can come out one level apart.
static bool blend_op_is_float(uint32_t op) noexcept {
  return op == BL_COMP_OP_COLOR_DODGE || op == BL_COMP_OP_COLOR_BURN || op == BL_COMP_OP_SOFT_LIGHT;
}

// Limit of the exact table test (integer coverage, so both rasterizers give the same mask): the integer operators
// must give identical bytes.
static uint32_t blend_exact_limit(uint32_t op) noexcept {
  return blend_op_is_float(op) ? 1u : 0u;
}

static uint32_t blend_hash(uint32_t x, uint32_t y, uint32_t seed) noexcept {
  uint32_t v = (x * 0x9E3779B1u) ^ (y * 0x85EBCA77u) ^ (seed * 0xC2B2AE3Du);
  v ^= v >> 15;
  v *= 0x2C1B3C6Du;
  v ^= v >> 12;
  v *= 0x297A2D39u;
  v ^= v >> 15;
  return v;
}

// Corner values: 8 alphas with 5 color patterns each (0, 1, a/2, a-1, a in rotating channels).
static constexpr uint32_t kSpecialCount = 40;

static uint32_t blend_special_pixel(uint32_t i, bool opaque) noexcept {
  static const uint32_t alphas[8] = { 0u, 1u, 2u, 127u, 128u, 129u, 254u, 255u };
  const uint32_t a = opaque ? 255u : alphas[i / 5u];
  const uint32_t ref = opaque ? alphas[i / 5u] : a;
  const uint32_t vals[5] = { 0u, ref ? 1u : 0u, ref / 2u, ref ? ref - 1u : 0u, ref };
  const uint32_t k = i % 5u;
  return (a << 24) | (vals[k] << 16) | (vals[(k + 1u) % 5u] << 8) | vals[(k + 2u) % 5u];
}

// A premultiplied (PRGB32) or opaque (XRGB32) pixel: alpha 0 and 255 are frequent, the rest is spread.
static uint32_t blend_random_pixel(uint32_t x, uint32_t y, uint32_t seed, bool opaque) noexcept {
  const uint32_t v = blend_hash(x, y, seed);
  uint32_t a = v % 320u;
  a = opaque ? 255u : a >= 288u ? 255u : a >= 256u ? 0u : a;
  const uint32_t w = blend_hash(y, x, seed + 1u);
  const uint32_t r = ((w & 255u) * a + 127u) / 255u;
  const uint32_t g = (((w >> 8) & 255u) * a + 127u) / 255u;
  const uint32_t b = (((w >> 16) & 255u) * a + 127u) / 255u;
  return (a << 24) | (r << 16) | (g << 8) | b;
}

// Destination pixel at (x, y) of a 256x256 tile: the corner 40x40 pairs every special destination (row) with every
// special source (column, see `blend_source_pixel()`).
static uint32_t blend_dest_pixel(uint32_t x, uint32_t y, bool opaque) noexcept {
  x &= 255u;
  y &= 255u;
  if (x < kSpecialCount && y < kSpecialCount)
    return blend_special_pixel(y, opaque);
  return blend_random_pixel(x, y, 1u, opaque);
}

static uint32_t blend_source_pixel(uint32_t x, uint32_t y, bool opaque) noexcept {
  if (x < kSpecialCount && y < kSpecialCount)
    return blend_special_pixel(x, opaque);
  return blend_random_pixel(x, y, 2u, opaque);
}

template<typename Fn>
static BLResult blend_fill_image(BLImage& image, int w, int h, BLFormat format, Fn fn) noexcept {
  BL_PROPAGATE(image.create(w, h, format));
  BLImageData data;
  BL_PROPAGATE(image.get_data(&data));
  for (int y = 0; y < h; y++) {
    uint32_t* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
    for (int x = 0; x < w; x++)
      row[x] = fn(uint32_t(x), uint32_t(y));
  }
  return BL_SUCCESS;
}

static uint32_t blend_pixel_at(const BLImageData& data, uint32_t x, uint32_t y) noexcept {
  return reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride)[x];
}

// Largest channel difference of two pixels; the alpha byte of XRGB32 is ignored (undefined by definition).
static uint32_t blend_pixel_diff(uint32_t a, uint32_t b, bool ignore_alpha) noexcept {
  uint32_t worst = 0;
  for (uint32_t shift = 0; shift < (ignore_alpha ? 24u : 32u); shift += 8) {
    const int ca = int((a >> shift) & 255u);
    const int cb = int((b >> shift) & 255u);
    const uint32_t d = uint32_t(ca > cb ? ca - cb : cb - ca);
    worst = d > worst ? d : worst;
  }
  return worst;
}

static BLResult blend_begin_d3d12(BLContext& ctx, BLImage& image) noexcept {
  BLContextCreateInfo cci {};
  cci.flags = BL_CONTEXT_CREATE_FLAG_GPU_D3D12;
  return ctx.begin(image, cci);
}

// Draws `draw` with the CPU context into `cpu` and with the D3D12 context into `gpu` (both hold the same pixels).
template<typename Draw>
static bool blend_render_both(const char* what, BLImage& cpu, BLImage& gpu, Draw draw) noexcept {
  {
    BLContext ctx;
    BLResult r = ctx.begin(cpu);
    if (r == BL_SUCCESS) {
      ctx.set_flatten_tolerance(0.01);
      r = draw(ctx);
      BLResult e = ctx.end();
      r = r != BL_SUCCESS ? r : e;
    }
    if (r != BL_SUCCESS) {
      INFO("%s: CPU context failed with 0x%08X", what, unsigned(r));
      return false;
    }
  }
  {
    BLContext ctx;
    BLResult r = blend_begin_d3d12(ctx, gpu);
    if (r == BL_SUCCESS) {
      ctx.set_flatten_tolerance(0.01);
      r = draw(ctx);
      BLResult e = ctx.end();
      r = r != BL_SUCCESS ? r : e;
    }
    if (r != BL_SUCCESS) {
      INFO("%s: D3D12 context failed with 0x%08X", what, unsigned(r));
      return false;
    }
  }
  return true;
}

// bl::Tests - D3D12 Composition - Unit
// ====================================

UNIT(d3d12_composition, BL_TEST_GROUP_RENDERING_CONTEXT) {
  {
    BLD3D12Device probe;
    BLResult dr = bl_d3d12_device_create(&probe);
    if (dr != BL_SUCCESS) {
      INFO("Skipped, no usable D3D12 hardware adapter (error 0x%08X)", unsigned(dr));
      return;
    }
  }

  INFO("Blend modes, exact table: 16 operators x 3 masks x 2 targets x 5 sources, integer coverage");
  {
    // Every operator gets a 256x256 tile of a 1024x1024 target; all tiles hold the same destination pixels.
    enum : uint32_t { kSrcImagePRGB, kSrcImageXRGB, kSrcSolidOpaque, kSrcSolidTranslucent, kSrcSolidTransparent, kSrcCount };
    static const char* const source_names[kSrcCount] = { "PRGB32 image", "XRGB32 image", "opaque solid", "translucent solid", "transparent solid" };
    static const uint32_t solid_colors[kSrcCount] = { 0u, 0u, 0xFF3080C0u, 0x80C04020u, 0x00000000u };
    static const uint32_t masks[3] = { 255u, 128u, 51u };
    static const BLFormat targets[2] = { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32 };

    BLImage src_prgb, src_xrgb;
    EXPECT_SUCCESS(blend_fill_image(src_prgb, 256, 256, BL_FORMAT_PRGB32, [](uint32_t x, uint32_t y) { return blend_source_pixel(x, y, false); }));
    EXPECT_SUCCESS(blend_fill_image(src_xrgb, 256, 256, BL_FORMAT_XRGB32, [](uint32_t x, uint32_t y) { return blend_source_pixel(x, y, true); }));

    uint32_t op_max[kBlendCount] {};
    uint32_t failures = 0;

    for (BLFormat target : targets) {
      const bool opaque_dst = target == BL_FORMAT_XRGB32;
      for (uint32_t source = 0; source < kSrcCount; source++) {
        for (uint32_t mask : masks) {
          // Upstream bug: the CPU pipeline of PIN_LIGHT without source and destination alpha (XRGB32 target, opaque
          // source, no global alpha) executes an illegal instruction. The CPU skips that tile and draws it on a PRGB32
          // target holding the same opaque pixels instead: the variant with destination alpha, the same math rounded in
          // another order (limit 1).
          const bool pin_light_substitute = opaque_dst && mask == 255u && (source == kSrcImageXRGB || source == kSrcSolidOpaque);
          uint32_t calls = 0;

          BLImage cpu, gpu, cpu_pin_light;
          auto dst_fn = [opaque_dst](uint32_t x, uint32_t y) { return blend_dest_pixel(x, y, opaque_dst); };
          EXPECT_SUCCESS(blend_fill_image(cpu, 1024, 1024, target, dst_fn));
          EXPECT_SUCCESS(blend_fill_image(gpu, 1024, 1024, target, dst_fn));
          EXPECT_SUCCESS(blend_fill_image(cpu_pin_light, 1024, 1024, BL_FORMAT_PRGB32, dst_fn));

          auto draw = [&](BLContext& ctx, uint32_t first, uint32_t last, bool skip_pin_light) {
            BLResult r = ctx.set_global_alpha(double(mask) / 255.0);
            for (uint32_t op = first; op <= last && r == BL_SUCCESS; op++) {
              if (op == BL_COMP_OP_PIN_LIGHT && skip_pin_light)
                continue;
              const int tx = int((op - kBlendFirst) & 3u) * 256;
              const int ty = int((op - kBlendFirst) >> 2) * 256;
              r = ctx.set_comp_op(BLCompOp(op));
              if (r != BL_SUCCESS)
                break;
              if (source == kSrcImagePRGB)
                r = ctx.blit_image(BLPointI(tx, ty), src_prgb);
              else if (source == kSrcImageXRGB)
                r = ctx.blit_image(BLPointI(tx, ty), src_xrgb);
              else
                r = ctx.fill_rect(BLRectI(tx, ty, 256, 256), BLRgba32(solid_colors[source]));
            }
            return r;
          };

          // The CPU context draws first (see `blend_render_both()`).
          const bool ok = blend_render_both("exact table", cpu, gpu, [&](BLContext& ctx) {
            return draw(ctx, kBlendFirst, kBlendLast, pin_light_substitute && calls++ == 0u);
          });
          EXPECT_TRUE(ok);
          if (!ok)
            continue;

          if (pin_light_substitute) {
            BLContext ctx;
            EXPECT_SUCCESS(ctx.begin(cpu_pin_light));
            EXPECT_SUCCESS(draw(ctx, BL_COMP_OP_PIN_LIGHT, BL_COMP_OP_PIN_LIGHT, false));
            EXPECT_SUCCESS(ctx.end());
          }

          BLImageData dc, dg, ds, dp;
          EXPECT_SUCCESS(cpu.get_data(&dc));
          EXPECT_SUCCESS(gpu.get_data(&dg));
          EXPECT_SUCCESS(cpu_pin_light.get_data(&dp));
          EXPECT_SUCCESS((source == kSrcImageXRGB ? src_xrgb : src_prgb).get_data(&ds));

          for (uint32_t op = kBlendFirst; op <= kBlendLast; op++) {
            const uint32_t tx = ((op - kBlendFirst) & 3u) * 256u;
            const uint32_t ty = ((op - kBlendFirst) >> 2) * 256u;
            const bool substitute = pin_light_substitute && op == BL_COMP_OP_PIN_LIGHT;
            const BLImageData& ref = substitute ? dp : dc;
            const uint32_t limit = substitute ? 1u : blend_exact_limit(op);
            uint32_t worst = 0, bad = 0, bx = 0, by = 0;
            for (uint32_t y = 0; y < 256; y++) {
              for (uint32_t x = 0; x < 256; x++) {
                const uint32_t d = blend_pixel_diff(blend_pixel_at(dg, tx + x, ty + y), blend_pixel_at(ref, tx + x, ty + y), opaque_dst);
                if (d > limit && !bad++) {
                  bx = x;
                  by = y;
                }
                worst = d > worst ? d : worst;
              }
            }
            uint32_t& m = op_max[op - kBlendFirst];
            m = worst > m ? worst : m;
            if (bad) {
              failures++;
              const uint32_t s_px = source <= kSrcImageXRGB ? blend_pixel_at(ds, bx, by) : solid_colors[source];
              INFO("  %s, %s target, %s, mask %u: %u pixels above %u (max %u), first at (%u,%u): S %08X D %08X gpu %08X cpu %08X",
                   blend_op_name(op), opaque_dst ? "XRGB32" : "PRGB32", source_names[source], mask, bad, limit, worst, bx, by,
                   s_px, blend_dest_pixel(bx, by, opaque_dst), blend_pixel_at(dg, tx + bx, ty + by), blend_pixel_at(ref, tx + bx, ty + by));
            }
          }
        }
      }
    }

    for (uint32_t i = 0; i < kBlendCount; i++)
      INFO("  %-12s max diff %u (limit %u)", blend_op_name(kBlendFirst + i), op_max[i], blend_exact_limit(kBlendFirst + i));
    EXPECT_EQ(failures, 0u);
  }

  INFO("Blend modes on antialiased geometry: solid, gradient and pattern sources, global alpha");
  {
    // Coverage of antialiased edges differs between the rasterizers by up to 5 levels (`fill_max_diff` of
    // bl_test_context_d3d12); every operator keeps that limit (measured: 4 at most). COLOR_DODGE and COLOR_BURN divide by
    // Sa - Sca and Sca: near those singular points a level of coverage moves the result by many levels, so a few edge
    // pixels exceed the limit. Measured (plan.md, Task 6.12): COLOR_DODGE 1 pixel (max 13) on PRGB32 and 8 (max 25) on
    // XRGB32, COLOR_BURN 1 and 2 (max 9); twice the larger count is allowed.
    const uint32_t limit = 5;
    auto aa_singular_pixels = [](uint32_t op) -> uint32_t {
      return op == BL_COMP_OP_COLOR_DODGE ? 16u : op == BL_COMP_OP_COLOR_BURN ? 4u : 0u;
    };

    // Upstream bug: the CPU's MINUS leaves the fully covered interior of an antialiased solid fill unchanged (its edges,
    // and rect fills, are composited). Those pixels are skipped; the interiors are compared by the exact table test.
    uint32_t minus_skipped = 0;

    BLImage pattern_image;
    EXPECT_SUCCESS(blend_fill_image(pattern_image, 64, 64, BL_FORMAT_PRGB32, [](uint32_t x, uint32_t y) { return blend_random_pixel(x, y, 7u, false); }));

    BLGradient linear(BLLinearGradientValues(0, 0, 200, 120));
    linear.add_stop(0.0, BLRgba32(0xFF2040E0u));
    linear.add_stop(0.5, BLRgba32(0x80F0C020u));
    linear.add_stop(1.0, BLRgba32(0xFF10A040u));

    BLGradient radial(BLRadialGradientValues(100, 60, 110, 70, 90));
    radial.add_stop(0.0, BLRgba32(0xFFFFFFFFu));
    radial.add_stop(1.0, BLRgba32(0xFF402010u));

    for (BLFormat target : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32 }) {
      const bool opaque_dst = target == BL_FORMAT_XRGB32;
      // MINUS draws one shape per scene, so a pixel the CPU skipped is not drawn over by a later shape.
      for (uint32_t op = kBlendFirst; op <= kBlendLast; op++)
      for (uint32_t shapes = op == BL_COMP_OP_MINUS ? 1u : 0x3Fu; shapes <= 0x3Fu; shapes = op == BL_COMP_OP_MINUS ? shapes << 1 : 0x40u) {
        BLImage cpu, gpu;
        auto dst_fn = [opaque_dst](uint32_t x, uint32_t y) { return blend_dest_pixel(x + 40u, y + 40u, opaque_dst); };
        // PIN_LIGHT with an opaque source on XRGB32 crashes the CPU pipeline (see the exact table test): its reference is
        // drawn on a PRGB32 target holding the same opaque pixels.
        const BLFormat cpu_format = opaque_dst && op == BL_COMP_OP_PIN_LIGHT ? BL_FORMAT_PRGB32 : target;
        EXPECT_SUCCESS(blend_fill_image(cpu, 200, 120, cpu_format, dst_fn));
        EXPECT_SUCCESS(blend_fill_image(gpu, 200, 120, target, dst_fn));

        const bool ok = blend_render_both("antialiased", cpu, gpu, [&](BLContext& ctx) {
          BLResult r = ctx.set_comp_op(BLCompOp(op));
          BLPath star;
          for (uint32_t i = 0; i < 7; i++) {
            const double a = 6.283185307179586 * double((i * 2u) % 7u) / 7.0;
            if (i == 0)
              star.move_to(50 + 42 * cos(a), 60 + 42 * sin(a));
            else
              star.line_to(50 + 42 * cos(a), 60 + 42 * sin(a));
          }
          star.close();
          if (r == BL_SUCCESS && (shapes & 0x01u)) r = ctx.fill_path(star, BLRgba32(0xC0E08030u));
          if (r == BL_SUCCESS && (shapes & 0x02u)) r = ctx.fill_circle(140, 40, 33.3, BLRgba32(0xFF3060A0u));
          if (r == BL_SUCCESS && (shapes & 0x04u)) r = ctx.fill_round_rect(BLRoundRect(105.5, 70.25, 80, 40, 9), linear);
          if (r == BL_SUCCESS && (shapes & 0x08u)) r = ctx.fill_ellipse(60, 95, 45, 18, radial);
          if (r == BL_SUCCESS) r = ctx.set_global_alpha(0.6);
          if (r == BL_SUCCESS && (shapes & 0x10u)) r = ctx.fill_circle(100, 60, 25.5, BLPattern(pattern_image));
          if (r == BL_SUCCESS && (shapes & 0x20u)) r = ctx.stroke_circle(100, 60, 50, BLRgba32(0xA0FFFFFFu));
          return r;
        });
        EXPECT_TRUE(ok);
        if (!ok)
          continue;

        BLImageData dc, dg;
        EXPECT_SUCCESS(cpu.get_data(&dc));
        EXPECT_SUCCESS(gpu.get_data(&dg));
        uint32_t worst = 0, bad = 0, bx = 0, by = 0;
        for (uint32_t y = 0; y < 120; y++) {
          for (uint32_t x = 0; x < 200; x++) {
            if (op == BL_COMP_OP_MINUS && blend_pixel_at(dc, x, y) == dst_fn(x, y) && blend_pixel_at(dg, x, y) != dst_fn(x, y)) {
              minus_skipped++;
              continue;
            }
            const uint32_t d = blend_pixel_diff(blend_pixel_at(dg, x, y), blend_pixel_at(dc, x, y), opaque_dst);
            if (d > limit && !bad++) {
              bx = x;
              by = y;
            }
            worst = d > worst ? d : worst;
          }
        }
        const uint32_t allowed = aa_singular_pixels(op);
        INFO("  %-12s %s target, shapes %02X: max diff %u, %u pixels above %u (allowed %u)%s", blend_op_name(op), opaque_dst ? "XRGB32" : "PRGB32",
             shapes, worst, bad, limit, allowed, bad > allowed ? ", FAILED" : "");
        if (bad)
          INFO("    first at (%u,%u): gpu %08X cpu %08X", bx, by, blend_pixel_at(dg, bx, by), blend_pixel_at(dc, bx, by));
        EXPECT_LE(bad, allowed);
      }
    }
    INFO("  MINUS: %u interior pixels skipped (left unchanged by the CPU)", minus_skipped);
  }

  INFO("Blend modes merged with every other operator in one group match one draw per group");
  {
    // The draws of a group carry their own operator and flags; flushing after every draw makes one group per draw.
    BLImage merged, separate;
    auto dst_fn = [](uint32_t x, uint32_t y) { return blend_dest_pixel(x, y, false); };
    EXPECT_SUCCESS(blend_fill_image(merged, 160, 160, BL_FORMAT_PRGB32, dst_fn));
    EXPECT_SUCCESS(blend_fill_image(separate, 160, 160, BL_FORMAT_PRGB32, dst_fn));

    for (uint32_t pass = 0; pass < 2; pass++) {
      BLContext ctx;
      EXPECT_SUCCESS(blend_begin_d3d12(ctx, pass == 0 ? merged : separate));
      for (uint32_t op = 0; op <= BL_COMP_OP_MAX_VALUE; op++) {
        EXPECT_SUCCESS(ctx.set_comp_op(BLCompOp(op)));
        const double cx = 20.0 + double(op % 6u) * 24.0;
        const double cy = 20.0 + double(op / 6u) * 26.0;
        EXPECT_SUCCESS(ctx.fill_circle(cx, cy, 21.5, BLRgba32(0x40000000u * ((op & 3u) + 1u) - 1u - op * 0x00030507u)));
        if (pass == 1)
          EXPECT_SUCCESS(ctx.flush(BL_CONTEXT_FLUSH_SYNC));
      }
      EXPECT_SUCCESS(ctx.end());
    }

    BLImageData dm, ds;
    EXPECT_SUCCESS(merged.get_data(&dm));
    EXPECT_SUCCESS(separate.get_data(&ds));
    uint32_t worst = 0;
    for (uint32_t y = 0; y < 160; y++)
      for (uint32_t x = 0; x < 160; x++) {
        const uint32_t d = blend_pixel_diff(blend_pixel_at(dm, x, y), blend_pixel_at(ds, x, y), false);
        worst = d > worst ? d : worst;
      }
    if (worst)
      INFO("  merged vs one group per draw: max diff %u", worst);
    EXPECT_EQ(worst, 0u);
  }

  INFO("XRGB32 targets: the destination alpha byte reads as 255 for every operator");
  {
    // The same opaque colors with alpha bytes 0x00 and 0xFF must give the same colors. Operators that read Da would
    // otherwise see a transparent destination.
    static const uint32_t ops[] = { BL_COMP_OP_SRC_ATOP, BL_COMP_OP_DST_OVER, BL_COMP_OP_XOR, BL_COMP_OP_SRC_IN, BL_COMP_OP_MULTIPLY, BL_COMP_OP_OVERLAY, BL_COMP_OP_SOFT_LIGHT };
    for (uint32_t op : ops) {
      BLImage zero_alpha, full_alpha, cpu;
      EXPECT_SUCCESS(blend_fill_image(zero_alpha, 64, 64, BL_FORMAT_XRGB32, [](uint32_t x, uint32_t y) { return blend_dest_pixel(x + 50u, y + 50u, true) & 0x00FFFFFFu; }));
      EXPECT_SUCCESS(blend_fill_image(full_alpha, 64, 64, BL_FORMAT_XRGB32, [](uint32_t x, uint32_t y) { return blend_dest_pixel(x + 50u, y + 50u, true); }));
      EXPECT_SUCCESS(blend_fill_image(cpu, 64, 64, BL_FORMAT_XRGB32, [](uint32_t x, uint32_t y) { return blend_dest_pixel(x + 50u, y + 50u, true); }));

      auto draw = [op](BLContext& ctx) {
        BLResult r = ctx.set_comp_op(BLCompOp(op));
        if (r == BL_SUCCESS) r = ctx.fill_rect(BLRectI(4, 4, 56, 56), BLRgba32(0x9060C0F0u));
        return r;
      };
      for (BLImage* image : { &zero_alpha, &full_alpha }) {
        BLContext ctx;
        EXPECT_SUCCESS(blend_begin_d3d12(ctx, *image));
        EXPECT_SUCCESS(draw(ctx));
        EXPECT_SUCCESS(ctx.end());
      }
      {
        BLContext ctx;
        EXPECT_SUCCESS(ctx.begin(cpu));
        EXPECT_SUCCESS(draw(ctx));
        EXPECT_SUCCESS(ctx.end());
      }

      BLImageData dz, df, dc;
      EXPECT_SUCCESS(zero_alpha.get_data(&dz));
      EXPECT_SUCCESS(full_alpha.get_data(&df));
      EXPECT_SUCCESS(cpu.get_data(&dc));
      uint32_t alpha_diff = 0, cpu_diff = 0;
      for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++) {
          const uint32_t a = blend_pixel_diff(blend_pixel_at(dz, x, y), blend_pixel_at(df, x, y), true);
          const uint32_t c = blend_pixel_diff(blend_pixel_at(df, x, y), blend_pixel_at(dc, x, y), true);
          alpha_diff = a > alpha_diff ? a : alpha_diff;
          cpu_diff = c > cpu_diff ? c : cpu_diff;
        }
      if (alpha_diff || cpu_diff > 1u)
        INFO("  op %u: alpha 00 vs FF max diff %u, vs CPU max diff %u", op, alpha_diff, cpu_diff);
      EXPECT_EQ(alpha_diff, 0u);
      EXPECT_LE(cpu_diff, 1u);
    }
  }

  INFO("Resolved operators: a transparent source makes MULTIPLY a no-op and MODULATE a clear");
  {
    BLImage cpu, gpu;
    auto dst_fn = [](uint32_t x, uint32_t y) { return blend_dest_pixel(x + 60u, y + 60u, false); };
    EXPECT_SUCCESS(blend_fill_image(cpu, 64, 64, BL_FORMAT_PRGB32, dst_fn));
    EXPECT_SUCCESS(blend_fill_image(gpu, 64, 64, BL_FORMAT_PRGB32, dst_fn));
    EXPECT_TRUE(blend_render_both("transparent source", cpu, gpu, [](BLContext& ctx) {
      BLResult r = ctx.set_comp_op(BL_COMP_OP_MULTIPLY);
      if (r == BL_SUCCESS) r = ctx.fill_rect(BLRectI(0, 0, 32, 64), BLRgba32(0u));
      if (r == BL_SUCCESS) r = ctx.set_comp_op(BL_COMP_OP_MODULATE);
      if (r == BL_SUCCESS) r = ctx.fill_rect(BLRectI(32, 0, 32, 64), BLRgba32(0u));
      return r;
    }));
    BLImageData dc, dg;
    EXPECT_SUCCESS(cpu.get_data(&dc));
    EXPECT_SUCCESS(gpu.get_data(&dg));
    uint32_t worst = 0;
    for (uint32_t y = 0; y < 64; y++)
      for (uint32_t x = 0; x < 64; x++) {
        const uint32_t d = blend_pixel_diff(blend_pixel_at(dg, x, y), blend_pixel_at(dc, x, y), false);
        worst = d > worst ? d : worst;
      }
    EXPECT_EQ(worst, 0u);
    EXPECT_EQ(blend_pixel_at(dg, 10, 10), dst_fn(10, 10));
    EXPECT_EQ(blend_pixel_at(dg, 40, 10), 0u);
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
