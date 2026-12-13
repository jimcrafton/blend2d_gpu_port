// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/core/array.h>
#include <blend2d/core/context.h>
#include <blend2d/core/font.h>
#include <blend2d/core/glyphbuffer.h>
#include <blend2d/core/gradient.h>
#include <blend2d/core/image.h>
#include <blend2d/core/path.h>
#include <blend2d/d3d12/d3d12device_p.h>
#include <blend2d-testing/resources/abeezee_regular_ttf.h>

#include <math.h>
#include <string.h>

namespace bl {
namespace Tests {

// Both contexts flatten with the smallest tolerance the contexts accept (pixels), so the comparison measures the
// rasterizers and not the flattening.
static constexpr double kContextTolerance = 0.01;

// bl::Tests - D3D12 Context - Utilities
// =====================================

struct ContextDiff {
  uint32_t max_diff;
  uint32_t bad_pixels;
  uint32_t first_x, first_y;
  uint32_t first_a, first_b;
};

// Compares two images of the same size and format per channel.
static ContextDiff compare_context_images(const BLImage& a, const BLImage& b, uint32_t tolerance) noexcept {
  ContextDiff d {};
  BLImageData da, db;
  if (a.get_data(&da) != BL_SUCCESS || b.get_data(&db) != BL_SUCCESS || da.size.w != db.size.w || da.size.h != db.size.h) {
    d.max_diff = 255;
    d.bad_pixels = 1;
    return d;
  }

  for (int y = 0; y < da.size.h; y++) {
    const uint32_t* ra = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(da.pixel_data) + intptr_t(y) * da.stride);
    const uint32_t* rb = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(db.pixel_data) + intptr_t(y) * db.stride);
    for (int x = 0; x < da.size.w; x++) {
      uint32_t worst = 0;
      for (uint32_t shift = 0; shift < 32; shift += 8) {
        const int ca = int((ra[x] >> shift) & 255u);
        const int cb = int((rb[x] >> shift) & 255u);
        const uint32_t diff = uint32_t(ca > cb ? ca - cb : cb - ca);
        if (diff > worst)
          worst = diff;
      }
      if (worst > d.max_diff)
        d.max_diff = worst;
      if (worst > tolerance) {
        if (!d.bad_pixels) {
          d.first_x = uint32_t(x);
          d.first_y = uint32_t(y);
          d.first_a = ra[x];
          d.first_b = rb[x];
        }
        d.bad_pixels++;
      }
    }
  }
  return d;
}

static void make_context_star(BLPath& path, double cx, double cy, double r, uint32_t points) noexcept {
  for (uint32_t i = 0; i < points; i++) {
    const uint32_t k = (i * 2u) % points;
    const double a = 6.283185307179586 * double(k) / double(points) - 1.5707963267948966;
    if (i == 0)
      path.move_to(cx + r * cos(a), cy + r * sin(a));
    else
      path.line_to(cx + r * cos(a), cy + r * sin(a));
  }
  path.close();
}

// Fills `image` with a deterministic pattern with varying color and alpha (PRGB32: premultiplied, XRGB32: opaque).
static BLResult make_test_image(BLImage& image, int w, int h, BLFormat format, uint32_t seed) noexcept {
  BL_PROPAGATE(image.create(w, h, format));
  BLImageData data;
  BL_PROPAGATE(image.get_data(&data));

  for (int y = 0; y < h; y++) {
    uint32_t* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
    for (int x = 0; x < w; x++) {
      const uint32_t v = (uint32_t(x) * 7919u + uint32_t(y) * 104729u + seed * 0x9E3779B1u) * 2654435761u;
      uint32_t a = format == BL_FORMAT_XRGB32 ? 255u : 40u + ((v >> 24) % 216u);
      uint32_t r = ((uint32_t(x) * 255u) / uint32_t(w)) * a / 255u;
      uint32_t g = ((uint32_t(y) * 255u) / uint32_t(h)) * a / 255u;
      uint32_t b = ((v >> 8) & 255u) * a / 255u;
      row[x] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
  return BL_SUCCESS;
}

// Tolerance of nearest sampled blits with fractional translation and scaling. Measured (plan.md Task 6.8a): the texels
// are identical, the only difference is 1 level on the anti-aliased edge of a rect at a fractional position.
static constexpr uint32_t BLIT_NEAREST_TOLERANCE = 2;

// Tolerance of bilinear sampled patterns and blits (weights are 1/256, the float position differs a little from the
// CPU's 32.32 fixed point). Measured (plan.md Task 6.8b): 2 for everything except the rotated scene, where one pixel of
// 30000 reaches 3.
static constexpr uint32_t BILINEAR_TOLERANCE = 3;

// Tolerance of gradient fills. Measured (plan.md Task 6.8c): linear and dithered gradients are identical to the CPU,
// radial / conic interiors differ by at most 1 level, and 2 is reached only on anti-aliased shape edges. The exception
// is a radial focal point on the circle border (see `GRADIENT_SINGULAR_PIXELS`).
static constexpr uint32_t GRADIENT_TOLERANCE = 2;

// Pixels allowed above `GRADIENT_TOLERANCE` in the "radial focal near the border" scene: the 2 pixels next to the focal
// point, where the table position changes by many entries per pixel and the CPU's double row setup and the GPU's
// float evaluation pick different entries (max diff 14 measured).
static constexpr uint32_t GRADIENT_SINGULAR_PIXELS = 2;

// Tolerance of text fills and strokes. Measured (plan.md Task 6.7): 12 scenes, max diff 4 (large glyphs), strokes 3,
// all on anti-aliased glyph edges (the same coverage rounding as paths).
static constexpr uint32_t TEXT_TOLERANCE = 4;

static BLResult begin_d3d12(BLContext& ctx, BLImage& image) noexcept {
  BLContextCreateInfo cci {};
  cci.flags = BL_CONTEXT_CREATE_FLAG_GPU_D3D12;
  return ctx.begin(image, cci);
}

// Draws a scene on the CPU context and on the D3D12 context, then compares the images. `draw` returns the first error
// of the calls it made, which must be a success on both. At most `allowed_bad_pixels` pixels may exceed `tolerance`
// (only used for a documented numerical singularity, see `GRADIENT_SINGULAR_PIXELS`).
template<typename Draw>
static bool compare_scene_allowing(const char* what, uint32_t w, uint32_t h, BLFormat format, uint32_t tolerance, uint32_t allowed_bad_pixels, Draw draw) noexcept {
  BLImage cpu_image, gpu_image;
  if (cpu_image.create(int(w), int(h), format) != BL_SUCCESS || gpu_image.create(int(w), int(h), format) != BL_SUCCESS)
    return false;

  {
    BLContext ctx;
    if (ctx.begin(cpu_image) != BL_SUCCESS)
      return false;
    ctx.set_flatten_tolerance(kContextTolerance);
    BLResult r = draw(ctx);
    ctx.end();
    if (r != BL_SUCCESS) {
      INFO("%s: CPU context failed with 0x%08X", what, unsigned(r));
      return false;
    }
  }

  {
    BLContext ctx;
    BLResult r = begin_d3d12(ctx, gpu_image);
    if (r != BL_SUCCESS) {
      INFO("%s: D3D12 context creation failed with 0x%08X", what, unsigned(r));
      return false;
    }
    ctx.set_flatten_tolerance(kContextTolerance);
    r = draw(ctx);
    ctx.end();
    if (r != BL_SUCCESS) {
      INFO("%s: D3D12 context failed with 0x%08X", what, unsigned(r));
      return false;
    }
  }

  const ContextDiff d = compare_context_images(gpu_image, cpu_image, tolerance);
  if (d.bad_pixels)
    INFO("%s (%ux%u): max diff %u, %u pixels above %u, first at (%u,%u): gpu %08X, cpu %08X", what, w, h, d.max_diff, d.bad_pixels, tolerance, d.first_x, d.first_y, d.first_a, d.first_b);
  return d.bad_pixels <= allowed_bad_pixels;
}

template<typename Draw>
static bool compare_scene(const char* what, uint32_t w, uint32_t h, BLFormat format, uint32_t tolerance, Draw draw) noexcept {
  return compare_scene_allowing(what, w, h, format, tolerance, 0u, draw);
}

// Keeps the first failure of a series of calls.
static BL_INLINE void keep_first(BLResult& first, BLResult r) noexcept {
  if (first == BL_SUCCESS)
    first = r;
}

// bl::Tests - D3D12 Context - Unit
// ================================

UNIT(d3d12_context, BL_TEST_GROUP_RENDERING_CONTEXT) {
  {
    BLD3D12Device probe;
    BLResult dr = bl_d3d12_device_create(&probe);
    if (dr != BL_SUCCESS) {
      INFO("Skipped, no usable D3D12 hardware adapter (error 0x%08X)", unsigned(dr));
      return;
    }
  }

  const uint32_t kTol = 3;

  INFO("Context type and creation");
  {
    BLImage image;
    EXPECT_SUCCESS(image.create(32, 32, BL_FORMAT_PRGB32));
    BLContext ctx;
    EXPECT_SUCCESS(begin_d3d12(ctx, image));
    EXPECT_EQ(ctx.context_type(), BL_CONTEXT_TYPE_D3D12);
    EXPECT_EQ(ctx.target_width(), 32);
    EXPECT_EQ(ctx.target_height(), 32);
    EXPECT_SUCCESS(ctx.end());
  }

  INFO("Fills with both fill rules, transforms, alpha and rectangles match the CPU context");
  {
    EXPECT_TRUE(compare_scene("fills", 200, 150, BL_FORMAT_PRGB32, kTol, [](BLContext& ctx) noexcept -> BLResult {
      BLResult r = BL_SUCCESS;
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF203040u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

      BLPath star;
      make_context_star(star, 50, 50, 44, 5);
      keep_first(r, ctx.set_fill_rule(BL_FILL_RULE_NON_ZERO));
      keep_first(r, ctx.fill_path(star, BLRgba32(0xC0FF8000u)));

      BLPath star7;
      make_context_star(star7, 140, 60, 56, 7);
      keep_first(r, ctx.set_fill_rule(BL_FILL_RULE_EVEN_ODD));
      keep_first(r, ctx.fill_path(star7, BLRgba32(0x8040C0FFu)));

      keep_first(r, ctx.translate(100, 100));
      keep_first(r, ctx.rotate(0.3));
      keep_first(r, ctx.scale(1.2, 0.8));
      keep_first(r, ctx.fill_rect(-30, -20, 60, 40, BLRgba32(0xA0FF0080u)));
      keep_first(r, ctx.fill_circle(0, 0, 25, BLRgba32(0x6000FF00u)));
      keep_first(r, ctx.reset_transform());

      keep_first(r, ctx.set_global_alpha(0.5));
      keep_first(r, ctx.fill_rect(BLRect(100.25, 10.5, 30.5, 20.25), BLRgba32(0xFFFFFFFFu)));
      keep_first(r, ctx.set_global_alpha(1.0));

      keep_first(r, ctx.set_fill_alpha(0.25));
      keep_first(r, ctx.fill_rect(BLRectI(150, 100, 40, 40), BLRgba32(0xFFFF0000u)));
      keep_first(r, ctx.set_fill_alpha(1.0));

      keep_first(r, ctx.clear_rect(BLRectI(10, 110, 20, 20)));
      return r;
    }));
  }

  INFO("Fills with the implicit fill style");
  {
    EXPECT_TRUE(compare_scene("implicit style", 96, 96, BL_FORMAT_PRGB32, kTol, [](BLContext& ctx) noexcept -> BLResult {
      BLResult r = BL_SUCCESS;
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF000000u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

      BLPath star;
      make_context_star(star, 48, 48, 40, 5);
      keep_first(r, ctx.set_fill_style(BLRgba32(0xFF80FF40u)));
      keep_first(r, ctx.fill_path(star));
      keep_first(r, ctx.set_fill_style(BLRgba64(0x4000C000A0004000ull)));
      keep_first(r, ctx.fill_rect(10, 10, 30, 30));
      keep_first(r, ctx.set_fill_style(BLRgba(0.2f, 0.4f, 1.0f, 0.5f)));
      keep_first(r, ctx.fill_circle(60, 60, 20));
      return r;
    }));
  }

  INFO("Composition operators on a XRGB32 target");
  {
    EXPECT_TRUE(compare_scene("xrgb32", 80, 80, BL_FORMAT_XRGB32, kTol, [](BLContext& ctx) noexcept -> BLResult {
      BLResult r = BL_SUCCESS;
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF405060u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

      BLPath star;
      make_context_star(star, 40, 40, 36, 7);
      keep_first(r, ctx.fill_path(star, BLRgba32(0x90FFC000u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_PLUS));
      keep_first(r, ctx.fill_circle(30, 30, 20, BLRgba32(0x80102030u)));
      return r;
    }));
  }

  INFO("Strokes (joins, caps, dashes, both transform orders) match the CPU context");
  {
    EXPECT_TRUE(compare_scene("strokes", 220, 160, BL_FORMAT_PRGB32, 4, [](BLContext& ctx) noexcept -> BLResult {
      BLResult r = BL_SUCCESS;
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF101010u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

      keep_first(r, ctx.set_stroke_width(7.0));
      keep_first(r, ctx.set_stroke_join(BL_STROKE_JOIN_ROUND));
      keep_first(r, ctx.set_stroke_caps(BL_STROKE_CAP_ROUND));
      keep_first(r, ctx.stroke_circle(50, 50, 30, BLRgba32(0xFFFFFFFFu)));

      BLPath poly;
      poly.move_to(100, 20);
      poly.line_to(150, 70);
      poly.line_to(120, 20);
      poly.quad_to(170, 10, 200, 60);
      keep_first(r, ctx.set_stroke_join(BL_STROKE_JOIN_MITER_BEVEL));
      keep_first(r, ctx.set_stroke_caps(BL_STROKE_CAP_SQUARE));
      keep_first(r, ctx.stroke_path(poly, BLRgba32(0xC0FFA040u)));

      BLArray<double> dashes;
      dashes.append(10.0);
      dashes.append(5.0);
      keep_first(r, ctx.set_stroke_dash_array(dashes));
      keep_first(r, ctx.set_stroke_width(3.0));
      keep_first(r, ctx.stroke_line(10, 110, 210, 130, BLRgba32(0xFF40FF80u)));
      keep_first(r, ctx.set_stroke_dash_array(BLArray<double>()));

      // Non-uniform scale: the default AFTER order gives an elliptical pen, BEFORE a uniform pen.
      keep_first(r, ctx.save());
      keep_first(r, ctx.translate(40, 135));
      keep_first(r, ctx.scale(2.0, 0.5));
      keep_first(r, ctx.set_stroke_width(6.0));
      keep_first(r, ctx.stroke_rect(-15, -15, 30, 30, BLRgba32(0xFFFF4040u)));
      keep_first(r, ctx.restore());

      keep_first(r, ctx.save());
      keep_first(r, ctx.translate(120, 135));
      keep_first(r, ctx.scale(2.0, 0.5));
      keep_first(r, ctx.set_stroke_width(6.0));
      keep_first(r, ctx.set_stroke_transform_order(BL_STROKE_TRANSFORM_ORDER_BEFORE));
      keep_first(r, ctx.stroke_rect(-15, -15, 30, 30, BLRgba32(0xFF4040FFu)));
      keep_first(r, ctx.restore());
      return r;
    }));
  }

  INFO("Existing pixels of the image are kept and composited over");
  {
    BLImage cpu_image, gpu_image;
    EXPECT_SUCCESS(cpu_image.create(64, 64, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(gpu_image.create(64, 64, BL_FORMAT_PRGB32));
    for (BLImage* image : { &cpu_image, &gpu_image }) {
      BLContext ctx;
      EXPECT_SUCCESS(ctx.begin(*image));
      ctx.set_comp_op(BL_COMP_OP_SRC_COPY);
      ctx.fill_all(BLRgba32(0xFF336699u));
      ctx.set_comp_op(BL_COMP_OP_SRC_OVER);
      ctx.fill_rect(8, 8, 20, 20, BLRgba32(0xFFFF0000u));
      ctx.end();
    }

    for (BLImage* image : { &cpu_image, &gpu_image }) {
      BLContext ctx;
      if (image == &cpu_image)
        EXPECT_SUCCESS(ctx.begin(*image));
      else
        EXPECT_SUCCESS(begin_d3d12(ctx, *image));
      ctx.set_flatten_tolerance(kContextTolerance);
      EXPECT_SUCCESS(ctx.fill_circle(32, 32, 20, BLRgba32(0x8000FF00u)));
      EXPECT_SUCCESS(ctx.end());
    }

    const ContextDiff d = compare_context_images(gpu_image, cpu_image, kTol);
    EXPECT_EQ(d.bad_pixels, 0u);
  }

  INFO("flush(SYNC) copies the drawing into the image before end()");
  {
    BLImage image;
    EXPECT_SUCCESS(image.create(32, 32, BL_FORMAT_PRGB32));
    BLContext ctx;
    EXPECT_SUCCESS(begin_d3d12(ctx, image));
    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
    EXPECT_SUCCESS(ctx.fill_all(BLRgba32(0xFF112233u)));
    EXPECT_SUCCESS(ctx.flush(BL_CONTEXT_FLUSH_SYNC));

    BLImageData data;
    EXPECT_SUCCESS(image.get_data(&data));
    EXPECT_EQ(*static_cast<const uint32_t*>(data.pixel_data), 0xFF112233u);
    EXPECT_SUCCESS(ctx.end());
  }

  INFO("save() and restore() restore the whole drawing state");
  {
    BLImage image;
    EXPECT_SUCCESS(image.create(32, 32, BL_FORMAT_PRGB32));
    BLContext ctx;
    EXPECT_SUCCESS(begin_d3d12(ctx, image));

    EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0xFF112233u)));
    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
    EXPECT_SUCCESS(ctx.set_global_alpha(0.5));
    EXPECT_SUCCESS(ctx.set_stroke_width(9.0));
    EXPECT_SUCCESS(ctx.translate(3, 4));

    EXPECT_SUCCESS(ctx.save());
    EXPECT_EQ(ctx.saved_state_count(), 1u);
    EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0xFFAABBCCu)));
    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_OVER));
    EXPECT_SUCCESS(ctx.set_global_alpha(1.0));
    EXPECT_SUCCESS(ctx.set_stroke_width(1.0));
    EXPECT_SUCCESS(ctx.reset_transform());
    EXPECT_SUCCESS(ctx.restore());
    EXPECT_EQ(ctx.saved_state_count(), 0u);

    EXPECT_EQ(ctx.comp_op(), BL_COMP_OP_SRC_COPY);
    EXPECT_EQ(ctx.global_alpha(), 0.5);
    EXPECT_EQ(ctx.stroke_width(), 9.0);
    EXPECT_EQ(ctx.user_transform().m20, 3.0);
    EXPECT_EQ(ctx.user_transform().m21, 4.0);
    BLVar style_var;
    BLRgba32 color;
    EXPECT_SUCCESS(ctx.get_fill_style(style_var));
    EXPECT_TRUE(style_var.is_rgba32());
    EXPECT_SUCCESS(style_var.to_rgba32(&color));
    EXPECT_EQ(color.value, 0xFF112233u);

    // Restoring with nothing saved, cookies and nesting.
    EXPECT_EQ(ctx.restore(), bl_make_error(BL_ERROR_NO_STATES_TO_RESTORE));

    BLContextCookie cookie;
    EXPECT_SUCCESS(ctx.save(cookie));
    EXPECT_SUCCESS(ctx.save());
    EXPECT_SUCCESS(ctx.save());
    EXPECT_EQ(ctx.saved_state_count(), 3u);
    EXPECT_SUCCESS(ctx.restore());                 // The two plain states pop without a cookie.
    EXPECT_SUCCESS(ctx.restore());
    EXPECT_EQ(ctx.restore(), bl_make_error(BL_ERROR_NO_MATCHING_COOKIE)); // The state of the cookie needs the cookie.
    BLContextCookie other;
    other.reset(cookie.data[0] + 1, cookie.data[1]);
    EXPECT_EQ(ctx.restore(other), bl_make_error(BL_ERROR_NO_MATCHING_COOKIE));
    EXPECT_SUCCESS(ctx.save());
    EXPECT_SUCCESS(ctx.save());
    EXPECT_EQ(ctx.saved_state_count(), 3u);
    EXPECT_SUCCESS(ctx.restore(cookie));           // Pops the cookie state and the two states saved after it.
    EXPECT_EQ(ctx.saved_state_count(), 0u);

    // The limit of nested states.
    BLResult last = BL_SUCCESS;
    uint32_t saved = 0;
    while ((last = ctx.save()) == BL_SUCCESS)
      saved++;
    EXPECT_EQ(last, bl_make_error(BL_ERROR_TOO_MANY_SAVED_STATES));
    EXPECT_GE(saved, 64u);
    for (uint32_t i = 0; i < saved; i++)
      EXPECT_SUCCESS(ctx.restore());
    EXPECT_SUCCESS(ctx.end());
  }

  INFO("Styles: disabled style draws nothing, get_style round trips, other style kinds are rejected");
  {
    BLImage image;
    EXPECT_SUCCESS(image.create(16, 16, BL_FORMAT_PRGB32));
    BLContext ctx;
    EXPECT_SUCCESS(begin_d3d12(ctx, image));

    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
    EXPECT_SUCCESS(ctx.fill_all(BLRgba32(0xFF00FF00u)));
    EXPECT_SUCCESS(ctx.disable_fill_style());
    EXPECT_SUCCESS(ctx.fill_all());               // No style, no drawing.
    EXPECT_SUCCESS(ctx.flush(BL_CONTEXT_FLUSH_SYNC));
    BLImageData data;
    EXPECT_SUCCESS(image.get_data(&data));
    EXPECT_EQ(*static_cast<const uint32_t*>(data.pixel_data), 0xFF00FF00u);

    EXPECT_SUCCESS(ctx.set_fill_style(BLRgba64(0x1111222233334444ull)));
    BLVar var;
    BLRgba64 c64;
    EXPECT_SUCCESS(ctx.get_fill_style(var));
    EXPECT_TRUE(var.is_rgba64());
    EXPECT_SUCCESS(var.to_rgba64(&c64));
    EXPECT_EQ(c64.value, 0x1111222233334444ull);

    EXPECT_SUCCESS(ctx.set_stroke_style(BLRgba32(0xFF010203u)));
    EXPECT_SUCCESS(ctx.swap_styles(BL_CONTEXT_STYLE_SWAP_MODE_STYLES));
    BLRgba32 swapped;
    EXPECT_SUCCESS(ctx.get_fill_style(var));
    EXPECT_SUCCESS(var.to_rgba32(&swapped));
    EXPECT_EQ(swapped.value, 0xFF010203u);

    // Gradient styles are stored and returned as set.
    BLGradient gradient(BLLinearGradientValues(0, 0, 16, 16));
    gradient.add_stop(0.0, BLRgba32(0xFF000000u));
    gradient.add_stop(1.0, BLRgba32(0xFFFFFFFFu));
    EXPECT_SUCCESS(ctx.set_fill_style(gradient));
    EXPECT_SUCCESS(ctx.get_fill_style(var));
    EXPECT_TRUE(var.is_gradient());
    EXPECT_TRUE(var.equals(gradient));
    EXPECT_SUCCESS(ctx.fill_all());
    EXPECT_SUCCESS(ctx.fill_all(gradient));
    EXPECT_SUCCESS(ctx.end());
  }

  INFO("Unsupported operations report NOT_IMPLEMENTED");
  {
    BLImage image;
    EXPECT_SUCCESS(image.create(16, 16, BL_FORMAT_PRGB32));
    BLContext ctx;
    EXPECT_SUCCESS(begin_d3d12(ctx, image));

    // Clip boxes with fractional edges are reported and leave the clip unchanged.
    EXPECT_EQ(ctx.clip_to_rect(0.5, 0.0, 8.0, 8.0), bl_make_error(BL_ERROR_NOT_IMPLEMENTED));
    EXPECT_SUCCESS(ctx.restore_clipping());

    // Blits: what the shader can't do yet is reported (A8 source).
    BLImage source;
    EXPECT_SUCCESS(source.create(4, 4, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(ctx.blit_image(BLPointI(0, 0), source));
    EXPECT_SUCCESS(ctx.blit_image(BLRectI(0, 0, 8, 8), source));
    EXPECT_EQ(ctx.blit_image(BLPointI(0, 0), source, BLRectI(2, 2, 4, 4)), bl_make_error(BL_ERROR_INVALID_VALUE));
    BLImage a8;
    EXPECT_SUCCESS(a8.create(4, 4, BL_FORMAT_A8));
    EXPECT_EQ(ctx.blit_image(BLPointI(0, 0), a8), bl_make_error(BL_ERROR_NOT_IMPLEMENTED));

    // Patterns: every extend mode works, A8 images and gradients are planned.
    EXPECT_SUCCESS(ctx.fill_all(BLPattern(source, BL_EXTEND_MODE_PAD)));
    EXPECT_SUCCESS(ctx.fill_all(BLPattern(source, BL_EXTEND_MODE_REPEAT)));
    EXPECT_SUCCESS(ctx.fill_all(BLPattern(source, BL_EXTEND_MODE_REFLECT_X_REPEAT_Y)));
    EXPECT_EQ(ctx.fill_all(BLPattern(a8, BL_EXTEND_MODE_PAD)), bl_make_error(BL_ERROR_NOT_IMPLEMENTED));

    // A composition operator the shader doesn't implement is accepted as state and rejected by the draw.
    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_MULTIPLY));
    EXPECT_EQ(ctx.fill_rect(0, 0, 8, 8, BLRgba32(0xFFFFFFFFu)), bl_make_error(BL_ERROR_NOT_IMPLEMENTED));
    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_OVER));
    EXPECT_SUCCESS(ctx.fill_rect(0, 0, 8, 8, BLRgba32(0xFFFFFFFFu)));

    // Invalid state values.
    EXPECT_EQ(ctx.set_comp_op(BLCompOp(9999)), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(ctx.set_fill_rule(BLFillRule(9)), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_SUCCESS(ctx.end());
  }

  INFO("Large paths: many segments, off screen parts and an empty path");
  {
    // Tolerance 4: where edges of several circles meet in one pixel, the 8 bit coverage quantization of the CPU context
    // and the exact coverage of the GPU differ by up to 4 levels (4 pixels of 196608 above 3 were seen).
    EXPECT_TRUE(compare_scene("large path", 512, 384, BL_FORMAT_PRGB32, 4, [](BLContext& ctx) noexcept -> BLResult {
      BLResult r = BL_SUCCESS;
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF000000u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

      BLPath path;
      for (uint32_t i = 0; i < 40; i++) {
        double cx = -40.0 + double(i) * 14.0;
        double cy = 40.0 + double((i * 37u) % 330u);
        path.add_circle(BLCircle(cx, cy, 20.0 + double(i % 7) * 9.0));
      }
      keep_first(r, ctx.set_fill_rule(BL_FILL_RULE_EVEN_ODD));
      keep_first(r, ctx.fill_path(path, BLRgba32(0xB0FFFFFFu)));

      BLPath empty;
      keep_first(r, ctx.fill_path(empty, BLRgba32(0xFFFFFFFFu)));
      return r;
    }));
  }

  INFO("Clipping: nested rect clips, save/restore, restore_clipping, transforms, empty clip, clear_all in a clip");
  {
    // The pattern newui uses: clear inside a region clip, then draw children each inside its own clip.
    EXPECT_TRUE(compare_scene("clip", 200, 150, BL_FORMAT_PRGB32, 5, [](BLContext& ctx) noexcept -> BLResult {
      BLResult r = BL_SUCCESS;
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF303030u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

      keep_first(r, ctx.save());
      keep_first(r, ctx.clip_to_rect(20, 10, 120, 90));
      keep_first(r, ctx.clear_all());                                    // Clears only inside the clip.
      keep_first(r, ctx.fill_circle(60, 50, 70, BLRgba32(0xC0FF8000u))); // Spills out of the clip, must be cut.

      keep_first(r, ctx.save());
      keep_first(r, ctx.clip_to_rect(60, 40, 200, 200));                 // Intersects with the outer clip.
      keep_first(r, ctx.fill_circle(100, 70, 60, BLRgba32(0xA00080FFu)));
      keep_first(r, ctx.restore());                                      // Back to the outer clip.
      keep_first(r, ctx.fill_rect(0, 0, 200, 20, BLRgba32(0x8000FF00u)));

      keep_first(r, ctx.clip_to_rect(30, 20, 40, 30));
      keep_first(r, ctx.translate(35, 25));
      keep_first(r, ctx.clip_to_rect(-5, -5, 15, 15));                   // Clip rects are transformed, then intersected.
      keep_first(r, ctx.fill_all(BLRgba32(0xFFFF0000u)));
      keep_first(r, ctx.reset_transform());
      keep_first(r, ctx.restore_clipping());                             // Back to the clip of the save() above (none).
      keep_first(r, ctx.fill_rect(150, 100, 30, 30, BLRgba32(0xFFFFFFFFu)));
      keep_first(r, ctx.restore());

      keep_first(r, ctx.save());
      keep_first(r, ctx.clip_to_rect(0, 0, 10, 10));
      keep_first(r, ctx.clip_to_rect(50, 50, 10, 10));                   // Disjoint: nothing is visible any more.
      keep_first(r, ctx.fill_all(BLRgba32(0xFF00FFFFu)));
      keep_first(r, ctx.clip_to_rect(-1000, -1000, 5000, 5000));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF00FFFFu)));                // Still nothing: a clip only ever shrinks.
      keep_first(r, ctx.restore());
      keep_first(r, ctx.fill_circle(180, 20, 12, BLRgba32(0xFFFFFF00u)));
      return r;
    }));
  }

  INFO("Image blits: pixel aligned blits, sub rects, clip, global alpha, XRGB32 and PRGB32 sources, comp ops");
  {
    EXPECT_TRUE(compare_scene("blit aligned", 200, 150, BL_FORMAT_PRGB32, 2, [](BLContext& ctx) noexcept -> BLResult {
      BLResult r = BL_SUCCESS;
      BLImage translucent, opaque;
      keep_first(r, make_test_image(translucent, 48, 40, BL_FORMAT_PRGB32, 1u));
      keep_first(r, make_test_image(opaque, 32, 32, BL_FORMAT_XRGB32, 2u));

      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF405060u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

      keep_first(r, ctx.blit_image(BLPointI(10, 12), translucent));
      keep_first(r, ctx.blit_image(BLPointI(40, 30), translucent));                          // Overlaps the first one.
      keep_first(r, ctx.blit_image(BLPointI(100, 20), opaque));
      keep_first(r, ctx.blit_image(BLPointI(120, 90), translucent, BLRectI(8, 4, 30, 20)));  // Sub rect.
      keep_first(r, ctx.blit_image(BLPointI(-10, 120), translucent));                        // Partly off screen.
      keep_first(r, ctx.blit_image(BLPointI(180, 130), opaque));                             // Partly off screen.
      keep_first(r, ctx.blit_image(BLRectI(60, 100, 32, 32), opaque));                // Same size: unscaled.

      keep_first(r, ctx.set_global_alpha(0.5));
      keep_first(r, ctx.blit_image(BLPointI(70, 60), translucent));
      keep_first(r, ctx.set_global_alpha(1.0));

      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.blit_image(BLPointI(150, 10), translucent, BLRectI(0, 0, 20, 20)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

      keep_first(r, ctx.save());
      keep_first(r, ctx.clip_to_rect(20, 20, 60, 50));
      keep_first(r, ctx.blit_image(BLPointI(0, 0), translucent));
      keep_first(r, ctx.blit_image(BLPointI(30, 40), opaque));
      keep_first(r, ctx.restore());

      keep_first(r, ctx.translate(3, 7));                                                    // Whole pixel translation.
      keep_first(r, ctx.blit_image(BLPoint(100, 60), translucent, BLRectI(0, 0, 16, 16)));
      return r;
    }));

    INFO("Image blits: nearest quality with fractional translation and scaling");
    // One scene per blit so a difference can be attributed.
    for (uint32_t which = 0; which < 5; which++) {
      static const char* names[] = { "blit nearest: fractional translation", "blit nearest: 2x", "blit nearest: 0.5x", "blit nearest: sub rect scaled", "blit nearest: integer 2x" };
      EXPECT_TRUE(compare_scene(names[which], 200, 150, BL_FORMAT_PRGB32, BLIT_NEAREST_TOLERANCE, [which](BLContext& ctx) noexcept -> BLResult {
        BLResult r = BL_SUCCESS;
        BLImage translucent, opaque;
        keep_first(r, make_test_image(translucent, 48, 40, BL_FORMAT_PRGB32, 3u));
        keep_first(r, make_test_image(opaque, 32, 32, BL_FORMAT_XRGB32, 4u));

        keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
        keep_first(r, ctx.fill_all(BLRgba32(0xFF405060u)));
        keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));
        keep_first(r, ctx.set_pattern_quality(BL_PATTERN_QUALITY_NEAREST));

        switch (which) {
          case 0: keep_first(r, ctx.blit_image(BLPoint(10.5, 12.25), translucent)); break;
          // Scales are chosen so that pixel centers don't fall exactly on a texel boundary: there the CPU (32.32 fixed
          // point) and the GPU (float) may pick neighbouring texels, which is a known limit (plan.md Task 6.8a).
          case 1: keep_first(r, ctx.blit_image(BLRect(60.0, 10.0, 70.37, 58.13), translucent)); break;
          case 2: keep_first(r, ctx.blit_image(BLRect(20.0, 70.0, 16.0, 16.0), opaque)); break;
          case 3: keep_first(r, ctx.blit_image(BLRect(100.0, 100.0, 61.3, 37.7), opaque, BLRectI(4, 4, 24, 24))); break;
          case 4: keep_first(r, ctx.blit_image(BLRect(60.0, 10.0, 96.0, 80.0), translucent)); break;
        }
        return r;
      }));
    }
  }

  INFO("Pattern styles: PAD extend on fills and strokes, with the style transform");
  {
    EXPECT_TRUE(compare_scene("pattern style", 200, 150, BL_FORMAT_PRGB32, 3, [](BLContext& ctx) noexcept -> BLResult {
      BLResult r = BL_SUCCESS;
      BLImage translucent, opaque;
      keep_first(r, make_test_image(translucent, 64, 64, BL_FORMAT_PRGB32, 5u));
      keep_first(r, make_test_image(opaque, 40, 40, BL_FORMAT_XRGB32, 6u));

      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF203040u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

      // Pattern placed with its own matrix (whole pixel translation), filling shapes inside and outside the image.
      BLPattern p1(translucent, BL_EXTEND_MODE_PAD, BLMatrix2D::make_translation(20.0, 10.0));
      keep_first(r, ctx.fill_rect(20, 10, 64, 64, p1));
      keep_first(r, ctx.fill_circle(52, 42, 30, p1));                                         // Edges come from PAD.

      BLPattern p2(opaque, BLRectI(5, 5, 30, 30), BL_EXTEND_MODE_PAD, BLMatrix2D::make_translation(110.0, 20.0));
      keep_first(r, ctx.set_fill_style(p2));
      keep_first(r, ctx.fill_round_rect(105, 15, 60, 50, 10));

      // The style follows the user transform.
      keep_first(r, ctx.save());
      keep_first(r, ctx.translate(30, 80));
      keep_first(r, ctx.set_fill_style(BLPattern(translucent, BL_EXTEND_MODE_PAD)));
      keep_first(r, ctx.fill_rect(0, 0, 50, 50));
      keep_first(r, ctx.restore());

      keep_first(r, ctx.set_global_alpha(0.6));
      keep_first(r, ctx.set_stroke_style(BLPattern(translucent, BL_EXTEND_MODE_PAD, BLMatrix2D::make_translation(100.0, 80.0))));
      keep_first(r, ctx.set_stroke_width(12.0));
      keep_first(r, ctx.stroke_circle(130, 105, 28));
      return r;
    }));
  }

  INFO("Pattern styles: bilinear quality (the default), all extend modes, affine transforms");
  {
    // One scene per case so a difference can be attributed. Case 0..8 = the nine extend modes (fractional translation +
    // scale, default bilinear quality), then rotation, shear, a downscale and nearest quality with REPEAT / REFLECT.
    static const char* names[] = {
      "bilinear PAD", "bilinear REPEAT", "bilinear REFLECT", "bilinear PAD_X_REPEAT_Y", "bilinear PAD_X_REFLECT_Y",
      "bilinear REPEAT_X_PAD_Y", "bilinear REPEAT_X_REFLECT_Y", "bilinear REFLECT_X_PAD_Y", "bilinear REFLECT_X_REPEAT_Y",
      "bilinear rotated REPEAT", "bilinear sheared REFLECT", "bilinear downscale REPEAT", "nearest rotated REPEAT",
      "bilinear fractional translation", "bilinear blit scaled", "bilinear blit rotated style"
    };
    for (uint32_t which = 0; which < 16; which++) {
      EXPECT_TRUE(compare_scene(names[which], 200, 150, BL_FORMAT_PRGB32, BILINEAR_TOLERANCE, [which](BLContext& ctx) noexcept -> BLResult {
        BLResult r = BL_SUCCESS;
        BLImage translucent, opaque;
        keep_first(r, make_test_image(translucent, 37, 29, BL_FORMAT_PRGB32, 7u));
        keep_first(r, make_test_image(opaque, 40, 40, BL_FORMAT_XRGB32, 8u));

        keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
        keep_first(r, ctx.fill_all(BLRgba32(0xFF203040u)));
        keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

        if (which < 9) {
          // Scale 1.37 with a fractional offset, so every texel is a blend and the pattern repeats a few times.
          BLMatrix2D m = BLMatrix2D::make_scaling(1.37, 1.37);
          m.translate(-20.35, 7.65);
          keep_first(r, ctx.fill_rect(10, 10, 180, 130, BLPattern(translucent, BLExtendMode(which), m)));
        }
        else if (which == 9) {
          BLMatrix2D m = BLMatrix2D::make_rotation(0.6);
          m.translate(60.3, 10.2);
          keep_first(r, ctx.fill_circle(100, 75, 65, BLPattern(translucent, BL_EXTEND_MODE_REPEAT, m)));
        }
        else if (which == 10) {
          BLMatrix2D m(1.2, 0.0, 0.5, 1.1, 5.25, 3.75);
          keep_first(r, ctx.fill_round_rect(BLRoundRect(10, 10, 180, 130, 20), BLPattern(opaque, BL_EXTEND_MODE_REFLECT, m)));
        }
        else if (which == 11) {
          BLMatrix2D m = BLMatrix2D::make_scaling(0.43, 0.61);
          m.translate(3.2, 1.7);
          keep_first(r, ctx.fill_rect(10, 10, 180, 130, BLPattern(opaque, BL_EXTEND_MODE_REPEAT, m)));
        }
        else if (which == 12) {
          keep_first(r, ctx.set_pattern_quality(BL_PATTERN_QUALITY_NEAREST));
          BLMatrix2D m = BLMatrix2D::make_rotation(-0.4);
          m.translate(100.3, 5.2);
          keep_first(r, ctx.fill_rect(10, 10, 180, 130, BLPattern(translucent, BL_EXTEND_MODE_REPEAT, m)));
        }
        else if (which == 13) {
          // Translation only: the 1/256 weights are quantized the same way as on the CPU.
          keep_first(r, ctx.fill_rect(10, 10, 180, 130, BLPattern(translucent, BL_EXTEND_MODE_REPEAT, BLMatrix2D::make_translation(3.37, 9.81))));
          keep_first(r, ctx.blit_image(BLPoint(30.5, 40.25), opaque));
        }
        else if (which == 14) {
          keep_first(r, ctx.blit_image(BLRect(20.0, 15.0, 90.7, 61.3), translucent));
          keep_first(r, ctx.blit_image(BLRect(110.0, 80.0, 25.3, 33.1), opaque, BLRectI(4, 4, 30, 30)));
        }
        else {
          keep_first(r, ctx.rotate(0.3, 100.0, 75.0));
          keep_first(r, ctx.set_fill_style(BLPattern(opaque, BL_EXTEND_MODE_PAD_X_REPEAT_Y)));
          keep_first(r, ctx.fill_rect(40, 30, 100, 80));
        }
        return r;
      }));
    }

    // Unsupported combinations are still reported.
    BLImage image, a8;
    EXPECT_SUCCESS(image.create(8, 8, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(a8.create(8, 8, BL_FORMAT_A8));
    BLImage target;
    EXPECT_SUCCESS(target.create(16, 16, BL_FORMAT_PRGB32));
    BLContext ctx;
    EXPECT_SUCCESS(begin_d3d12(ctx, target));
    EXPECT_EQ(ctx.fill_all(BLPattern(a8, BL_EXTEND_MODE_REPEAT, BLMatrix2D::make_rotation(0.5))), bl_make_error(BL_ERROR_NOT_IMPLEMENTED));
    EXPECT_SUCCESS(ctx.fill_all(BLPattern(image, BL_EXTEND_MODE_REFLECT, BLMatrix2D::make_rotation(0.5))));
    EXPECT_SUCCESS(ctx.end());
  }

  INFO("Gradient styles: linear, radial and conic, all extend modes, transforms, quality");
  {
    // One scene per case so a difference can be attributed.
    static const char* names[] = {
      "linear PAD", "linear REPEAT", "linear REFLECT",
      "radial PAD", "radial REPEAT", "radial REFLECT",
      "conic", "conic repeat 2.5 rotated user transform",
      "linear with gradient + user transform", "radial focal radius sheared",
      "gradient stroke with global alpha", "linear DITHER REFLECT", "radial DITHER", "conic DITHER",
      "SMOOTH quality", "solid + empty gradient", "radial focal near the border", "gradient SRC_COPY clipped"
    };
    for (uint32_t which = 0; which < 18; which++) {
      const uint32_t allowed = which == 16 ? GRADIENT_SINGULAR_PIXELS : 0u;
      EXPECT_TRUE(compare_scene_allowing(names[which], 200, 150, BL_FORMAT_PRGB32, GRADIENT_TOLERANCE, allowed, [which](BLContext& ctx) noexcept -> BLResult {
        BLResult r = BL_SUCCESS;
        keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
        keep_first(r, ctx.fill_all(BLRgba32(0xFF203040u)));
        keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

        // Several stops, some translucent, so neighbouring table entries differ.
        auto add_stops = [](BLGradient& g) noexcept {
          g.add_stop(0.00, BLRgba32(0xFFFF0000u));
          g.add_stop(0.30, BLRgba32(0x8000FF00u));
          g.add_stop(0.65, BLRgba32(0xFF0000FFu));
          g.add_stop(1.00, BLRgba32(0xC0FFFF80u));
        };

        const BLExtendMode extend = BLExtendMode(which % 3u);
        if (which < 3) {
          BLGradient g(BLLinearGradientValues(40.3, 30.7, 95.2, 70.1), extend);
          add_stops(g);
          keep_first(r, ctx.fill_rect(10, 10, 180, 130, g));
        }
        else if (which < 6) {
          BLGradient g(BLRadialGradientValues(100.0, 75.0, 82.5, 60.25, 38.0), extend);
          add_stops(g);
          keep_first(r, ctx.fill_rect(10, 10, 180, 130, g));
        }
        else if (which == 6) {
          BLGradient g(BLConicGradientValues(97.5, 72.3, 0.7));
          add_stops(g);
          keep_first(r, ctx.fill_circle(100, 75, 70, g));
        }
        else if (which == 7) {
          BLGradient g(BLConicGradientValues(0.0, 0.0, -0.3, 2.5));
          add_stops(g);
          keep_first(r, ctx.translate(100.0, 75.0));
          keep_first(r, ctx.rotate(0.45));
          keep_first(r, ctx.set_fill_style(g));
          keep_first(r, ctx.fill_rect(-90, -65, 180, 130));
        }
        else if (which == 8) {
          BLGradient g(BLLinearGradientValues(0.0, 0.0, 30.0, 0.0), BL_EXTEND_MODE_REFLECT);
          add_stops(g);
          g.rotate(0.8);
          g.scale(1.3, 0.7);
          keep_first(r, ctx.translate(20.5, 15.25));
          keep_first(r, ctx.scale(1.1));
          keep_first(r, ctx.fill_round_rect(BLRoundRect(0, 0, 150, 110, 15), g));
        }
        else if (which == 9) {
          BLGradient g(BLRadialGradientValues(0.0, 0.0, 12.0, -6.0, 45.0, 9.0), BL_EXTEND_MODE_REPEAT);
          add_stops(g);
          g.set_transform(BLMatrix2D(1.0, 0.2, -0.35, 0.9, 100.0, 75.0));
          keep_first(r, ctx.fill_rect(10, 10, 180, 130, g));
        }
        else if (which == 10) {
          BLGradient g(BLLinearGradientValues(20.0, 20.0, 180.0, 130.0));
          add_stops(g);
          keep_first(r, ctx.set_global_alpha(0.6));
          keep_first(r, ctx.set_stroke_width(14.0));
          keep_first(r, ctx.set_stroke_style(g));
          keep_first(r, ctx.stroke_circle(100, 75, 50));
          keep_first(r, ctx.set_stroke_alpha(0.5));
          keep_first(r, ctx.stroke_line(15, 140, 185, 15));
        }
        else if (which >= 11 && which <= 13) {
          keep_first(r, ctx.set_gradient_quality(BL_GRADIENT_QUALITY_DITHER));
          // Two stops far apart in a long gradient, where dithering visibly changes the 8 bit result.
          BLGradient g;
          if (which == 11)
            g.create(BLLinearGradientValues(10.0, 0.0, 120.0, 40.0), BL_EXTEND_MODE_REFLECT);
          else if (which == 12)
            g.create(BLRadialGradientValues(90.0, 70.0, 110.0, 80.0, 90.0), BL_EXTEND_MODE_PAD);
          else
            g.create(BLConicGradientValues(100.0, 75.0, 1.1));
          g.add_stop(0.0, BLRgba32(0xFF102030u));
          g.add_stop(0.5, BLRgba32(0xC0283848u));
          g.add_stop(1.0, BLRgba32(0xFF182838u));
          keep_first(r, ctx.fill_rect(10, 10, 180, 130, g));
        }
        else if (which == 14) {
          keep_first(r, ctx.set_gradient_quality(BL_GRADIENT_QUALITY_SMOOTH));
          BLGradient g(BLRadialGradientValues(70.0, 60.0, 80.0, 70.0, 60.0), BL_EXTEND_MODE_REFLECT);
          add_stops(g);
          keep_first(r, ctx.fill_circle(100, 75, 65, g));
        }
        else if (which == 15) {
          BLGradient solid(BLLinearGradientValues(0, 0, 100, 0));
          solid.add_stop(0.5, BLRgba32(0x80FF8040u));
          keep_first(r, ctx.fill_rect(20, 20, 80, 60, solid));
          BLGradient empty(BLLinearGradientValues(0, 0, 100, 0));
          keep_first(r, ctx.fill_rect(60, 50, 100, 80, empty));     // Draws nothing.
        }
        else if (which == 16) {
          // The focal point is within 0.5 of the circle, the CPU moves it slightly (same here).
          BLGradient g(BLRadialGradientValues(100.0, 75.0, 100.0 + 49.8, 75.0, 50.0), BL_EXTEND_MODE_PAD);
          add_stops(g);
          keep_first(r, ctx.fill_rect(10, 10, 180, 130, g));
        }
        else {
          BLGradient g(BLLinearGradientValues(0.0, 150.0, 200.0, 0.0), BL_EXTEND_MODE_REPEAT);
          add_stops(g);
          keep_first(r, ctx.clip_to_rect(30, 20, 120, 100));
          keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
          keep_first(r, ctx.fill_circle(100, 75, 60, g));
        }
        return r;
      }));
    }
  }

  INFO("Text: fill and stroke via glyph outlines, one path per run");
  {
    BLFontData font_data;
    BLFontFace face;
    EXPECT_SUCCESS(font_data.create_from_data(resource_abeezee_regular_ttf, sizeof(resource_abeezee_regular_ttf)));
    EXPECT_SUCCESS(face.create_from_data(font_data, 0));

    static const char* names[] = {
      "text small sizes", "text large sizes", "text rotated + scaled", "text gradient", "text pattern",
      "text clipped + global alpha", "text stroke", "text stroke BEFORE + scaled", "text utf16 + utf32",
      "text glyph run", "text paragraph", "text fractional + integer origins"
    };
    for (uint32_t which = 0; which < 12; which++) {
      EXPECT_TRUE(compare_scene(names[which], 320, 200, BL_FORMAT_PRGB32, TEXT_TOLERANCE, [which, &face](BLContext& ctx) noexcept -> BLResult {
        BLResult r = BL_SUCCESS;
        static const char kText[] = "The quick brown fox jumps over the lazy dog 0123456789";
        BLFont f8, f11, f14, f20, f36, f72;
        keep_first(r, f8.create_from_face(face, 8.0f));
        keep_first(r, f11.create_from_face(face, 11.0f));
        keep_first(r, f14.create_from_face(face, 14.0f));
        keep_first(r, f20.create_from_face(face, 20.0f));
        keep_first(r, f36.create_from_face(face, 36.0f));
        keep_first(r, f72.create_from_face(face, 72.0f));

        keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
        keep_first(r, ctx.fill_all(BLRgba32(0xFFF4F4F0u)));
        keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));
        keep_first(r, ctx.set_fill_style(BLRgba32(0xFF101820u)));

        switch (which) {
          case 0:
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 20), f8, kText));
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 45), f11, kText));
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 75), f14, kText));
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 110), f20, kText));
            break;
          case 1:
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 50), f36, "Blend2D gpq"));
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 160), f72, "Ag&@"));
            break;
          case 2:
            keep_first(r, ctx.translate(30, 40));
            keep_first(r, ctx.rotate(0.3));
            keep_first(r, ctx.scale(1.5, 1.2));
            keep_first(r, ctx.fill_utf8_text(BLPoint(0, 0), f14, "Rotated and scaled text"));
            break;
          case 3: {
            BLGradient g(BLLinearGradientValues(0, 40, 300, 160));
            g.add_stop(0.0, BLRgba32(0xFFFF0000u));
            g.add_stop(0.5, BLRgba32(0xFF00A000u));
            g.add_stop(1.0, BLRgba32(0xFF0000FFu));
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 80), f36, "Gradient", SIZE_MAX, g));
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 150), f36, "text fill", SIZE_MAX, g));
            break;
          }
          case 4: {
            BLImage image;
            keep_first(r, make_test_image(image, 32, 32, BL_FORMAT_XRGB32, 9u));
            BLPattern p(image, BL_EXTEND_MODE_REPEAT);
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 120), f72, "Pat", SIZE_MAX, p));
            break;
          }
          case 5:
            keep_first(r, ctx.clip_to_rect(20, 30, 200, 90));
            keep_first(r, ctx.set_global_alpha(0.6));
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 70), f36, "Clipped text"));
            keep_first(r, ctx.fill_utf8_text(BLPoint(4, 110), f20, kText, SIZE_MAX, BLRgba32(0xC0A02020u)));
            break;
          case 6:
            keep_first(r, ctx.set_stroke_width(1.5));
            keep_first(r, ctx.stroke_utf8_text(BLPoint(4, 60), f36, "Stroked", SIZE_MAX, BLRgba32(0xFF2040A0u)));
            keep_first(r, ctx.set_stroke_width(0.8));
            keep_first(r, ctx.stroke_utf8_text(BLPoint(4, 120), f20, "thin stroke text", SIZE_MAX, BLRgba32(0xFF802020u)));
            break;
          case 7: {
            BLStrokeOptions so;
            so.width = 1.2;
            so.transform_order = BL_STROKE_TRANSFORM_ORDER_BEFORE;
            keep_first(r, ctx.set_stroke_options(so));
            keep_first(r, ctx.scale(2.0, 1.4));
            keep_first(r, ctx.stroke_utf8_text(BLPoint(4, 50), f20, "Before", SIZE_MAX, BLRgba32(0xFF206020u)));
            break;
          }
          case 8: {
            static const uint16_t u16[] = { 'U', 'T', 'F', '-', '1', '6', ' ', 0x00C5, 0x00E9 };
            static const uint32_t u32[] = { 'U', 'T', 'F', '-', '3', '2', ' ', 0x00D8, 0x00FC };
            keep_first(r, ctx.fill_utf16_text(BLPoint(4, 60), f36, u16, 9));
            keep_first(r, ctx.fill_utf32_text(BLPoint(4, 130), f36, u32, 9));
            break;
          }
          case 9: {
            BLGlyphBuffer gb;
            keep_first(r, gb.set_utf8_text("Glyph run"));
            keep_first(r, f36.shape(gb));
            keep_first(r, ctx.fill_glyph_run(BLPoint(10, 80), f36, gb.glyph_run()));
            keep_first(r, ctx.stroke_glyph_run(BLPoint(10, 150), f36, gb.glyph_run(), BLRgba32(0xFF0000A0u)));
            break;
          }
          case 10:
            for (int line = 0; line < 13; line++)
              keep_first(r, ctx.fill_utf8_text(BLPoint(4, 14 + line * 14.5), f11, kText));
            break;
          default:
            keep_first(r, ctx.fill_utf8_text(BLPoint(4.3, 40.7), f14, "fractional origin"));
            keep_first(r, ctx.fill_utf8_text(BLPointI(4, 80), f14, "integer origin"));
            keep_first(r, ctx.fill_utf8_text(BLPointI(4, 120), f14, "integer origin rgba32", SIZE_MAX, BLRgba32(0xFF0080FFu)));
            break;
        }
        return r;
      }));
    }

    // Errors and empty input, like the raster context.
    BLImage target;
    EXPECT_SUCCESS(target.create(16, 16, BL_FORMAT_PRGB32));
    BLContext ctx;
    EXPECT_SUCCESS(begin_d3d12(ctx, target));
    BLFont invalid;
    EXPECT_EQ(ctx.fill_utf8_text(BLPoint(0, 0), invalid, "x"), bl_make_error(BL_ERROR_FONT_NOT_INITIALIZED));
    EXPECT_EQ(ctx.stroke_utf8_text(BLPoint(0, 0), invalid, "x"), bl_make_error(BL_ERROR_FONT_NOT_INITIALIZED));
    BLFont font;
    EXPECT_SUCCESS(font.create_from_face(face, 12.0f));
    EXPECT_SUCCESS(ctx.fill_utf8_text(BLPoint(0, 10), font, ""));
    EXPECT_SUCCESS(ctx.end());
  }

  INFO("Stroke frames: origins, transforms, both transform orders (same frames as the raster context)");
  {
    // Measured (plan.md Task 6.7b): max diff 4 (3 pixels in two scenes), rasterizer rounding on edges.
    for (uint32_t which = 0; which < 10; which++) {
      EXPECT_TRUE(compare_scene("stroke frames", 300, 200, BL_FORMAT_PRGB32, 4, [which](BLContext& ctx) noexcept -> BLResult {
        BLResult r = BL_SUCCESS;
        BLPath p;
        p.move_to(0, -40);
        for (int i = 1; i < 5; i++) {
          const double a = 6.283185307179586 * double((i * 2) % 5) / 5.0 - 1.5707963;
          p.line_to(40.0 * cos(a), 40.0 * sin(a));
        }
        p.close();
        p.move_to(-30, 50);
        p.quad_to(0, 10, 30, 50);
        p.cubic_to(40, 70, -40, 90, -30, 50);

        keep_first(r, ctx.fill_all(BLRgba32(0xFFF4F4F0u)));
        keep_first(r, ctx.set_stroke_style(BLRgba32(0xFF1030A0u)));
        keep_first(r, ctx.set_stroke_width(2.0));
        switch (which) {
          case 0: keep_first(r, ctx.stroke_path(BLPoint(100.3, 60.6), p)); break;
          case 1: keep_first(r, ctx.translate(150, 60)); keep_first(r, ctx.scale(2.5)); keep_first(r, ctx.set_stroke_width(0.8)); keep_first(r, ctx.stroke_path(p)); break;
          case 2: keep_first(r, ctx.translate(150, 100)); keep_first(r, ctx.rotate(0.7)); keep_first(r, ctx.scale(1.7, 1.1)); keep_first(r, ctx.stroke_path(p)); break;
          case 3: keep_first(r, ctx.set_stroke_transform_order(BL_STROKE_TRANSFORM_ORDER_BEFORE)); keep_first(r, ctx.translate(120, 70)); keep_first(r, ctx.scale(2.0, 1.3)); keep_first(r, ctx.stroke_path(p)); break;
          case 4: keep_first(r, ctx.set_stroke_transform_order(BL_STROKE_TRANSFORM_ORDER_BEFORE)); keep_first(r, ctx.translate(160.25, 95.5)); keep_first(r, ctx.rotate(-0.5)); keep_first(r, ctx.stroke_path(BLPoint(10.5, 5.25), p)); break;
          case 5: keep_first(r, ctx.translate(20.5, 10.5)); keep_first(r, ctx.scale(1.8, 1.2)); keep_first(r, ctx.set_stroke_width(1.3)); keep_first(r, ctx.stroke_round_rect(BLRoundRect(5, 5, 150, 120, 25))); break;
          case 6: keep_first(r, ctx.set_stroke_transform_order(BL_STROKE_TRANSFORM_ORDER_BEFORE)); keep_first(r, ctx.translate(150, 100)); keep_first(r, ctx.scale(2.2, 1.1)); keep_first(r, ctx.stroke_circle(BLCircle(0, 0, 40))); break;
          case 7: keep_first(r, ctx.set_stroke_width(0.6)); keep_first(r, ctx.translate(0.37, 0.37)); keep_first(r, ctx.stroke_path(BLPoint(150, 70), p)); break;
          case 8: keep_first(r, ctx.set_stroke_width(9.0)); keep_first(r, ctx.set_stroke_join(BL_STROKE_JOIN_MITER_CLIP)); keep_first(r, ctx.translate(150, 100)); keep_first(r, ctx.scale(0.6));
                  keep_first(r, ctx.stroke_path(BLPoint(-100, -60), p)); keep_first(r, ctx.stroke_path(BLPoint(100, 60), p)); break;
          default: keep_first(r, ctx.set_stroke_width(5.0)); keep_first(r, ctx.set_stroke_join(BL_STROKE_JOIN_BEVEL)); keep_first(r, ctx.set_stroke_caps(BL_STROKE_CAP_ROUND));
                   keep_first(r, ctx.translate(150, 100)); keep_first(r, ctx.rotate(0.4)); keep_first(r, ctx.stroke_path(p)); break;
        }
        return r;
      }));
    }
  }

  INFO("Tile boxes: passes limited to the draw's tiles, clips cutting paths on every side (Task 6.9a)");
  {
    static const char* names[] = {
      "box: clip cuts the left side", "box: clip cuts top and bottom", "box: clip cuts the right side",
      "box: path partly outside the target", "box: path outside the clip", "box: huge coordinates",
      "box: even-odd with nested contours cut by clips", "box: many small draws across the target",
      "box: stroke and text cut by clips"
    };
    for (uint32_t which = 0; which < 9; which++) {
      EXPECT_TRUE(compare_scene(names[which], 300, 200, BL_FORMAT_PRGB32, 4, [which](BLContext& ctx) noexcept -> BLResult {
        BLResult r = BL_SUCCESS;
        BLPath star;
        star.move_to(150, 10);
        for (int i = 1; i < 5; i++) {
          const double a = 6.283185307179586 * double((i * 2) % 5) / 5.0 - 1.5707963;
          star.line_to(150 + 95 * cos(a), 105 + 95 * sin(a));
        }
        star.close();
        star.add_circle(BLCircle(150, 105, 30));

        keep_first(r, ctx.fill_all(BLRgba32(0xFFF4F4F0u)));
        switch (which) {
          case 0:
            // The winding of the parts left of the clip must still reach the visible tiles.
            keep_first(r, ctx.clip_to_rect(BLRectI(160, 0, 140, 200)));
            keep_first(r, ctx.fill_path(star, BLRgba32(0xFF2040A0u)));
            keep_first(r, ctx.restore_clipping());
            keep_first(r, ctx.clip_to_rect(BLRectI(97, 20, 23, 160)));
            keep_first(r, ctx.fill_circle(BLCircle(60, 100, 70), BLRgba32(0xC0A02020u)));
            break;
          case 1:
            keep_first(r, ctx.clip_to_rect(BLRectI(0, 61, 300, 37)));
            keep_first(r, ctx.fill_path(star, BLRgba32(0xFF2040A0u)));
            keep_first(r, ctx.restore_clipping());
            keep_first(r, ctx.clip_to_rect(BLRectI(0, 150, 300, 17)));
            keep_first(r, ctx.fill_path(star, BLRgba32(0xC0A02020u)));
            break;
          case 2:
            keep_first(r, ctx.clip_to_rect(BLRectI(0, 0, 133, 200)));
            keep_first(r, ctx.fill_path(star, BLRgba32(0xFF2040A0u)));
            break;
          case 3:
            keep_first(r, ctx.fill_circle(BLCircle(-20, 90, 70), BLRgba32(0xFF2040A0u)));
            keep_first(r, ctx.fill_circle(BLCircle(310, -10, 60), BLRgba32(0xFFA02020u)));
            keep_first(r, ctx.fill_circle(BLCircle(150, 230, 50), BLRgba32(0xFF20A040u)));
            break;
          case 4:
            // Nothing of the circle is inside the clip: the draw is dropped, the rest is drawn.
            keep_first(r, ctx.clip_to_rect(BLRectI(200, 100, 100, 100)));
            keep_first(r, ctx.fill_circle(BLCircle(60, 50, 40), BLRgba32(0xFF2040A0u)));
            keep_first(r, ctx.fill_rect(BLRect(180.5, 80.5, 60, 60), BLRgba32(0xFFA02020u)));
            break;
          case 5: {
            // Vertices far outside of the target (and of the int range): the box is the clip's tiles.
            BLPath p;
            p.move_to(-1e7, -1e7);
            p.line_to(1e7, 50);
            p.line_to(150, 1e9);
            p.close();
            keep_first(r, ctx.fill_path(p, BLRgba32(0xC02040A0u)));
            keep_first(r, ctx.clip_to_rect(BLRectI(100, 40, 120, 100)));
            keep_first(r, ctx.fill_rect(BLRect(-5e8, 60, 1e9, 30.5), BLRgba32(0xC0A02020u)));
            break;
          }
          case 6:
            keep_first(r, ctx.set_fill_rule(BL_FILL_RULE_EVEN_ODD));
            keep_first(r, ctx.clip_to_rect(BLRectI(131, 0, 169, 113)));
            keep_first(r, ctx.fill_path(star, BLRgba32(0xFF2040A0u)));
            keep_first(r, ctx.restore_clipping());
            keep_first(r, ctx.clip_to_rect(BLRectI(0, 113, 147, 87)));
            keep_first(r, ctx.fill_path(star, BLRgba32(0xFFA02020u)));
            break;
          case 7:
            for (int i = 0; i < 300; i++)
              keep_first(r, ctx.fill_circle(BLCircle(5.5 + (i % 30) * 10.0, 5.25 + (i / 30) * 20.0, 4.3), BLRgba32(0xFF000000u | (uint32_t(i) * 2654435761u & 0xFFFFFFu))));
            break;
          default:
            keep_first(r, ctx.clip_to_rect(BLRectI(40, 30, 211, 141)));
            keep_first(r, ctx.set_stroke_width(7.0));
            keep_first(r, ctx.stroke_path(star, BLRgba32(0xFF2040A0u)));
            keep_first(r, ctx.fill_rect(BLRect(0.5, 90.5, 299, 20), BLRgba32(0x80A02020u)));
            break;
        }
        return r;
      }));
    }
  }

  INFO("Batching: more draws than fit in one batch, several batches in flight, flushes in between");
  {
    // 1500 draws are 6 batches of 256 over 3 slots, so every slot is reused. Overlapping translucent circles make the
    // result depend on the order of the draws, and flush() without SYNC in the middle only hands the batch over.
    EXPECT_TRUE(compare_scene("many draws", 160, 120, BL_FORMAT_PRGB32, 5, [](BLContext& ctx) noexcept -> BLResult {
      BLResult r = BL_SUCCESS;
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF203040u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));
      for (uint32_t i = 0; i < 1500; i++) {
        const double cx = double((i * 53u) % 160u);
        const double cy = double((i * 29u) % 120u);
        const uint32_t color = 0x30000000u | ((i * 0x9E3779B1u) & 0x00FFFFFFu);
        keep_first(r, ctx.fill_circle(cx, cy, 6.0 + double(i % 5), BLRgba32(color)));
        if (i % 400u == 399u)
          keep_first(r, ctx.flush(BL_CONTEXT_FLUSH_NO_FLAGS));
      }
      return r;
    }));
  }

  INFO("Batching: draws that exhaust the transient memory are resubmitted in batches");
  {
    // Each of these paths reserves tens of MB of scratch memory (thousands of curves), so the 128MB ring cannot hold a
    // few of them and the context has to submit the batch and wait for the oldest one in the middle of the sequence.
    EXPECT_TRUE(compare_scene("heavy draws", 512, 384, BL_FORMAT_PRGB32, 5, [](BLContext& ctx) noexcept -> BLResult {
      BLResult r = BL_SUCCESS;
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
      keep_first(r, ctx.fill_all(BLRgba32(0xFF000000u)));
      keep_first(r, ctx.set_comp_op(BL_COMP_OP_SRC_OVER));

      for (uint32_t draw = 0; draw < 10; draw++) {
        BLPath path;
        for (uint32_t i = 0; i < 1000; i++) {
          const double cx = double((i * 37u + draw * 101u) % 512u);
          const double cy = double((i * 91u + draw * 59u) % 384u);
          path.add_circle(BLCircle(cx, cy, 2.0 + double(i % 4)));
        }
        keep_first(r, ctx.fill_path(path, BLRgba32(0x50FFFFFFu - draw * 0x00040404u)));
      }
      return r;
    }));
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
