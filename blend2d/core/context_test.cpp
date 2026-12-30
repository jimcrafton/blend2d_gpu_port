// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST)

#include <blend2d/core/context_p.h>
#include <blend2d/core/gradient_p.h>
#include <blend2d/core/image_p.h>
#include <blend2d/core/pattern_p.h>
#include <blend2d/core/runtime.h>

// bl::Context - Tests
// ===================

namespace bl {
namespace Tests {

static void test_context_state(BLContext& ctx) {
  // Prepare non-solid styles.
  BLGradient gradient;
  EXPECT_SUCCESS(gradient.create(BLLinearGradientValues(0.0, 0.0, 0.0, 100.0)));
  EXPECT_SUCCESS(gradient.add_stop(0.0, BLRgba32(0x00000000u)));
  EXPECT_SUCCESS(gradient.add_stop(1.0, BLRgba32(0xFF0000FFu)));

  BLImage image(16, 16, BL_FORMAT_PRGB32);
  BLPattern pattern(image);

  INFO("Testing state management of global composition options");
  {
    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_ATOP));
    EXPECT_SUCCESS(ctx.set_global_alpha(0.5));

    EXPECT_EQ(ctx.comp_op(), BL_COMP_OP_SRC_ATOP);
    EXPECT_EQ(ctx.global_alpha(), 0.5);

    EXPECT_SUCCESS(ctx.save());
    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_MULTIPLY));
    EXPECT_SUCCESS(ctx.set_global_alpha(0.9));
    EXPECT_EQ(ctx.comp_op(), BL_COMP_OP_MULTIPLY);
    EXPECT_EQ(ctx.global_alpha(), 0.9);
    EXPECT_SUCCESS(ctx.restore());

    EXPECT_EQ(ctx.comp_op(), BL_COMP_OP_SRC_ATOP);
    EXPECT_EQ(ctx.global_alpha(), 0.5);

    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_OVER));
    EXPECT_SUCCESS(ctx.set_global_alpha(1.0));
  }

  INFO("Testing state management of global, fill, and stroke alpha values");
  {
    EXPECT_SUCCESS(ctx.set_global_alpha(0.5));
    EXPECT_SUCCESS(ctx.set_fill_alpha(0.3));
    EXPECT_SUCCESS(ctx.set_stroke_alpha(0.4));

    EXPECT_EQ(ctx.global_alpha(), 0.5);
    EXPECT_EQ(ctx.fill_alpha(), 0.3);
    EXPECT_EQ(ctx.stroke_alpha(), 0.4);

    EXPECT_SUCCESS(ctx.save());

    EXPECT_SUCCESS(ctx.set_global_alpha(1.0));
    EXPECT_SUCCESS(ctx.set_fill_alpha(0.7));
    EXPECT_SUCCESS(ctx.set_stroke_alpha(0.8));

    EXPECT_EQ(ctx.global_alpha(), 1.0);
    EXPECT_EQ(ctx.fill_alpha(), 0.7);
    EXPECT_EQ(ctx.stroke_alpha(), 0.8);

    EXPECT_SUCCESS(ctx.restore());

    EXPECT_EQ(ctx.global_alpha(), 0.5);
    EXPECT_EQ(ctx.fill_alpha(), 0.3);
    EXPECT_EQ(ctx.stroke_alpha(), 0.4);

    EXPECT_SUCCESS(ctx.set_global_alpha(0.1));
    EXPECT_SUCCESS(ctx.set_fill_alpha(1.0));
    EXPECT_SUCCESS(ctx.set_stroke_alpha(0.9));

    EXPECT_EQ(ctx.global_alpha(), 0.1);
    EXPECT_EQ(ctx.fill_alpha(), 1.0);
    EXPECT_EQ(ctx.stroke_alpha(), 0.9);
  }

  INFO("Testing state management of styles (Rgba, Rgba32, Rgba64)");
  {
    BLRgba32 rgba32;
    BLRgba64 rgba64;

    // Initial style.
    BLRgba fill_color(0.1f, 0.2f, 0.3f, 0.4f);
    BLRgba stroke_color(0.5f, 0.6f, 0.7f, 0.8f);

    EXPECT_SUCCESS(ctx.set_fill_style(fill_color));
    EXPECT_SUCCESS(ctx.set_stroke_style(stroke_color));

    BLVar fill_style_var;
    BLVar stroke_style_var;

    EXPECT_SUCCESS(ctx.get_fill_style(fill_style_var));
    EXPECT_SUCCESS(ctx.get_stroke_style(stroke_style_var));

    EXPECT_TRUE(fill_style_var.is_rgba());
    EXPECT_TRUE(stroke_style_var.is_rgba());

    EXPECT_EQ(fill_style_var.as<BLRgba>(), fill_color);
    EXPECT_EQ(stroke_style_var.as<BLRgba>(), stroke_color);

    // Save and change the style.
    {
      EXPECT_SUCCESS(ctx.save());
      BLRgba new_fill_color(0.9f, 0.8f, 0.7f, 0.6f);
      BLRgba new_stroke_color(0.7f, 0.6f, 0.5f, 0.4f);

      EXPECT_SUCCESS(ctx.set_fill_style(new_fill_color));
      EXPECT_SUCCESS(ctx.set_stroke_style(new_stroke_color));

      EXPECT_SUCCESS(ctx.get_fill_style(fill_style_var));
      EXPECT_SUCCESS(ctx.get_stroke_style(stroke_style_var));

      EXPECT_TRUE(fill_style_var.is_rgba());
      EXPECT_TRUE(stroke_style_var.is_rgba());

      EXPECT_EQ(fill_style_var.as<BLRgba>(), new_fill_color);
      EXPECT_EQ(stroke_style_var.as<BLRgba>(), new_stroke_color);

      EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0xFFEEDDCCu)));
      EXPECT_SUCCESS(ctx.set_stroke_style(BLRgba64(0x9999AAAABBBBCCCCu)));

      EXPECT_SUCCESS(ctx.get_fill_style(fill_style_var));
      EXPECT_SUCCESS(ctx.get_stroke_style(stroke_style_var));

      EXPECT_TRUE(fill_style_var.is_rgba32());
      EXPECT_TRUE(stroke_style_var.is_rgba64());

      EXPECT_SUCCESS(fill_style_var.to_rgba32(&rgba32));
      EXPECT_SUCCESS(stroke_style_var.to_rgba64(&rgba64));

      EXPECT_EQ(rgba32, BLRgba32(0xFFEEDDCCu));
      EXPECT_EQ(rgba64, BLRgba64(0x9999AAAABBBBCCCCu));
      EXPECT_SUCCESS(ctx.restore());
    }

    // Now we should observe the initial style that was active before save().
    EXPECT_SUCCESS(ctx.get_fill_style(fill_style_var));
    EXPECT_SUCCESS(ctx.get_stroke_style(stroke_style_var));

    EXPECT_TRUE(fill_style_var.is_rgba());
    EXPECT_TRUE(stroke_style_var.is_rgba());

    EXPECT_EQ(fill_style_var.as<BLRgba>(), fill_color);
    EXPECT_EQ(stroke_style_var.as<BLRgba>(), stroke_color);
  }

  INFO("Testing state management of styles (Rgba32, Gradient)");
  {
    BLRgba32 rgba32;

    BLVar fill_style_var;
    BLVar stroke_style_var;

    // Initial style.
    EXPECT_SUCCESS(ctx.set_fill_style(gradient));
    EXPECT_SUCCESS(ctx.set_stroke_style(BLRgba32(0x44332211u)));

    EXPECT_SUCCESS(ctx.get_fill_style(fill_style_var));
    EXPECT_SUCCESS(ctx.get_stroke_style(stroke_style_var));

    EXPECT_TRUE(fill_style_var.is_gradient());
    EXPECT_TRUE(stroke_style_var.is_rgba32());

    EXPECT_EQ(fill_style_var.as<BLGradient>(), gradient);
    EXPECT_SUCCESS(stroke_style_var.to_rgba32(&rgba32));
    EXPECT_EQ(rgba32, BLRgba32(0x44332211u));

    // Save and change the style.
    {
      EXPECT_SUCCESS(ctx.save());
      EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0xFFFFFFFFu)));
      EXPECT_SUCCESS(ctx.set_stroke_style(BLRgba32(0x00000000u)));

      EXPECT_SUCCESS(ctx.get_fill_style(fill_style_var));
      EXPECT_SUCCESS(ctx.get_stroke_style(stroke_style_var));

      EXPECT_TRUE(fill_style_var.is_rgba32());
      EXPECT_TRUE(stroke_style_var.is_rgba32());

      EXPECT_SUCCESS(fill_style_var.to_rgba32(&rgba32));
      EXPECT_EQ(rgba32, BLRgba32(0xFFFFFFFFu));

      EXPECT_SUCCESS(stroke_style_var.to_rgba32(&rgba32));
      EXPECT_EQ(rgba32, BLRgba32(0x00000000u));
      EXPECT_SUCCESS(ctx.restore());
    }

    // Now we should observe the initial style that was active before save().
    EXPECT_SUCCESS(ctx.get_fill_style(fill_style_var));
    EXPECT_SUCCESS(ctx.get_stroke_style(stroke_style_var));

    EXPECT_TRUE(fill_style_var.is_gradient());
    EXPECT_TRUE(stroke_style_var.is_rgba32());

    EXPECT_EQ(fill_style_var.as<BLGradient>(), gradient);
    EXPECT_SUCCESS(stroke_style_var.to_rgba32(&rgba32));
    EXPECT_EQ(rgba32, BLRgba32(0x44332211u));
  }

  INFO("Testing fill and stroke style swapping (Rgba32)");
  {
    BLRgba32 a(0xFF000000u);
    BLRgba32 b(0xFFFFFFFFu);

    double alphaA = 0.5;
    double alphaB = 0.7;

    BLVar va;
    BLVar vb;

    BLRgba32 vaRgba32;
    BLRgba32 vbRgba32;

    EXPECT_SUCCESS(ctx.set_fill_style(a));
    EXPECT_SUCCESS(ctx.set_stroke_style(b));

    ctx.set_fill_alpha(alphaA);
    ctx.set_stroke_alpha(alphaB);

    // Swap styles twice - first time to swap, second time to revert the swap.
    for (uint32_t i = 0; i < 2; i++) {
      for (uint32_t j = 0; j < 2; j++) {
        BLContextStyleSwapMode mode = BLContextStyleSwapMode(j);

        EXPECT_SUCCESS(ctx.swap_styles(mode));
        EXPECT_SUCCESS(ctx.get_fill_style(va));
        EXPECT_SUCCESS(ctx.get_stroke_style(vb));

        EXPECT_TRUE(va.is_rgba32());
        EXPECT_TRUE(vb.is_rgba32());
        EXPECT_SUCCESS(va.to_rgba32(&vaRgba32));
        EXPECT_SUCCESS(vb.to_rgba32(&vbRgba32));

        BLInternal::swap(a, b);
        EXPECT_EQ(a, vaRgba32);
        EXPECT_EQ(b, vbRgba32);

        if (mode == BL_CONTEXT_STYLE_SWAP_MODE_STYLES_WITH_ALPHA) {
          BLInternal::swap(alphaA, alphaB);
          EXPECT_EQ(ctx.fill_alpha(), alphaA);
          EXPECT_EQ(ctx.stroke_alpha(), alphaB);
        }
      }
    }
  }

  INFO("Testing fill and stroke style swapping (Gradient, Pattern)");
  {
    BLVar va;
    BLVar vb;

    EXPECT_SUCCESS(ctx.set_fill_style(gradient));
    EXPECT_SUCCESS(ctx.set_stroke_style(pattern));

    // First swap.
    EXPECT_SUCCESS(ctx.swap_styles(BL_CONTEXT_STYLE_SWAP_MODE_STYLES));
    EXPECT_SUCCESS(ctx.get_fill_style(va));
    EXPECT_SUCCESS(ctx.get_stroke_style(vb));

    EXPECT_TRUE(va.is_pattern());
    EXPECT_TRUE(vb.is_gradient());

    EXPECT_EQ(va.as<BLPattern>(), pattern);
    EXPECT_EQ(vb.as<BLGradient>(), gradient);

    // Second swap.
    EXPECT_SUCCESS(ctx.swap_styles(BL_CONTEXT_STYLE_SWAP_MODE_STYLES));
    EXPECT_SUCCESS(ctx.get_fill_style(va));
    EXPECT_SUCCESS(ctx.get_stroke_style(vb));

    EXPECT_TRUE(va.is_gradient());
    EXPECT_TRUE(vb.is_pattern());

    EXPECT_EQ(va.as<BLGradient>(), gradient);
    EXPECT_EQ(vb.as<BLPattern>(), pattern);
  }

  INFO("Testing state management of fill options");
  {
    BLFillRule initial_fill_rule = ctx.fill_rule();

    EXPECT_SUCCESS(ctx.save());

    EXPECT_SUCCESS(ctx.set_fill_rule(BL_FILL_RULE_EVEN_ODD));
    EXPECT_EQ(ctx.fill_rule(), BL_FILL_RULE_EVEN_ODD);

    EXPECT_SUCCESS(ctx.set_fill_rule(BL_FILL_RULE_NON_ZERO));
    EXPECT_EQ(ctx.fill_rule(), BL_FILL_RULE_NON_ZERO);

    EXPECT_SUCCESS(ctx.set_fill_rule(
      initial_fill_rule == BL_FILL_RULE_NON_ZERO
        ? BL_FILL_RULE_EVEN_ODD
        : BL_FILL_RULE_NON_ZERO));
    EXPECT_SUCCESS(ctx.restore());

    EXPECT_EQ(ctx.fill_rule(), initial_fill_rule);
  }

  INFO("Testing state management of stroke options");
  {
    BLArray<double> dashes;
    dashes.append(1.0, 2.0, 3.0, 4.0);

    EXPECT_SUCCESS(ctx.save());

    EXPECT_SUCCESS(ctx.set_stroke_width(2.0));
    EXPECT_EQ(ctx.stroke_width(), 2.0);

    EXPECT_SUCCESS(ctx.set_stroke_miter_limit(10.0));
    EXPECT_EQ(ctx.stroke_miter_limit(), 10.0);

    EXPECT_SUCCESS(ctx.set_stroke_join(BL_STROKE_JOIN_ROUND));
    EXPECT_EQ(ctx.stroke_join(), BL_STROKE_JOIN_ROUND);

    EXPECT_SUCCESS(ctx.set_stroke_start_cap(BL_STROKE_CAP_ROUND_REV));
    EXPECT_EQ(ctx.stroke_start_cap(), BL_STROKE_CAP_ROUND_REV);

    EXPECT_SUCCESS(ctx.set_stroke_end_cap(BL_STROKE_CAP_TRIANGLE_REV));
    EXPECT_EQ(ctx.stroke_end_cap(), BL_STROKE_CAP_TRIANGLE_REV);

    EXPECT_SUCCESS(ctx.set_stroke_dash_array(dashes));
    EXPECT_EQ(ctx.stroke_dash_array(), dashes);

    EXPECT_SUCCESS(ctx.set_stroke_dash_offset(5.0));
    EXPECT_EQ(ctx.stroke_dash_offset(), 5.0);

    BLStrokeOptions opt = ctx.stroke_options();
    EXPECT_EQ(opt, ctx.stroke_options());
    EXPECT_EQ(opt.width, 2.0);
    EXPECT_EQ(opt.miter_limit, 10.0);
    EXPECT_EQ(BLStrokeJoin(opt.join), BL_STROKE_JOIN_ROUND);
    EXPECT_EQ(BLStrokeCap(opt.caps[BL_STROKE_CAP_POSITION_START]), BL_STROKE_CAP_ROUND_REV);
    EXPECT_EQ(BLStrokeCap(opt.caps[BL_STROKE_CAP_POSITION_END]), BL_STROKE_CAP_TRIANGLE_REV);
    EXPECT_EQ(opt.dash_array, dashes);
    EXPECT_EQ(opt.dash_offset, 5.0);

    EXPECT_SUCCESS(ctx.restore());

    EXPECT_SUCCESS(ctx.save());
    EXPECT_SUCCESS(ctx.set_stroke_options(opt));
    EXPECT_EQ(ctx.stroke_width(), 2.0);
    EXPECT_EQ(ctx.stroke_miter_limit(), 10.0);
    EXPECT_EQ(ctx.stroke_join(), BL_STROKE_JOIN_ROUND);
    EXPECT_EQ(ctx.stroke_start_cap(), BL_STROKE_CAP_ROUND_REV);
    EXPECT_EQ(ctx.stroke_end_cap(), BL_STROKE_CAP_TRIANGLE_REV);
    EXPECT_EQ(ctx.stroke_dash_array(), dashes);
    EXPECT_EQ(ctx.stroke_dash_offset(), 5.0);

    BLStrokeOptions opt2 = ctx.stroke_options();
    EXPECT_EQ(opt, opt2);

    EXPECT_SUCCESS(ctx.restore());
  }

  INFO("Testing state management of transformations");
  {
    BLMatrix2D transform = BLMatrix2D::make_scaling(2.0);
    EXPECT_SUCCESS(ctx.apply_transform(transform));
    EXPECT_EQ(ctx.user_transform(), transform);
    EXPECT_EQ(ctx.meta_transform(), BLMatrix2D::make_identity());

    EXPECT_SUCCESS(ctx.save());
    EXPECT_SUCCESS(ctx.user_to_meta());
    EXPECT_EQ(ctx.meta_transform(), transform);
    EXPECT_EQ(ctx.user_transform(), BLMatrix2D::make_identity());
    EXPECT_SUCCESS(ctx.restore());

    EXPECT_EQ(ctx.user_transform(), transform);
    EXPECT_EQ(ctx.meta_transform(), BLMatrix2D::make_identity());

    EXPECT_SUCCESS(ctx.reset_transform());
    EXPECT_EQ(ctx.user_transform(), BLMatrix2D::make_identity());
  }
}

// NOTE: The purpose of these tests is to see whether the render call is clipped properly and that there is no out
// of bounds access or a failed assertion. The tests on CI are run with sanitizers so NaNs, Infs, and other extremely
// high numbers are great to verify whether we are not hitting UB in places where FetchData is initialized.
static void test_context_blit_fill_clip(BLContext& ctx) {
  const double kNaN = Math::nan<double>();
  const double kInf = Math::inf<double>();

  int cw = int(ctx.target_width());
  int ch = int(ctx.target_height());
  int sw = 23;
  int sh = 23;
  BLImage sprite(sw, sh, BL_FORMAT_PRGB32);

  {
    BLContext sctx(sprite);
    sctx.fill_all(BLRgba32(0xFFFFFFFF));
  }

  BLMatrix2D matrix_data[] = {
    BLMatrix2D::make_identity(),
    BLMatrix2D::make_translation(11.3, 11.9),
    BLMatrix2D::make_scaling(100.0, 100.0),
    BLMatrix2D::make_scaling(-100.0, -100.0),
    BLMatrix2D::make_scaling(1, 0.000001),
    BLMatrix2D::make_scaling(0.000001, 1),
    BLMatrix2D::make_scaling(0.000001, 0.000001),
    BLMatrix2D::make_scaling(1e-20, 1e-20),
    BLMatrix2D::make_scaling(1e-100, 1e-100),
  };

  BLPointI pointIData[] = {
    BLPointI(        0,         0),
    BLPointI(        0,        -1),
    BLPointI(       -1,         0),
    BLPointI(       -1,        -1),
    BLPointI(        0,    ch - 1),
    BLPointI(   cw - 1,         0),
    BLPointI(   cw - 1,    ch - 1),
    BLPointI(        0,   -sh + 1),
    BLPointI(  -sw + 1,         0),
    BLPointI(  -sw + 1,   -sh + 1),
    BLPointI(INT32_MIN,         0),
    BLPointI(INT32_MIN,        -1),
    BLPointI(        0, INT32_MIN),
    BLPointI(       -1, INT32_MIN),
    BLPointI(INT32_MIN, INT32_MIN),
    BLPointI(INT32_MAX,         0),
    BLPointI(INT32_MAX,        -1),
    BLPointI(        0, INT32_MAX),
    BLPointI(       -1, INT32_MAX),
    BLPointI(INT32_MAX, INT32_MAX)
  };

  BLPoint pointDData[] = {
    BLPoint(       0.0,       0.0),
    BLPoint(       0.0,       0.3),
    BLPoint(       0.3,       0.0),
    BLPoint(       0.3,       0.3),
    BLPoint(       0.0,       100),
    BLPoint(       100,       0.0),
    BLPoint(       100,       100),
    BLPoint(       0.0,  -sh+1e-1),
    BLPoint(       0.0,  -sh+1e-2),
    BLPoint(       0.0,  -sh+1e-3),
    BLPoint(       0.0,  -sh+1e-4),
    BLPoint(       0.0,  -sh+1e-5),
    BLPoint(       0.0,  -sh+1e-6),
    BLPoint(       0.0,  -sh+1e-7),
    BLPoint(         0,     -sh+1),
    BLPoint(  -sw+1e-1,       0.0),
    BLPoint(  -sw+1e-2,       0.0),
    BLPoint(  -sw+1e-3,       0.0),
    BLPoint(  -sw+1e-4,       0.0),
    BLPoint(  -sw+1e-5,       0.0),
    BLPoint(  -sw+1e-6,       0.0),
    BLPoint(  -sw+1e-7,       0.0),
    BLPoint(     -sw+1,         0),
    BLPoint(         0,    ch-0.1),
    BLPoint(         0,   ch-0.01),
    BLPoint(         0,  ch-0.001),
    BLPoint(         0, ch-0.0001),
    BLPoint(         0,ch-0.00001),
    BLPoint(    cw-0.1,         0),
    BLPoint(   cw-0.01,         0),
    BLPoint(  cw-0.001,         0),
    BLPoint( cw-0.0001,         0),
    BLPoint(cw-0.00001,         0),
    BLPoint(cw-0.00001,ch-0.00001),
    BLPoint(   -1000.0,       0.0),
    BLPoint(-1000000.0,       0.0),
    BLPoint(       0.0,   -1000.0),
    BLPoint(       0.0,-1000000.0),
    BLPoint(   -1000.0,   -1000.0),
    BLPoint(-1000000.0,-1000000.0),
    BLPoint(     -1e50,     -1e50),
    BLPoint(    -1e100,    -1e100),
    BLPoint(    -1e200,    -1e200),
    BLPoint(      1e50,      1e50),
    BLPoint(     1e100,     1e100),
    BLPoint(     1e200,     1e200),
    BLPoint(      kInf,       0.0),
    BLPoint(       0.0,      kInf),
    BLPoint(      kInf,      kInf),
    BLPoint(     -kInf,       0.0),
    BLPoint(       0.0,     -kInf),
    BLPoint(     -kInf,     -kInf),
    BLPoint(      kNaN,       0.0),
    BLPoint(       0.0,      kNaN),
    BLPoint(      kNaN,      kNaN)
  };

  BLSizeI sizeIData[] = {
    BLSizeI(       sw,       sh),
    BLSizeI(   sw / 2,   sh / 2),
    BLSizeI(        1,        1),
    BLSizeI(        0,        0),
    BLSizeI(        0,INT32_MIN),
    BLSizeI(INT32_MIN,        0),
    BLSizeI(INT32_MIN,INT32_MIN),
    BLSizeI(        0,INT32_MAX),
    BLSizeI(INT32_MAX,        0),
    BLSizeI(INT32_MAX,INT32_MAX)
  };

  BLSize sizeDData[] = {
    BLSize(       sw,       sh),
    BLSize(   sw / 2,   sh / 2),
    BLSize(      1.0,      1.0),
    BLSize(      0.0,      0.0),
    BLSize(      0.0,       sh),
    BLSize(       sw,      0.0),
    BLSize(      0.1,      0.1),
    BLSize(  0.00001,       sh),
    BLSize(       sw,  0.00001),
    BLSize(  0.00001,  0.00001),
    BLSize(0.0000001,0.0000001),
    BLSize( -0.00001,       sh),
    BLSize(       sw, -0.00001),
    BLSize( -0.00001, -0.00001),
    BLSize(       sw,     1e40),
    BLSize(       sw,     1e80),
    BLSize(       sw,    1e120),
    BLSize(       sw,    1e160),
    BLSize(       sw,    1e200),
    BLSize(     1e40,       sh),
    BLSize(     1e80,       sh),
    BLSize(    1e120,       sh),
    BLSize(    1e160,       sh),
    BLSize(    1e200,       sh),
    BLSize(     kInf,       sh),
    BLSize(     kInf,       sh),
    BLSize(     kInf,     kInf),
    BLSize(       sw,    -kInf),
    BLSize(    -kInf,       sh),
    BLSize(    -kInf,    -kInf),
    BLSize(       sw,     kNaN),
    BLSize(     kNaN,       sh),
    BLSize(     kNaN,     kNaN)
  };

  INFO("Testing fill clipping");

  ctx.clear_all();

  for (size_t i = 0; i < BL_ARRAY_SIZE(matrix_data); i++) {
    ctx.set_transform(matrix_data[i]);
    ctx.set_fill_style(BLRgba32(0xFFFFFFFF));

    for (size_t j = 0; j < BL_ARRAY_SIZE(pointIData); j++) {
      for (size_t k = 0; k < BL_ARRAY_SIZE(sizeIData); k++) {
        ctx.fill_rect(BLRectI(pointIData[j].x, pointIData[j].y, sizeIData[k].w, sizeIData[k].h));
      }
    }

    for (size_t j = 0; j < BL_ARRAY_SIZE(pointDData); j++) {
      for (size_t k = 0; k < BL_ARRAY_SIZE(sizeDData); k++) {
        ctx.fill_rect(BLRect(pointDData[j].x, pointDData[j].y, sizeDData[k].w, sizeDData[k].h));
      }
    }
  }

  INFO("Testing blit clipping");

  ctx.clear_all();

  for (size_t i = 0; i < BL_ARRAY_SIZE(matrix_data); i++) {
    ctx.set_transform(matrix_data[i]);

    for (size_t j = 0; j < BL_ARRAY_SIZE(pointIData); j++) {
      ctx.blit_image(pointIData[j], sprite);
      for (size_t k = 0; k < BL_ARRAY_SIZE(sizeIData); k++) {
        ctx.blit_image(BLRectI(pointIData[j].x, pointIData[j].y, sizeIData[k].w, sizeIData[k].h), sprite);
      }
    }

    for (size_t j = 0; j < BL_ARRAY_SIZE(pointDData); j++) {
      ctx.blit_image(pointDData[j], sprite);
      for (size_t k = 0; k < BL_ARRAY_SIZE(sizeDData); k++) {
        ctx.blit_image(BLRect(pointDData[j].x, pointDData[j].y, sizeDData[k].w, sizeDData[k].h), sprite);
      }
    }
  }
}

static void render_fill_mask(BLImage& dst, const BLImage& mask, uint32_t thread_count, double global_alpha) {
  BLContextCreateInfo create_info {};
  create_info.thread_count = thread_count;

  EXPECT_SUCCESS(dst.create(mask.width(), mask.height(), BL_FORMAT_PRGB32));

  BLContext ctx;
  EXPECT_SUCCESS(ctx.begin(dst, create_info));
  EXPECT_SUCCESS(ctx.clear_all());
  EXPECT_SUCCESS(ctx.set_global_alpha(global_alpha));
  EXPECT_SUCCESS(ctx.fill_mask(BLPointI(0, 0), mask, BLRgba32(0xFFFFFFFFu)));
  EXPECT_SUCCESS(ctx.end());
}

// Global alpha must be applied to A8 masks regardless of whether the rendering is synchronous or asynchronous.
static void test_context_fill_mask_threads() {
  INFO("Testing fill_mask with global alpha and various thread counts");

  constexpr int kSize = 256;
  static constexpr uint32_t thread_counts[] = { 0, 1, 2, 4 };
  static constexpr double alpha_values[] = { 1.0, 0.5 };

  BLImage ramp_mask;
  BLImage full_mask;
  BLImageData ramp_data;
  BLImageData full_data;

  EXPECT_SUCCESS(ramp_mask.create(kSize, kSize, BL_FORMAT_A8));
  EXPECT_SUCCESS(full_mask.create(kSize, kSize, BL_FORMAT_A8));
  EXPECT_SUCCESS(ramp_mask.make_mutable(&ramp_data));
  EXPECT_SUCCESS(full_mask.make_mutable(&full_data));

  for (int y = 0; y < kSize; y++) {
    uint8_t* ramp_line = static_cast<uint8_t*>(ramp_data.pixel_data) + intptr_t(y) * ramp_data.stride;
    uint8_t* full_line = static_cast<uint8_t*>(full_data.pixel_data) + intptr_t(y) * full_data.stride;

    for (int x = 0; x < kSize; x++) {
      ramp_line[x] = uint8_t(x);
      full_line[x] = uint8_t(0xFF);
    }
  }

  for (double alpha : alpha_values) {
    BLImage reference;
    render_fill_mask(reference, ramp_mask, 0, alpha);

    uint32_t expected_pixel = alpha == 1.0 ? 0xFFFFFFFFu : 0x80808080u;

    for (uint32_t thread_count : thread_counts) {
      BLImage output;
      BLImageData output_data;

      render_fill_mask(output, ramp_mask, thread_count, alpha);
      EXPECT_TRUE(output.equals(reference))
        .message("fill_mask output differs from synchronous rendering (thread_count=%u alpha=%f)", thread_count, alpha);

      render_fill_mask(output, full_mask, thread_count, alpha);
      EXPECT_SUCCESS(output.get_data(&output_data));

      uint32_t pixel = *static_cast<const uint32_t*>(output_data.pixel_data);
      EXPECT_EQ(pixel, expected_pixel)
        .message("fill_mask pixel=0x%08X expected=0x%08X (thread_count=%u alpha=%f)", pixel, expected_pixel, thread_count, alpha);
    }
  }
}

// The rendering context must not retain the mask after the rendering has finished.
static void test_context_fill_mask_release() {
  INFO("Testing whether fill_mask releases the mask image");

  static uint32_t destroy_count;
  static constexpr uint32_t thread_counts[] = { 0, 1, 2, 4 };

  uint8_t mask_data[32 * 32];
  memset(mask_data, 0xFF, sizeof(mask_data));

  for (uint32_t thread_count : thread_counts) {
    destroy_count = 0;

    BLImage dst;
    BLImage mask;
    EXPECT_SUCCESS(dst.create(32, 32, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(mask.create_from_data(32, 32, BL_FORMAT_A8, mask_data, 32, BL_DATA_ACCESS_READ, [](void*, void*, void*) noexcept { destroy_count++; }, nullptr));

    BLContextCreateInfo create_info {};
    create_info.thread_count = thread_count;

    BLContext ctx;
    EXPECT_SUCCESS(ctx.begin(dst, create_info));
    EXPECT_SUCCESS(ctx.fill_mask(BLPointI(0, 0), mask, BLRgba32(0xFFFFFFFFu)));
    EXPECT_SUCCESS(ctx.fill_mask(BLPointI(5, 5), mask, BLRgba32(0xFF00FF00u)));
    EXPECT_SUCCESS(mask.reset());
    EXPECT_SUCCESS(ctx.end());

    EXPECT_EQ(destroy_count, 1u).message("mask destroyed %u times (thread_count=%u)", destroy_count, thread_count);
  }
}

// The rendering context must release all styles when it ends, even if there are saved states that were not restored.
static void test_context_style_release() {
  INFO("Testing whether styles are released when the rendering ends with saved states");

  static uint32_t destroy_count;
  static uint32_t pixel_data[8 * 8];

  // P - set pattern, C - set color, N - disable style, S - save, R - restore, F - fill and stroke.
  static const char* const sequences[] = {
    "PF", "SPF", "PSF", "PSPF", "PSCF", "PSNF", "SPSPF", "PSSPF", "PSPSCF", "SPSCSPF", "PSPRF", "PSPSPRF", "PSCSPRSF"
  };

  for (uint32_t thread_count = 0; thread_count <= 2; thread_count += 2) {
    for (const char* sequence : sequences) {
      uint32_t create_count = 0;
      destroy_count = 0;

      BLImage dst;
      EXPECT_SUCCESS(dst.create(32, 32, BL_FORMAT_PRGB32));

      BLContextCreateInfo create_info {};
      create_info.thread_count = thread_count;

      BLContext ctx;
      EXPECT_SUCCESS(ctx.begin(dst, create_info));

      for (const char* p = sequence; *p; p++) {
        // Each slot has its own image so each reference is accounted for.
        for (uint32_t slot = 0; slot <= BL_CONTEXT_STYLE_SLOT_MAX_VALUE; slot++) {
          if (*p == 'P') {
            BLImage image;
            EXPECT_SUCCESS(image.create_from_data(8, 8, BL_FORMAT_PRGB32, pixel_data, 8 * 4, BL_DATA_ACCESS_READ, [](void*, void*, void*) noexcept { destroy_count++; }, nullptr));
            EXPECT_SUCCESS(ctx.set_style(BLContextStyleSlot(slot), BLPattern(image)));
            create_count++;
          }
          else if (*p == 'C') {
            EXPECT_SUCCESS(ctx.set_style(BLContextStyleSlot(slot), BLRgba32(0xFFFFFFFFu)));
          }
          else if (*p == 'N') {
            EXPECT_SUCCESS(ctx.disable_style(BLContextStyleSlot(slot)));
          }
        }

        if (*p == 'S')
          EXPECT_SUCCESS(ctx.save());

        if (*p == 'R')
          EXPECT_SUCCESS(ctx.restore());

        if (*p == 'F') {
          EXPECT_SUCCESS(ctx.fill_rect(BLRect(1.0, 1.0, 20.0, 20.0)));
          EXPECT_SUCCESS(ctx.stroke_rect(BLRect(1.0, 1.0, 20.0, 20.0)));
        }
      }

      EXPECT_SUCCESS(ctx.end());
      EXPECT_EQ(destroy_count, create_count)
        .message("%u of %u images destroyed (sequence=%s thread_count=%u)", destroy_count, create_count, sequence, thread_count);
    }
  }
}

static void render_strokes_with_options(BLImage& dst, uint32_t thread_count) {
  BLContextCreateInfo create_info {};
  create_info.thread_count = thread_count;

  EXPECT_SUCCESS(dst.create(400, 400, BL_FORMAT_PRGB32));

  BLPath path;
  EXPECT_SUCCESS(path.move_to(20, 380));
  EXPECT_SUCCESS(path.cubic_to(100, -200, 250, 600, 380, 20));
  EXPECT_SUCCESS(path.quad_to(300, 390, 200, 200));

  BLContext ctx;
  EXPECT_SUCCESS(ctx.begin(dst, create_info));
  EXPECT_SUCCESS(ctx.clear_all());
  EXPECT_SUCCESS(ctx.set_stroke_width(20.0));
  EXPECT_SUCCESS(ctx.save());
  EXPECT_SUCCESS(ctx.stroke_path(path, BLRgba32(0x80FF0000u)));

  BLApproximationOptions options = ctx.approximation_options();
  options.offset_parameter = 0.9;
  EXPECT_SUCCESS(ctx.set_approximation_options(options));
  EXPECT_SUCCESS(ctx.stroke_path(path, BLRgba32(0x8000FF00u)));

  EXPECT_SUCCESS(ctx.restore());
  EXPECT_SUCCESS(ctx.stroke_path(path, BLRgba32(0x800000FFu)));
  EXPECT_SUCCESS(ctx.end());
}

// Approximation options that change between strokes must be used by asynchronous rendering as well.
static void test_context_stroke_options_threads() {
  INFO("Testing strokes with changing approximation options and various thread counts");

  static constexpr uint32_t thread_counts[] = { 1, 2, 4 };

  BLImage reference;
  render_strokes_with_options(reference, 0);

  for (uint32_t thread_count : thread_counts) {
    BLImage output;
    render_strokes_with_options(output, thread_count);
    EXPECT_TRUE(output.equals(reference))
      .message("Strokes differ from synchronous rendering (thread_count=%u)", thread_count);
  }
}

// Floating point images cannot be used as masks of an 8-bit render target at the moment. Everything that is supported is
// tested by `bl_test_context_float`.
static void test_context_prgb128f_refused() {
  INFO("Testing that unsupported uses of PRGB128F images are refused");

  BLImage float_img;
  EXPECT_SUCCESS(float_img.create(32, 32, BL_FORMAT_PRGB128F));

  static constexpr uint32_t create_flags[] = { BL_CONTEXT_CREATE_NO_FLAGS, BL_CONTEXT_CREATE_FLAG_DISABLE_JIT };

  for (uint32_t flags : create_flags) {
    for (uint32_t thread_count = 0; thread_count <= 2; thread_count++) {
      BLContextCreateInfo create_info {};
      create_info.flags = flags;
      create_info.thread_count = thread_count;

      BLContext float_ctx;
      EXPECT_SUCCESS(float_ctx.begin(float_img, create_info));
      EXPECT_SUCCESS(float_ctx.end());

      BLImage dst;
      BLImage reference;
      EXPECT_SUCCESS(dst.create(64, 64, BL_FORMAT_PRGB32));

      BLContext ctx;
      EXPECT_SUCCESS(ctx.begin(dst, create_info));
      EXPECT_SUCCESS(ctx.fill_all(BLRgba32(0xFF336699u)));
      EXPECT_SUCCESS(ctx.flush(BL_CONTEXT_FLUSH_SYNC));
      EXPECT_SUCCESS(reference.assign_deep(dst));

      // Integral translation and a generic transformation use different code paths.
      for (uint32_t i = 0; i < 2; i++) {
        EXPECT_EQ(ctx.fill_mask(BLPointI(1, 1), float_img), BL_ERROR_NOT_IMPLEMENTED);
        EXPECT_EQ(ctx.fill_mask(BLPoint(1.0, 1.0), float_img), BL_ERROR_NOT_IMPLEMENTED);
        EXPECT_EQ(ctx.fill_mask(BLPointI(1, 1), float_img, BLRgba32(0xFFFFFFFFu)), BL_ERROR_NOT_IMPLEMENTED);
        EXPECT_EQ(ctx.fill_mask(BLPoint(1.0, 1.0), float_img, BLRgba32(0xFFFFFFFFu)), BL_ERROR_NOT_IMPLEMENTED);

        BLGradient gradient(BLLinearGradientValues(0.0, 0.0, 32.0, 32.0));
        EXPECT_SUCCESS(gradient.add_stop(0.0, BLRgba32(0xFFFFFFFFu)));
        EXPECT_EQ(ctx.fill_mask(BLPointI(1, 1), float_img, gradient), BL_ERROR_NOT_IMPLEMENTED);
        EXPECT_EQ(ctx.fill_mask(BLPoint(1.0, 1.0), float_img, gradient), BL_ERROR_NOT_IMPLEMENTED);

        EXPECT_SUCCESS(ctx.rotate(0.3));
      }

      EXPECT_SUCCESS(ctx.end());
      EXPECT_TRUE(dst.equals(reference));
    }
  }

#if defined(BL_BUILD_OPT_GPU_D3D12)
  BLContextCreateInfo gpu_create_info {};
  gpu_create_info.flags = BL_CONTEXT_CREATE_FLAG_GPU_D3D12;

  BLContext gpu_ctx;
  EXPECT_NE(gpu_ctx.begin(float_img, gpu_create_info), BL_SUCCESS);
#endif
}

// Returns a premultiplied pixel that depends on the position, `min_alpha` of 255 makes all pixels opaque.
static BL_INLINE uint32_t comp_op_dst_pixel(int x, int y, uint32_t min_alpha) noexcept {
  uint32_t h = (uint32_t(x) * 2654435761u) ^ (uint32_t(y) * 2246822519u);
  h ^= h >> 15;

  uint32_t a = (h >> 24) | min_alpha;
  uint32_t r = ((h >> 16) & 0xFFu) * a / 255u;
  uint32_t g = ((h >>  8) & 0xFFu) * a / 255u;
  uint32_t b = ((h      ) & 0xFFu) * a / 255u;
  return BLRgba32(r, g, b, a).value;
}

static void comp_op_create_dst(BLImage& dst, int w, int h, BLFormat format) noexcept {
  BLImageData data;
  EXPECT_SUCCESS(dst.create(w, h, format));
  EXPECT_SUCCESS(dst.make_mutable(&data));

  for (int y = 0; y < h; y++) {
    uint8_t* line = static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride;
    for (int x = 0; x < w; x++) {
      if (format == BL_FORMAT_A8)
        line[x] = uint8_t(comp_op_dst_pixel(x, y, 0u) >> 24);
      else
        reinterpret_cast<uint32_t*>(line)[x] = comp_op_dst_pixel(x, y, format == BL_FORMAT_XRGB32 ? 0xFFu : 0x40u);
    }
  }
}

// Returns the maximum difference of components of two 8-bit images that have the same size and format.
static int max_pixel_diff(const BLImage& a, const BLImage& b) noexcept {
  BLImageData a_data;
  BLImageData b_data;
  EXPECT_SUCCESS(a.get_data(&a_data));
  EXPECT_SUCCESS(b.get_data(&b_data));

  int max_diff = 0;
  int row_size = a_data.size.w * (a_data.format == BL_FORMAT_A8 ? 1 : 4);

  for (int y = 0; y < a_data.size.h; y++) {
    const uint8_t* a_line = static_cast<const uint8_t*>(a_data.pixel_data) + intptr_t(y) * a_data.stride;
    const uint8_t* b_line = static_cast<const uint8_t*>(b_data.pixel_data) + intptr_t(y) * b_data.stride;

    for (int i = 0; i < row_size; i++) {
      // The unused byte of XRGB32 is ignored.
      if (a_data.format != BL_FORMAT_XRGB32 || (i & 3) != 3)
        max_diff = bl_max(max_diff, bl_abs(int(a_line[i]) - int(b_line[i])));
    }
  }

  return max_diff;
}

#if !defined(BL_BUILD_NO_JIT)
// Calls `fn` with the default runtime first, and then with an isolated JIT runtime for each supported CPU feature level.
template<typename Fn>
static void for_each_jit_cpu_level(Fn&& fn) {
  BLContextCreateInfo create_info {};
  fn(create_info);

#if defined(BL_JIT_ARCH_X86)
  static constexpr uint32_t x86_features[] = {
    BL_RUNTIME_CPU_FEATURE_X86_SSE2,
    BL_RUNTIME_CPU_FEATURE_X86_SSSE3,
    BL_RUNTIME_CPU_FEATURE_X86_SSE4_1,
    BL_RUNTIME_CPU_FEATURE_X86_AVX,
    BL_RUNTIME_CPU_FEATURE_X86_AVX2,
    BL_RUNTIME_CPU_FEATURE_X86_AVX512
  };

  BLRuntimeSystemInfo system_info {};
  EXPECT_SUCCESS(BLRuntime::query_system_info(&system_info));

  create_info.flags = BL_CONTEXT_CREATE_FLAG_ISOLATED_JIT_RUNTIME | BL_CONTEXT_CREATE_FLAG_OVERRIDE_CPU_FEATURES;
  for (uint32_t feature : x86_features) {
    if (system_info.cpu_features & feature) {
      create_info.cpu_features = feature;
      fn(create_info);
    }
  }
#endif // BL_JIT_ARCH_X86
}

static BL_INLINE uint32_t pin_light_component(uint32_t d, uint32_t s) noexcept {
  return s * 2u <= 255u ? bl_min(d, s * 2u) : bl_max(d, s * 2u - 255u);
}

// Draws all combinations of source and destination components with PIN_LIGHT, neither the source nor the destination has
// alpha. Each row has a single source color and all destination components, `span_width` is the width of each draw.
static void test_context_pin_light_opaque_with(const BLContextCreateInfo& create_info, uint32_t style, int span_width) {
  static constexpr int kWidth = 259;
  static constexpr int kHeight = 256;

  auto dst_pixel = [](uint32_t x) noexcept { return BLRgba32(x & 0xFFu, (x * 7u) & 0xFFu, 255u - (x & 0xFFu)); };
  auto src_pixel = [](uint32_t y) noexcept { return BLRgba32(y, (y * 3u) & 0xFFu, 255u - y); };

  BLImage dst;
  BLImage src;
  EXPECT_SUCCESS(dst.create(kWidth, kHeight, BL_FORMAT_XRGB32));
  EXPECT_SUCCESS(src.create(kWidth, kHeight, BL_FORMAT_XRGB32));

  BLImageData dst_data;
  BLImageData src_data;
  EXPECT_SUCCESS(dst.make_mutable(&dst_data));
  EXPECT_SUCCESS(src.make_mutable(&src_data));

  for (int y = 0; y < kHeight; y++) {
    uint32_t* dst_line = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(dst_data.pixel_data) + intptr_t(y) * dst_data.stride);
    uint32_t* src_line = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(src_data.pixel_data) + intptr_t(y) * src_data.stride);

    for (int x = 0; x < kWidth; x++) {
      dst_line[x] = dst_pixel(uint32_t(x)).value;
      src_line[x] = src_pixel(uint32_t(y)).value;
    }
  }

  BLContext ctx;
  EXPECT_SUCCESS(ctx.begin(dst, create_info));
  EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_PIN_LIGHT));

  for (int y = 0; y < kHeight; y++) {
    BLRgba32 color = src_pixel(uint32_t(y));
    BLGradient gradient(BLLinearGradientValues(0.0, 0.0, kWidth, 0.0));
    EXPECT_SUCCESS(gradient.add_stop(0.0, color));
    EXPECT_SUCCESS(gradient.add_stop(1.0, color));

    for (int x = 0; x < kWidth; x += span_width) {
      BLRectI rect(x, y, bl_min(span_width, kWidth - x), 1);
      switch (style) {
        case 0: EXPECT_SUCCESS(ctx.fill_rect(rect, color)); break;
        case 1: EXPECT_SUCCESS(ctx.fill_rect(rect, gradient)); break;
        case 2: EXPECT_SUCCESS(ctx.fill_rect(rect, BLPattern(src))); break;
        case 3: EXPECT_SUCCESS(ctx.blit_image(BLPointI(x, y), src, rect)); break;
      }
    }
  }

  EXPECT_SUCCESS(ctx.end());
  EXPECT_SUCCESS(dst.get_data(&dst_data));

  for (int y = 0; y < kHeight; y++) {
    const uint32_t* dst_line = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(dst_data.pixel_data) + intptr_t(y) * dst_data.stride);
    BLRgba32 s = src_pixel(uint32_t(y));

    for (int x = 0; x < kWidth; x++) {
      BLRgba32 d = dst_pixel(uint32_t(x));
      BLRgba32 expected(pin_light_component(d.r(), s.r()), pin_light_component(d.g(), s.g()), pin_light_component(d.b(), s.b()));

      // The unused byte of XRGB32 is ignored.
      EXPECT_EQ(dst_line[x] & 0x00FFFFFFu, expected.value & 0x00FFFFFFu)
        .message("PIN_LIGHT is wrong at [%d, %d] (cpu_features=0x%08X, style=%u, span_width=%d)",
          x, y, create_info.cpu_features, style, span_width);
    }
  }
}

// PIN_LIGHT without source and destination alpha used an instruction that doesn't exist with 512-bit vectors.
static void test_context_pin_light_opaque() {
  INFO("Testing PIN_LIGHT without source and destination alpha with various CPU features");

  static constexpr int span_widths[] = { 259, 7, 1 };

  for_each_jit_cpu_level([](const BLContextCreateInfo& create_info) {
    for (uint32_t style = 0; style < 4; style++) {
      for (int span_width : span_widths) {
        test_context_pin_light_opaque_with(create_info, style, span_width);
      }
    }
  });
}

// Fills a triangle with MINUS, which has a fully covered span of a different width in each row, and checks these spans.
static void test_context_minus_spans_with(const BLContextCreateInfo& create_info, BLFormat format, BLRgba32 color, bool use_gradient) {
  static constexpr int kSize = 80;
  static constexpr int kLeft = 3;

  BLImage dst;
  comp_op_create_dst(dst, kSize, kSize, format);

  BLPath path;
  EXPECT_SUCCESS(path.move_to(kLeft, 0));
  EXPECT_SUCCESS(path.line_to(kSize, kSize - kLeft));
  EXPECT_SUCCESS(path.line_to(kLeft, kSize - kLeft));
  EXPECT_SUCCESS(path.close());

  BLContext ctx;
  EXPECT_SUCCESS(ctx.begin(dst, create_info));
  EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_MINUS));

  if (use_gradient) {
    BLGradient gradient(BLLinearGradientValues(0.0, 0.0, kSize, 0.0));
    EXPECT_SUCCESS(gradient.add_stop(0.0, color));
    EXPECT_SUCCESS(gradient.add_stop(1.0, color));
    EXPECT_SUCCESS(ctx.fill_path(path, gradient));
  }
  else {
    EXPECT_SUCCESS(ctx.fill_path(path, color));
  }
  EXPECT_SUCCESS(ctx.end());

  BLImageData data;
  EXPECT_SUCCESS(dst.get_data(&data));

  uint32_t sa = color.a();
  uint32_t check_mask = format == BL_FORMAT_XRGB32 ? 0x00FFFFFFu : 0xFFFFFFFFu;

  // Dca' = Clamp(Dca - Sca) + Sca.(1 - Da)
  auto component = [](uint32_t d, uint32_t s, uint32_t da) noexcept {
    return (d > s ? d - s : 0u) + (s * (255u - da) + 127u) / 255u;
  };

  for (int y = 0; y < kSize - kLeft; y++) {
    const uint32_t* line = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);

    for (int x = kLeft; x < kLeft + y; x++) {
      BLRgba32 d(comp_op_dst_pixel(x, y, format == BL_FORMAT_XRGB32 ? 0xFFu : 0x40u));
      BLRgba32 expected(
        component(d.r(), (color.r() * sa + 127u) / 255u, d.a()),
        component(d.g(), (color.g() * sa + 127u) / 255u, d.a()),
        component(d.b(), (color.b() * sa + 127u) / 255u, d.a()),
        d.a() + (sa * (255u - d.a()) + 127u) / 255u);

      EXPECT_EQ(line[x] & check_mask, expected.value & check_mask)
        .message("MINUS is wrong at [%d, %d] (cpu_features=0x%08X, format=%u, color=0x%08X, gradient=%d)",
          x, y, create_info.cpu_features, uint32_t(format), color.value, int(use_gradient));
    }
  }
}

// MINUS changed the coverage of the pixels that follow, so AVX-512 pipelines skipped the interior of antialiased shapes.
static void test_context_minus_spans() {
  INFO("Testing MINUS with fully covered spans of antialiased shapes with various CPU features");

  for_each_jit_cpu_level([](const BLContextCreateInfo& create_info) {
    for (BLFormat format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32 }) {
      for (uint32_t color : { 0xFF305020u, 0x80804020u }) {
        test_context_minus_spans_with(create_info, format, BLRgba32(color), false);
        test_context_minus_spans_with(create_info, format, BLRgba32(color), true);
      }
    }
  });
}

// Draws a solid color with MINUS and a constant mask to an image that has all alpha values, one per row.
//
// The mask is either `alpha`, or a coverage of a half if `half_rows` is true (then `alpha` must be 1).
static void test_context_minus_solid_alpha_with(const BLContextCreateInfo& create_info, BLRgba32 color, double alpha, bool use_path, bool half_rows) {
  static constexpr int kWidth = 37;
  static constexpr int kHeight = 256;

  auto dst_pixel = [](int x, int y) noexcept {
    uint32_t a = uint32_t(y);
    uint32_t r = a * uint32_t(x) / uint32_t(kWidth - 1);
    return BLRgba32(r, a - r, a / 2u, a);
  };

  BLImage dst;
  BLImageData data;
  EXPECT_SUCCESS(dst.create(kWidth, kHeight, BL_FORMAT_PRGB32));
  EXPECT_SUCCESS(dst.make_mutable(&data));

  for (int y = 0; y < kHeight; y++) {
    uint32_t* line = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
    for (int x = 0; x < kWidth; x++) {
      line[x] = dst_pixel(x, y).value;
    }
  }

  BLContext ctx;
  EXPECT_SUCCESS(ctx.begin(dst, create_info));
  EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_MINUS));
  EXPECT_SUCCESS(ctx.set_fill_style(color));

  // Global alpha and fill alpha must have the same effect.
  EXPECT_SUCCESS(use_path ? ctx.set_fill_alpha(alpha) : ctx.set_global_alpha(alpha));

  int step = half_rows ? 1 : kHeight;
  double h = half_rows ? 0.5 : double(kHeight);

  for (int y = 0; y < kHeight; y += step) {
    if (use_path) {
      // The left and right edges are outside of the image.
      BLPath path;
      EXPECT_SUCCESS(path.move_to(-10.0, y));
      EXPECT_SUCCESS(path.line_to(kWidth + 10.0, y));
      EXPECT_SUCCESS(path.line_to(kWidth + 20.0, y + h));
      EXPECT_SUCCESS(path.line_to(-20.0, y + h));
      EXPECT_SUCCESS(path.close());
      EXPECT_SUCCESS(ctx.fill_path(path));
    }
    else {
      EXPECT_SUCCESS(ctx.fill_rect(0.0, y, kWidth, h));
    }
  }
  EXPECT_SUCCESS(ctx.end());
  EXPECT_SUCCESS(dst.get_data(&data));

  double m = half_rows ? 0.5 : alpha;
  double sa = double(color.a());

  // Dca' = (Clamp(Dca - Sca) + Sca.(1 - Da)).m + Dca.(1 - m)
  // Da'  = Da + Sa.m.(1 - Da)
  double max_diff = 0.0;
  for (int y = 0; y < kHeight; y++) {
    const uint32_t* line = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
    double inv_da = 1.0 - double(y) / 255.0;

    auto update = [&](uint32_t result, uint32_t d, uint32_t s) noexcept {
      double sca = double(s) * sa / 255.0;
      double expected = (bl_max(double(d) - sca, 0.0) + sca * inv_da) * m + double(d) * (1.0 - m);
      max_diff = bl_max(max_diff, bl_abs(double(result) - expected));
    };

    for (int x = 0; x < kWidth; x++) {
      BLRgba32 p(line[x]);
      BLRgba32 d = dst_pixel(x, y);

      update(p.r(), d.r(), color.r());
      update(p.g(), d.g(), color.g());
      update(p.b(), d.b(), color.b());
      max_diff = bl_max(max_diff, bl_abs(double(p.a()) - (double(y) + sa * m * inv_da)));
    }
  }

  // Intermediate results are rounded.
  EXPECT_LE(max_diff, 2.0)
    .message("MINUS is wrong (cpu_features=0x%08X, color=0x%08X, alpha=%g, path=%d, half_rows=%d, max_diff=%g)",
      create_info.cpu_features, color.value, alpha, int(use_path), int(half_rows), max_diff);
}

// The mask was ignored by the alpha channel of solid colors.
static void test_context_minus_solid_alpha() {
  INFO("Testing MINUS with solid colors that are not fully covered with various CPU features");

  for_each_jit_cpu_level([](const BLContextCreateInfo& create_info) {
    for (uint32_t color : { 0xFFB45A14u, 0x80804020u, 0x01FFFFFFu }) {
      for (bool use_path : { false, true }) {
        for (double alpha : { 1.0 / 255.0, 0.3, 0.6, 254.0 / 255.0, 1.0 }) {
          test_context_minus_solid_alpha_with(create_info, BLRgba32(color), alpha, use_path, false);
        }
        test_context_minus_solid_alpha_with(create_info, BLRgba32(color), 1.0, use_path, true);
      }
    }
  });
}

static void comp_op_draw_shapes(const BLContextCreateInfo& create_info, BLImage& dst, int w, BLFormat format, uint32_t comp_op, uint32_t style, double alpha, const BLImage& pattern_image) {
  comp_op_create_dst(dst, w, 100, format);

  BLContext ctx;
  EXPECT_SUCCESS(ctx.begin(dst, create_info));
  EXPECT_SUCCESS(ctx.set_comp_op(BLCompOp(comp_op)));
  EXPECT_SUCCESS(ctx.set_global_alpha(alpha));

  BLGradient gradient;
  switch (style) {
    case 0: EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0xFF305020u))); break;
    case 1: EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0x80804020u))); break;
    case 2: EXPECT_SUCCESS(gradient.create(BLLinearGradientValues(0.0, 0.0, 150.0, 40.0))); break;
    case 3: EXPECT_SUCCESS(gradient.create(BLRadialGradientValues(75.0, 50.0, 65.0, 45.0, 85.0))); break;
    case 4: EXPECT_SUCCESS(ctx.set_fill_style(BLPattern(pattern_image))); break;
  }

  if (style == 2 || style == 3) {
    EXPECT_SUCCESS(gradient.add_stop(0.0, BLRgba32(0xFF305020u)));
    EXPECT_SUCCESS(gradient.add_stop(1.0, BLRgba32(0x80C0F010u)));
    EXPECT_SUCCESS(ctx.set_fill_style(gradient));
  }

  // The last circle is clipped by the image.
  EXPECT_SUCCESS(ctx.fill_circle(20.3, 22.7, 7.4));
  EXPECT_SUCCESS(ctx.fill_circle(62.1, 31.6, 24.2));
  EXPECT_SUCCESS(ctx.fill_circle(135.8, 40.4, 33.9));

  BLPath path;
  EXPECT_SUCCESS(path.move_to(4.2, 58.1));
  EXPECT_SUCCESS(path.line_to(110.7, 70.3));
  EXPECT_SUCCESS(path.line_to(9.8, 97.6));
  EXPECT_SUCCESS(path.line_to(60.5, 50.9));
  EXPECT_SUCCESS(path.line_to(81.4, 95.2));
  EXPECT_SUCCESS(path.close());
  EXPECT_SUCCESS(ctx.fill_path(path));

  EXPECT_SUCCESS(ctx.end());
}

static void test_context_comp_op_cpu_levels_with(int w) {
  static constexpr int kRefWidth = 152;

  // Components are not rounded in the same way at all levels (measured: up to 6 with radial gradients, otherwise 1).
  static constexpr uint32_t kMaxDiff = 1;
  static constexpr uint32_t kMaxDiffRadial = 8;

  BLImage pattern_image(64, 64, BL_FORMAT_PRGB32);
  {
    BLContext ctx(pattern_image);
    EXPECT_SUCCESS(ctx.clear_all());
    EXPECT_SUCCESS(ctx.fill_all(BLRgba32(0x80A040E0u)));
    EXPECT_SUCCESS(ctx.fill_circle(32, 32, 20, BLRgba32(0xFF20C080u)));
    EXPECT_SUCCESS(ctx.end());
  }

  for (BLFormat format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 }) {
    for (uint32_t comp_op = 0; comp_op <= BL_COMP_OP_MAX_VALUE; comp_op++) {
      for (uint32_t style = 0; style < 5; style++) {
        for (double alpha : { 1.0, 0.6 }) {
          BLImage reference;
          BLImageData ref_data {};

          // The shapes don't depend on the width, so narrower images must have the same pixels.
          for_each_jit_cpu_level([&](const BLContextCreateInfo& create_info) {
            if (reference.is_empty()) {
              comp_op_draw_shapes(create_info, reference, kRefWidth, format, comp_op, style, alpha, pattern_image);
              EXPECT_SUCCESS(reference.get_data(&ref_data));
              if (w == kRefWidth)
                return;
            }

            BLImage dst;
            BLImageData dst_data;
            comp_op_draw_shapes(create_info, dst, w, format, comp_op, style, alpha, pattern_image);
            EXPECT_SUCCESS(dst.get_data(&dst_data));

            int bpp = format == BL_FORMAT_A8 ? 1 : 4;
            uint32_t max_diff = 0;

            for (int y = 0; y < dst.height(); y++) {
              const uint8_t* a = static_cast<const uint8_t*>(ref_data.pixel_data) + intptr_t(y) * ref_data.stride;
              const uint8_t* b = static_cast<const uint8_t*>(dst_data.pixel_data) + intptr_t(y) * dst_data.stride;

              for (int i = 0; i < dst.width() * bpp; i++) {
                // The unused byte of XRGB32 is ignored.
                if (format != BL_FORMAT_XRGB32 || (i & 3) != 3)
                  max_diff = bl_max(max_diff, uint32_t(bl_abs(int(a[i]) - int(b[i]))));
              }
            }

            EXPECT_LE(max_diff, style == 3 ? kMaxDiffRadial : kMaxDiff)
              .message("Different result (cpu_features=0x%08X, width=%d, format=%u, comp_op=%u, style=%u, alpha=%g, max_diff=%u)",
                create_info.cpu_features, w, uint32_t(format), comp_op, style, alpha, max_diff);
          });
        }
      }
    }
  }
}

static void test_context_comp_op_cpu_levels() {
  INFO("Testing antialiased shapes with all composition operators, each CPU feature level against the default one");

  // The last pixels of a row are drawn one by one if the width is not a multiple of 4. SSE pipelines used wrong source
  // pixels there (SRC_IN and SRC_OUT).
  for (int w = 149; w <= 152; w++) {
    test_context_comp_op_cpu_levels_with(w);
  }
}

// Draws to an A8 image that uses external `pixel_data`.
static void a8_draw_shapes(const BLContextCreateInfo& create_info, uint8_t* pixel_data, int w, int h, intptr_t stride, uint32_t style, const BLImage& mask) {
  BLImage dst;
  EXPECT_SUCCESS(dst.create_from_data(w, h, BL_FORMAT_A8, pixel_data, stride));

  BLContext ctx;
  EXPECT_SUCCESS(ctx.begin(dst, create_info));
  EXPECT_SUCCESS(ctx.set_comp_op(style == 1 ? BL_COMP_OP_CLEAR : BL_COMP_OP_SRC_COPY));

  if (style == 3) {
    EXPECT_SUCCESS(ctx.blit_image(BLPointI(1, 2), mask, BLRectI(3, 1, w - 2, h - 4)));
  }
  else {
    if (style == 2)
      EXPECT_SUCCESS(ctx.set_fill_style(BLPattern(mask)));
    else
      EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0xFF000000u)));

    // Both shapes are clipped by the image.
    EXPECT_SUCCESS(ctx.fill_circle(w * 0.5, 20.2, w * 0.45));
    EXPECT_SUCCESS(ctx.fill_triangle(0.0, 30.0, w, h, 0.0, h));
  }

  EXPECT_SUCCESS(ctx.end());
}

// Opaque fills of A8 images moved the destination pointer wrong if the address of a row was not a multiple of 4.
static void test_context_a8_row_alignment() {
  INFO("Testing A8 images with various widths and row alignments with various CPU features");

  static constexpr int kHeight = 70;
  static constexpr int kMaxWidth = 150;
  static constexpr intptr_t kRefStride = 160;
  static constexpr size_t kGuard = 1024;
  static constexpr uint8_t kBackground = 0x40;

  // Has a guard before and after the pixels, and space for the alignment and offset of the first pixel.
  static uint8_t ref_buffer[kRefStride * kHeight + 16];
  static uint8_t dst_buffer[kGuard * 2 + kMaxWidth * kHeight + 32];

  uint8_t* ref_data = IntOps::align_up(&ref_buffer[0], 16);
  uint8_t* dst_base = IntOps::align_up(&dst_buffer[kGuard], 16);

  BLImage mask(200, 100, BL_FORMAT_A8);
  BLImageData mask_data;
  EXPECT_SUCCESS(mask.make_mutable(&mask_data));

  for (int y = 0; y < mask.height(); y++) {
    for (int x = 0; x < mask.width(); x++) {
      static_cast<uint8_t*>(mask_data.pixel_data)[intptr_t(y) * mask_data.stride + x] = uint8_t(x * 3 + y * 5 + 1);
    }
  }

  for_each_jit_cpu_level([&](const BLContextCreateInfo& create_info) {
    for (uint32_t style = 0; style < 4; style++) {
      for (int w : { 61, 62, 63, 64, kMaxWidth }) {
        // All rows of the reference image are aligned to 16 bytes.
        memset(ref_buffer, kBackground, sizeof(ref_buffer));
        a8_draw_shapes(create_info, ref_data, w, kHeight, kRefStride, style, mask);

        for (int offset = 0; offset < 4; offset++) {
          uint8_t* dst_data = dst_base + offset;
          size_t dst_size = size_t(w) * size_t(kHeight);

          memset(dst_buffer, kBackground, sizeof(dst_buffer));
          a8_draw_shapes(create_info, dst_data, w, kHeight, w, style, mask);

          for (int y = 0; y < kHeight; y++) {
            for (int x = 0; x < w; x++) {
              EXPECT_EQ(dst_data[y * w + x], ref_data[intptr_t(y) * kRefStride + x])
                .message("A8 pixel is wrong at [%d, %d] (cpu_features=0x%08X, style=%u, width=%d, offset=%d)",
                  x, y, create_info.cpu_features, style, w, offset);
            }
          }

          size_t first = size_t(dst_data - dst_buffer);
          for (size_t i = 0; i < sizeof(dst_buffer); i++) {
            if (i < first || i >= first + dst_size) {
              EXPECT_EQ(dst_buffer[i], kBackground)
                .message("Written outside of the A8 image (cpu_features=0x%08X, style=%u, width=%d, offset=%d)",
                  create_info.cpu_features, style, w, offset);
            }
          }
        }
      }
    }
  });
}

// SRC_OUT and XOR invert the alpha of A8 images if the source is opaque. Compares the result with the exact formula for all
// values of the destination, `global_alpha` is in [0, 255] range.
static void test_context_a8_alpha_inv_with(const BLContextCreateInfo& create_info, BLCompOp comp_op, uint32_t style, uint32_t shape, int w, int global_alpha, const BLImage& src) {
  // Fractional rectangles start and end in the middle of a row, which makes these rows covered by half.
  static constexpr int kHeight = 257;

  auto dst_pixel = [](int x, int y) noexcept { return (x * 37 + y) & 0xFF; };

  BLImage dst;
  BLImageData data;
  EXPECT_SUCCESS(dst.create(w, kHeight, BL_FORMAT_A8));
  EXPECT_SUCCESS(dst.make_mutable(&data));

  for (int y = 0; y < kHeight; y++) {
    for (int x = 0; x < w; x++) {
      static_cast<uint8_t*>(data.pixel_data)[intptr_t(y) * data.stride + x] = uint8_t(dst_pixel(x, y));
    }
  }

  BLContext ctx;
  EXPECT_SUCCESS(ctx.begin(dst, create_info));
  EXPECT_SUCCESS(ctx.set_comp_op(comp_op));
  EXPECT_SUCCESS(ctx.set_global_alpha(double(global_alpha) / 255.0));

  BLGradient gradient(BLLinearGradientValues(0.0, 0.0, 30.0, 10.0));
  EXPECT_SUCCESS(gradient.add_stop(0.0, BLRgba32(0xFF000000u)));
  EXPECT_SUCCESS(gradient.add_stop(1.0, BLRgba32(0xFFFFFFFFu)));

  switch (style) {
    case 0: EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0xFF305020u))); break;
    case 1: EXPECT_SUCCESS(ctx.set_fill_style(gradient)); break;
    case 2: EXPECT_SUCCESS(ctx.set_fill_style(BLPattern(src))); break;
  }

  if (style == 3)
    EXPECT_SUCCESS(ctx.blit_image(BLPointI(0, 0), src, BLRectI(0, 0, w, kHeight)));
  else if (shape == 0)
    EXPECT_SUCCESS(ctx.fill_rect(BLRectI(0, 0, w, kHeight)));
  else
    EXPECT_SUCCESS(ctx.fill_rect(BLRect(0.0, 0.5, w, kHeight - 1)));

  EXPECT_SUCCESS(ctx.end());
  EXPECT_SUCCESS(dst.get_data(&data));

  double max_diff = 0.0;
  for (int y = 0; y < kHeight; y++) {
    double m = double(global_alpha) / 255.0;
    if (shape == 1 && (y == 0 || y == kHeight - 1))
      m *= 0.5;

    for (int x = 0; x < w; x++) {
      double da = dst_pixel(x, y);
      double expected = da * (1.0 - m) + (255.0 - da) * m;
      double value = static_cast<const uint8_t*>(data.pixel_data)[intptr_t(y) * data.stride + x];
      max_diff = bl_max(max_diff, bl_abs(value - expected));
    }
  }

  // Coverage is rounded to 8 bits before it's used.
  EXPECT_LE(max_diff, 1.5)
    .message("Inverted alpha is wrong (cpu_features=0x%08X, comp_op=%u, style=%u, shape=%u, width=%d, global_alpha=%d, max_diff=%g)",
      create_info.cpu_features, uint32_t(comp_op), style, shape, w, global_alpha, max_diff);
}

// Constant coverage was ignored, so the alpha was always completely inverted.
static void test_context_a8_alpha_inv() {
  INFO("Testing SRC_OUT and XOR with opaque sources and A8 images with various CPU features");

  static constexpr int widths[] = { 1, 3, 7, 16, 37, 64, 259 };

  BLImage src(259, 257, BL_FORMAT_XRGB32);
  {
    BLContext ctx(src);
    EXPECT_SUCCESS(ctx.fill_all(BLRgba32(0xFF305020u)));
    EXPECT_SUCCESS(ctx.end());
  }

  for_each_jit_cpu_level([&](const BLContextCreateInfo& create_info) {
    for (BLCompOp comp_op : { BL_COMP_OP_SRC_OUT, BL_COMP_OP_XOR }) {
      for (uint32_t style = 0; style < 4; style++) {
        // Images are only blitted to whole pixels.
        for (uint32_t shape = 0; shape < (style == 3 ? 1u : 2u); shape++) {
          for (int w : widths) {
            for (int global_alpha : { 1, 77, 128, 153, 254, 255 }) {
              test_context_a8_alpha_inv_with(create_info, comp_op, style, shape, w, global_alpha, src);
            }
          }
        }
      }
    }
  });
}

// Draws shapes that have a nearly horizontal edge, which crosses the right edge of the image.
static void draw_flat_edges(const BLContextCreateInfo& create_info, BLImage& dst, int w, int h, BLFormat format, uint32_t style, const BLImage& src) {
  EXPECT_SUCCESS(dst.create(w, h, format));

  BLContext ctx;
  EXPECT_SUCCESS(ctx.begin(dst, create_info));
  EXPECT_SUCCESS(ctx.clear_all());

  if (style == 0) {
    EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0xFF3060A0u)));
  }
  else if (style == 1) {
    BLGradient gradient(BLLinearGradientValues(0, 0, 700, 0));
    EXPECT_SUCCESS(gradient.add_stop(0.0, BLRgba32(0xFFFF0000u)));
    EXPECT_SUCCESS(gradient.add_stop(1.0, BLRgba32(0xFF0000FFu)));
    EXPECT_SUCCESS(ctx.set_fill_style(gradient));
  }
  else {
    EXPECT_SUCCESS(ctx.set_fill_style(BLPattern(src)));
  }

  // The image from the upstream issue #267.
  EXPECT_SUCCESS(ctx.save());
  EXPECT_SUCCESS(ctx.clip_to_rect(BLRectI(0, 0, w, 10)));
  EXPECT_SUCCESS(ctx.apply_transform(
    BLMatrix2D(1.1372183005498808, 0.0012802436069027732, 0.0044605010442717481, 1.1372183005498808, -288.41887602788347, 2.3954065681413779)));
  if (style == 2)
    EXPECT_SUCCESS(ctx.blit_image(BLRect(0, 0, 2592, 3312), src, BLRectI(0, 0, src.width(), src.height())));
  else
    EXPECT_SUCCESS(ctx.fill_rect(BLRect(0, 0, 2592, 3312)));
  EXPECT_SUCCESS(ctx.restore());

  // Shapes that end `gap` pixels before the last BitWord, which starts at x=256, followed by a flat edge.
  double y = 16.0;
  for (double gap : { 4.0, 8.0, 20.0, 60.0 }) {
    for (double slope : { 0.001, 0.002, 0.0035 }) {
      BLPath path;
      EXPECT_SUCCESS(path.add_rect(20.5, y, 256.0 - gap - 22.0, 8.0));
      EXPECT_SUCCESS(path.move_to(256.5, y + 2.1));
      EXPECT_SUCCESS(path.line_to(1056.5, y + 2.1 + 800.0 * slope));
      EXPECT_SUCCESS(path.line_to(1056.5, y + 7.0));
      EXPECT_SUCCESS(path.line_to(256.5, y + 7.0));
      EXPECT_SUCCESS(path.close());
      EXPECT_SUCCESS(ctx.fill_path(path));
      y += 12.0;
    }
  }

  EXPECT_SUCCESS(ctx.end());
}

// Crashed or drew wrong pixels if all bits of the last BitWord were set, which needs a width modulo 256 of 252 to 255.
static void test_context_flat_edges() {
  INFO("Testing nearly horizontal edges that cross the right edge of the image with various CPU features");

  static constexpr int kHeight = 160;

  BLImage src(16, 16, BL_FORMAT_PRGB32);
  BLImageData src_data;
  EXPECT_SUCCESS(src.make_mutable(&src_data));

  for (int y = 0; y < 16; y++) {
    uint32_t* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(src_data.pixel_data) + intptr_t(y) * src_data.stride);
    for (int x = 0; x < 16; x++) {
      row[x] = 0xFF000040u | (uint32_t(x) << 20) | (uint32_t(y) << 12);
    }
  }

  for_each_jit_cpu_level([&](const BLContextCreateInfo& create_info) {
    for (BLFormat format : { BL_FORMAT_PRGB32, BL_FORMAT_A8 }) {
      for (uint32_t style = 0; style < 3; style++) {
        for (int w : { 508, 509, 510, 511 }) {
          // The right edge of the wider image is in the next BitWord.
          BLImage dst;
          BLImage reference;
          draw_flat_edges(create_info, dst, w, kHeight, format, style, src);
          draw_flat_edges(create_info, reference, w + 8, kHeight, format, style, src);

          BLImageData dst_data;
          BLImageData ref_data;
          EXPECT_SUCCESS(dst.get_data(&dst_data));
          EXPECT_SUCCESS(reference.get_data(&ref_data));

          int row_size = w * (format == BL_FORMAT_A8 ? 1 : 4);
          int max_diff = 0;

          for (int y = 0; y < kHeight; y++) {
            const uint8_t* a = static_cast<const uint8_t*>(dst_data.pixel_data) + intptr_t(y) * dst_data.stride;
            const uint8_t* b = static_cast<const uint8_t*>(ref_data.pixel_data) + intptr_t(y) * ref_data.stride;
            for (int i = 0; i < row_size; i++) {
              max_diff = bl_max(max_diff, bl_abs(int(a[i]) - int(b[i])));
            }
          }

          // Edges are clipped at a different position, so their coverage can be rounded differently.
          EXPECT_LE(max_diff, 2)
            .message("Flat edge is wrong (cpu_features=0x%08X, format=%u, style=%u, width=%d, max_diff=%d)",
              create_info.cpu_features, uint32_t(format), style, w, max_diff);
        }
      }
    }
  });
}

// Blits an image of each width up to 70 pixels at integer coordinates.
static void test_context_blit_cpu_levels() {
  INFO("Testing image blits with all composition operators, each CPU feature level against the default one");

  static constexpr int kMaxWidth = 70;
  static constexpr int kRows = 3;
  static constexpr int kDstWidth = kMaxWidth + 8;
  static constexpr int kDstHeight = kMaxWidth * kRows;

  for (BLFormat src_format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 }) {
    BLImage src;
    comp_op_create_dst(src, kMaxWidth + 5, kDstHeight + 5, src_format);

    for (BLFormat dst_format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 }) {
      for (uint32_t comp_op = 0; comp_op <= BL_COMP_OP_MAX_VALUE; comp_op++) {
        for (double alpha : { 1.0, 0.6 }) {
          BLImage reference;

          for_each_jit_cpu_level([&](const BLContextCreateInfo& create_info) {
            BLImage dst;
            comp_op_create_dst(dst, kDstWidth, kDstHeight, dst_format);

            BLContext ctx;
            EXPECT_SUCCESS(ctx.begin(dst, create_info));
            EXPECT_SUCCESS(ctx.set_comp_op(BLCompOp(comp_op)));
            EXPECT_SUCCESS(ctx.set_global_alpha(alpha));

            for (int w = 1; w <= kMaxWidth; w++) {
              int y = (w - 1) * kRows;
              EXPECT_SUCCESS(ctx.blit_image(BLPointI(w & 7, y), src, BLRectI(5, y + 5, w, kRows)));
            }
            EXPECT_SUCCESS(ctx.end());

            if (reference.is_empty()) {
              reference = dst;
              return;
            }

            int max_diff = max_pixel_diff(reference, dst);
            EXPECT_LE(max_diff, 1)
              .message("Different result (cpu_features=0x%08X, dst_format=%u, src_format=%u, comp_op=%u, alpha=%g, max_diff=%d)",
                create_info.cpu_features, uint32_t(dst_format), uint32_t(src_format), comp_op, alpha, max_diff);
          });
        }
      }
    }
  }
}
#endif // !BL_BUILD_NO_JIT

// Creates an image that has `margin` columns before the pixels that are used by the test.
//
// The image uses a separate allocation of the exact size. Pipelines written in C++ can read pixels before the image without
// changing the output, only AddressSanitizer finds that, and only if there is no margin.
static void create_clipped_blit_src(BLImage& src, int w, int h, int margin, BLFormat format) noexcept {
  int full_width = w + margin;
  int bpp = format == BL_FORMAT_PRGB128F ? 16 : format == BL_FORMAT_A8 ? 1 : 4;
  intptr_t stride = intptr_t(full_width) * bpp;

  uint8_t* pixel_data = static_cast<uint8_t*>(malloc(size_t(stride) * size_t(h)));
  EXPECT_NOT_NULL(pixel_data);

  for (int y = 0; y < h; y++) {
    uint8_t* line = pixel_data + intptr_t(y) * stride;
    for (int x = 0; x < full_width; x++) {
      uint32_t pixel = comp_op_dst_pixel(x, y, format == BL_FORMAT_XRGB32 ? 0xFFu : 0u);

      if (format == BL_FORMAT_PRGB128F) {
        BLRgba32 c(pixel);
        float* components = reinterpret_cast<float*>(line) + x * 4;

        components[0] = float(c.r()) / 255.0f;
        components[1] = float(c.g()) / 255.0f;
        components[2] = float(c.b()) / 255.0f;
        components[3] = float(c.a()) / 255.0f;
      }
      else if (format == BL_FORMAT_A8) {
        line[x] = uint8_t(pixel >> 24);
      }
      else {
        reinterpret_cast<uint32_t*>(line)[x] = pixel;
      }
    }
  }

  EXPECT_SUCCESS(src.create_from_data(full_width, h, format, pixel_data, stride, BL_DATA_ACCESS_READ,
    [](void*, void* external_data, void*) noexcept { free(external_data); }, nullptr));
}

// Blits images at integer coordinates that are clipped by boxes with fractional coordinates. The result must be the same
// as if the same area is filled with a pattern, which doesn't use the fetcher designed for aligned blits.
//
// NOTE: The clip box is only fractional if functions that accept floating point coordinates are used, functions that accept
// integers round it to whole pixels.
static void test_context_blit_fractional_clip_with(const BLContextCreateInfo& create_info, const BLImage* src_images, int count, int margin, BLFormat src_format) {
  static constexpr int kCellHeight = 6;
  bool is_reference = src_format != BL_FORMAT_PRGB128F && (create_info.flags & BL_CONTEXT_CREATE_FLAG_DISABLE_JIT) != 0;

  for (BLFormat dst_format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 }) {
    for (BLCompOp comp_op : { BL_COMP_OP_SRC_OVER, BL_COMP_OP_SRC_COPY, BL_COMP_OP_XOR, BL_COMP_OP_PLUS }) {
      // The reference pipeline only supports SRC_OVER and SRC_COPY.
      if (is_reference && comp_op != BL_COMP_OP_SRC_OVER && comp_op != BL_COMP_OP_SRC_COPY)
        continue;

      for (double alpha : { 1.0, 0.6 }) {
        BLImage images[2];

        for (uint32_t i = 0; i < 2; i++) {
          comp_op_create_dst(images[i], count + 16, count * kCellHeight, dst_format);

          BLContext ctx;
          EXPECT_SUCCESS(ctx.begin(images[i], create_info));
          EXPECT_SUCCESS(ctx.set_comp_op(comp_op));
          EXPECT_SUCCESS(ctx.set_global_alpha(alpha));

          for (int n = 0; n < count; n++) {
            const BLImage& src = src_images[n];

            int w = src.width() - margin;
            int h = src.height();
            int x = 8 + (n & 3);
            int y = n * kCellHeight;

            // Every third image is also clipped by more than one pixel from the left.
            int skip = (n % 3) == 2 ? 2 : 0;
            int clip_h = 1 + (n / 4) % h;

            BLRectI area(margin, 0, w, h);
            EXPECT_SUCCESS(ctx.save());
            EXPECT_SUCCESS(ctx.clip_to_rect(BLRect(x + skip + 0.3, y + 0.3, w - skip - 0.6, clip_h - 0.6)));

            if (i == 0) {
              BLPattern pattern(src, area, BL_EXTEND_MODE_PAD, BLMatrix2D::make_translation(x, y));
              EXPECT_SUCCESS(ctx.fill_rect(BLRect(x, y, w, h), pattern));
            }
            else {
              EXPECT_SUCCESS(ctx.blit_image(BLPoint(x, y), src, area));
            }
            EXPECT_SUCCESS(ctx.restore());
          }
          EXPECT_SUCCESS(ctx.end());
        }

        int max_diff = max_pixel_diff(images[0], images[1]);
        EXPECT_LE(max_diff, 1)
          .message("Clipped blit is wrong (flags=0x%08X, cpu_features=0x%08X, thread_count=%u, dst_format=%u, src_format=%u, margin=%d, comp_op=%u, alpha=%g, max_diff=%d)",
            create_info.flags, create_info.cpu_features, create_info.thread_count, uint32_t(dst_format), uint32_t(src_format), margin, uint32_t(comp_op), alpha, max_diff);
      }
    }
  }
}

static void test_context_blit_fractional_clip() {
  INFO("Testing image blits clipped by a box with fractional coordinates");

  static constexpr int kCount = 40;

  for (BLFormat src_format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8, BL_FORMAT_PRGB128F }) {
    for (int margin : { 0, 4 }) {
      BLImage src_images[kCount];
      for (int n = 0; n < kCount; n++) {
        create_clipped_blit_src(src_images[n], n + 1, 5, margin, src_format);
      }

      for (uint32_t thread_count : { 0u, 2u }) {
        auto run = [&](BLContextCreateInfo create_info) {
          create_info.thread_count = thread_count;
          test_context_blit_fractional_clip_with(create_info, src_images, kCount, margin, src_format);
        };

        BLContextCreateInfo no_jit_info {};
        no_jit_info.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;
        run(no_jit_info);

#if !defined(BL_BUILD_NO_JIT)
        // Floating point pipelines don't use JIT.
        if (src_format != BL_FORMAT_PRGB128F)
          for_each_jit_cpu_level(run);
#endif // !BL_BUILD_NO_JIT
      }
    }
  }
}

// Compares transformed radial gradients with the exact gradient at the center of each pixel. REPEAT is not tested as its
// colors are not continuous.
//
// The values of the gradient are divided by `scale`, which is then applied by the transformation, so it must have no effect.
static void test_context_radial_gradient_transform_with(const BLContextCreateInfo& create_info, const BLMatrix2D& transform, uint32_t transform_id, double scale) {
  static constexpr int kSize = 100;

  BLMatrix2D inv;
  EXPECT_SUCCESS(BLMatrix2D::invert(inv, transform));

  BLMatrix2D scaled_transform(transform);
  EXPECT_SUCCESS(scaled_transform.scale(scale));

  for (BLExtendMode extend_mode : { BL_EXTEND_MODE_PAD, BL_EXTEND_MODE_REFLECT }) {
    for (double r : { 12.0, 40.0 }) {
      // The last focal point is close to the border, but not that close that it would be shifted.
      for (BLPoint focal : { BLPoint(0.0, 0.0), BLPoint(r * 0.3, r * -0.2), BLPoint(r * 0.72, r * 0.54) }) {
        // The gradient is too steep at the other side of such a focal point if it's not clamped, or if it's small.
        if (focal.y > 0.0 && (extend_mode != BL_EXTEND_MODE_PAD || r < 40.0))
          continue;

        BLGradient gradient(BLRadialGradientValues(0.0, 0.0, focal.x / scale, focal.y / scale, r / scale), extend_mode);
        EXPECT_SUCCESS(gradient.add_stop(0.0, BLRgba32(0xFFFFFFFFu)));
        EXPECT_SUCCESS(gradient.add_stop(1.0, BLRgba32(0xFF000000u)));
        EXPECT_SUCCESS(gradient.set_transform(scaled_transform));

        BLImage dst;
        BLImageData data;
        EXPECT_SUCCESS(dst.create(kSize, kSize, BL_FORMAT_PRGB32));

        BLContext ctx;
        EXPECT_SUCCESS(ctx.begin(dst, create_info));
        EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
        EXPECT_SUCCESS(ctx.fill_all(gradient));
        EXPECT_SUCCESS(ctx.end());
        EXPECT_SUCCESS(dst.get_data(&data));

        double a = r * r - focal.x * focal.x - focal.y * focal.y;
        double max_diff = 0.0;

        for (int y = 0; y < kSize; y++) {
          const uint32_t* line = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
          for (int x = 0; x < kSize; x++) {
            BLPoint q = inv.map_point(double(x) + 0.5, double(y) + 0.5) - focal;
            double b = -(q.x * focal.x + q.y * focal.y);
            double t = (Math::sqrt(b * b + a * (q.x * q.x + q.y * q.y)) - b) / a;

            if (extend_mode == BL_EXTEND_MODE_PAD)
              t = bl_min(t, 1.0);
            else
              t = 1.0 - bl_abs(t - 2.0 * Math::floor(t * 0.5) - 1.0);

            max_diff = bl_max(max_diff, bl_abs(double(line[x] & 0xFFu) - 255.0 * (1.0 - t)));
          }
        }

        // The gradient uses a table, and intermediate results are rounded.
        EXPECT_LE(max_diff, 2.0)
          .message("Radial gradient is wrong (flags=0x%08X, cpu_features=0x%08X, transform=%u, scale=%g, extend_mode=%u, r=%g, focal=[%g, %g], max_diff=%g)",
            create_info.flags, create_info.cpu_features, transform_id, scale, uint32_t(extend_mode), r, focal.x, focal.y, max_diff);
      }
    }
  }
}

static void test_context_radial_gradient_transform() {
  INFO("Testing radial gradients with various transformations");

  auto run = [](const BLContextCreateInfo& create_info) {
    for (uint32_t transform_id = 0; transform_id < 7; transform_id++) {
      BLMatrix2D m = BLMatrix2D::make_translation(50.3, 49.6);

      switch (transform_id) {
        case 0: break;
        case 1: EXPECT_SUCCESS(m.scale(1.5, 0.7)); break;
        case 2: EXPECT_SUCCESS(m.rotate(Math::kPI / 6.0)); break;
        case 3: EXPECT_SUCCESS(m.rotate(Math::kPI / 2.0)); break;
        case 4: EXPECT_SUCCESS(m.skew(0.5, 0.0)); break;
        case 5: EXPECT_SUCCESS(m.skew(0.0, 0.5)); break;
        case 6: EXPECT_SUCCESS(m.rotate(-0.8)); EXPECT_SUCCESS(m.scale(2.0, 0.5)); break;
      }

      for (double scale : { 1.0, 0.01, 20.0, 1000.0 }) {
        test_context_radial_gradient_transform_with(create_info, m, transform_id, scale);
      }
    }
  };

  BLContextCreateInfo no_jit_info {};
  no_jit_info.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;
  run(no_jit_info);

#if !defined(BL_BUILD_NO_JIT)
  for_each_jit_cpu_level(run);
#endif // !BL_BUILD_NO_JIT
}

// Compares radial gradients having a focal circle that is greater than the outer circle with the exact gradient at the
// center of each pixel. The width is odd to also fetch less pixels than the vector size.
//
// NOTE: The image is cleared first, so `comp_op` can be any operator that then returns the source.
static void test_context_radial_gradient_focal_circle_with(const BLContextCreateInfo& create_info, const BLMatrix2D& transform, uint32_t transform_id, BLCompOp comp_op) {
  static constexpr int kSize = 103;

  // The last focal circle touches the outer circle.
  struct Circles { double r0, r1; BLPoint focal; bool touching; };
  static constexpr Circles circles[] = {
    { 12.0, 40.0, BLPoint( 0.0,   0.0), false },
    {  0.0, 40.0, BLPoint( 0.0,   0.0), false },
    { 12.0, 40.0, BLPoint(12.0,  -9.0), false },
    {  0.0, 45.0, BLPoint(-9.0,  12.0), false },
    { 10.0, 40.0, BLPoint(24.0,  18.0), true  }
  };

  BLMatrix2D inv;
  EXPECT_SUCCESS(BLMatrix2D::invert(inv, transform));

  for (BLExtendMode extend_mode : { BL_EXTEND_MODE_PAD, BL_EXTEND_MODE_REFLECT }) {
    for (const Circles& c : circles) {
      BLPoint focal = c.focal;
      BLGradient gradient(BLRadialGradientValues(0.0, 0.0, focal.x, focal.y, c.r0, c.r1), extend_mode);

      double dr = c.r0 - c.r1;
      if (c.touching) {
        // The focal circle is moved by a half of a device pixel in this case, which is only the same distance if the
        // gradient is not scaled. The gradient is too steep near the touching point if it's not clamped.
        if (transform_id >= 2 || extend_mode != BL_EXTEND_MODE_PAD)
          continue;
        focal = focal * ((-dr - 0.5) / -dr);
      }

      EXPECT_SUCCESS(gradient.add_stop(0.0, BLRgba32(0xFFFFFFFFu)));
      EXPECT_SUCCESS(gradient.add_stop(1.0, BLRgba32(0xFF000000u)));
      EXPECT_SUCCESS(gradient.set_transform(transform));

      BLImage dst;
      BLImageData data;
      EXPECT_SUCCESS(dst.create(kSize, kSize, BL_FORMAT_PRGB32));

      BLContext ctx;
      EXPECT_SUCCESS(ctx.begin(dst, create_info));
      EXPECT_SUCCESS(ctx.clear_all());
      EXPECT_SUCCESS(ctx.set_comp_op(comp_op));
      EXPECT_SUCCESS(ctx.fill_all(gradient));
      EXPECT_SUCCESS(ctx.end());
      EXPECT_SUCCESS(dst.get_data(&data));

      double a = dr * dr - focal.x * focal.x - focal.y * focal.y;
      double max_diff = 0.0;

      for (int y = 0; y < kSize; y++) {
        const uint32_t* line = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
        for (int x = 0; x < kSize; x++) {
          BLPoint q = inv.map_point(double(x) + 0.5, double(y) + 0.5) - focal;

          // The other solution always has a negative radius.
          double b = c.r1 * dr - (q.x * focal.x + q.y * focal.y);
          double t = (-b - Math::sqrt(b * b + a * (q.x * q.x + q.y * q.y - c.r1 * c.r1))) / a;

          if (extend_mode == BL_EXTEND_MODE_PAD)
            t = bl_clamp(t, 0.0, 1.0);
          else
            t = 1.0 - bl_abs(t - 2.0 * Math::floor(t * 0.5) - 1.0);

          max_diff = bl_max(max_diff, bl_abs(double(line[x] & 0xFFu) - 255.0 * (1.0 - t)));
        }
      }

      // The gradient uses a table, and negative positions are rounded towards zero.
      EXPECT_LE(max_diff, 3.0)
        .message("Radial gradient with a greater focal circle is wrong (flags=0x%08X, cpu_features=0x%08X, comp_op=%u, transform=%u, extend_mode=%u, r0=%g, r1=%g, focal=[%g, %g], max_diff=%g)",
          create_info.flags, create_info.cpu_features, uint32_t(comp_op), transform_id, uint32_t(extend_mode), c.r0, c.r1, c.focal.x, c.focal.y, max_diff);
    }
  }
}

static void test_context_radial_gradient_focal_circle() {
  INFO("Testing radial gradients having a greater focal circle");

  auto run = [](const BLContextCreateInfo& create_info) {
    for (uint32_t transform_id = 0; transform_id < 5; transform_id++) {
      BLMatrix2D m = BLMatrix2D::make_translation(50.3, 49.6);

      switch (transform_id) {
        case 0: break;
        case 1: EXPECT_SUCCESS(m.rotate(0.5)); break;
        case 2: EXPECT_SUCCESS(m.rotate(0.5)); EXPECT_SUCCESS(m.scale(1.5, 0.7)); break;
        case 3: EXPECT_SUCCESS(m.scale(-1.0, 1.0)); break;
        case 4: EXPECT_SUCCESS(m.skew(0.5, 0.0)); break;
      }

      test_context_radial_gradient_focal_circle_with(create_info, m, transform_id, BL_COMP_OP_SRC_COPY);

      // Pipelines that use COLOR_DODGE fetch pixels one by one, it's only implemented by JIT pipelines.
      if (!(create_info.flags & BL_CONTEXT_CREATE_FLAG_DISABLE_JIT))
        test_context_radial_gradient_focal_circle_with(create_info, m, transform_id, BL_COMP_OP_COLOR_DODGE);
    }
  };

  BLContextCreateInfo no_jit_info {};
  no_jit_info.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;
  run(no_jit_info);

#if !defined(BL_BUILD_NO_JIT)
  for_each_jit_cpu_level(run);
#endif // !BL_BUILD_NO_JIT
}

// Compares transformed conic gradients with the exact gradient at the center of each pixel. The first and last stops have
// the same color, so colors are continuous everywhere except the center, which is not at the center of any pixel, and the
// start angle if the repeat is fractional. The width is odd to also fetch less pixels than the vector size.
//
// NOTE: The image is cleared first, so `comp_op` can be any operator that then returns the source.
static void test_context_conic_gradient_transform_with(const BLContextCreateInfo& create_info, const BLMatrix2D& transform, uint32_t transform_id, BLCompOp comp_op) {
  static constexpr int kSize = 103;

  // Both sides of the start angle are accepted when the angle of the pixel is this close to it (in turns).
  static constexpr double kAngleTolerance = 6e-5;

  BLMatrix2D inv;
  EXPECT_SUCCESS(BLMatrix2D::invert(inv, transform));

  for (double angle : { 0.0, 1.0, -2.5 }) {
    for (double repeat : { 1.0, 2.0, 0.3, 2.5, -1.0, -2.0, -0.3, -2.5 }) {
      // The colors are not symmetric, otherwise some negative repeats would be the same as positive ones.
      BLGradient gradient(BLConicGradientValues(0.0, 0.0, angle, repeat));
      EXPECT_SUCCESS(gradient.add_stop(0.0, BLRgba32(0xFF000000u)));
      EXPECT_SUCCESS(gradient.add_stop(0.75, BLRgba32(0xFFFFFFFFu)));
      EXPECT_SUCCESS(gradient.add_stop(1.0, BLRgba32(0xFF000000u)));
      EXPECT_SUCCESS(gradient.set_transform(transform));

      BLImage dst;
      BLImageData data;
      EXPECT_SUCCESS(dst.create(kSize, kSize, BL_FORMAT_PRGB32));

      BLContext ctx;
      EXPECT_SUCCESS(ctx.begin(dst, create_info));
      EXPECT_SUCCESS(ctx.clear_all());
      EXPECT_SUCCESS(ctx.set_comp_op(comp_op));
      EXPECT_SUCCESS(ctx.fill_all(gradient));
      EXPECT_SUCCESS(ctx.end());
      EXPECT_SUCCESS(dst.get_data(&data));

      double max_diff = 0.0;
      for (int y = 0; y < kSize; y++) {
        const uint32_t* line = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
        for (int x = 0; x < kSize; x++) {
          BLPoint p = inv.map_point(double(x) + 0.5, double(y) + 0.5);
          double turn = (Math::atan2(p.y, p.x) - angle) / Math::kPI_MUL_2;
          double diff = 255.0;

          for (double offset : { 0.0, -kAngleTolerance, kAngleTolerance }) {
            double t = turn + offset;

            t = (t - Math::floor(t)) * repeat;
            t = t - Math::floor(t);

            diff = bl_min(diff, bl_abs(double(line[x] & 0xFFu) - 255.0 * bl_min(t / 0.75, (1.0 - t) / 0.25)));
          }

          max_diff = bl_max(max_diff, diff);
        }
      }

      // The gradient uses a table, which has a step of 2 levels.
      EXPECT_LE(max_diff, 2.0)
        .message("Conic gradient is wrong (flags=0x%08X, cpu_features=0x%08X, comp_op=%u, transform=%u, angle=%g, repeat=%g, max_diff=%g)",
          create_info.flags, create_info.cpu_features, uint32_t(comp_op), transform_id, angle, repeat, max_diff);
    }
  }
}

static void test_context_conic_gradient_transform() {
  INFO("Testing conic gradients with various transformations");

  auto run = [](const BLContextCreateInfo& create_info) {
    for (uint32_t transform_id = 0; transform_id < 12; transform_id++) {
      BLMatrix2D m = BLMatrix2D::make_translation(50.3, 49.6);

      switch (transform_id) {
        case  0: break;
        case  1: EXPECT_SUCCESS(m.scale(2.0, 0.5)); break;
        case  2: EXPECT_SUCCESS(m.rotate(0.5)); break;
        case  3: EXPECT_SUCCESS(m.rotate(0.5)); EXPECT_SUCCESS(m.scale(1.2, 1.0)); break;
        case  4: EXPECT_SUCCESS(m.rotate(0.5)); EXPECT_SUCCESS(m.scale(2.0, 0.5)); break;
        case  5: EXPECT_SUCCESS(m.scale(2.0, 0.5)); EXPECT_SUCCESS(m.rotate(0.5)); break;
        case  6: EXPECT_SUCCESS(m.rotate(Math::kPI / 2.0)); EXPECT_SUCCESS(m.scale(3.0, 1.0)); break;
        case  7: EXPECT_SUCCESS(m.skew(0.5, 0.3)); break;
        case  8: EXPECT_SUCCESS(m.scale(-1.0, 1.0)); break;
        case  9: EXPECT_SUCCESS(m.scale(1.0, -1.0)); break;
        case 10: EXPECT_SUCCESS(m.rotate(0.5)); EXPECT_SUCCESS(m.scale(-1.0, 1.0)); break;
        case 11: EXPECT_SUCCESS(m.rotate(-2.2)); EXPECT_SUCCESS(m.scale(0.3, -4.0)); break;
      }

      test_context_conic_gradient_transform_with(create_info, m, transform_id, BL_COMP_OP_SRC_COPY);

      // Pipelines that use COLOR_DODGE fetch pixels one by one, it's only implemented by JIT pipelines.
      if (!(create_info.flags & BL_CONTEXT_CREATE_FLAG_DISABLE_JIT))
        test_context_conic_gradient_transform_with(create_info, m, transform_id, BL_COMP_OP_COLOR_DODGE);
    }
  };

  BLContextCreateInfo no_jit_info {};
  no_jit_info.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;
  run(no_jit_info);

#if !defined(BL_BUILD_NO_JIT)
  for_each_jit_cpu_level(run);
#endif // !BL_BUILD_NO_JIT
}

// The unused byte of XRGB32 pixels can have any value. Draws the same scene to several bands of a single image, the bands
// only differ in the unused byte of the destination and source pixels, so they must have the same content.
//
// NOTE: The scene only uses coordinates and transformations that are exact, so moving it by whole pixels has no effect.
static void test_context_xrgb32_unused_byte_with(const BLContextCreateInfo& create_info, BLFormat dst_format, BLCompOp comp_op) {
  static constexpr int kSrcW = 67;
  static constexpr int kSrcH = 9;
  static constexpr int kCellW = kSrcW + 3;
  static constexpr int kCellH = kSrcH + 1;
  static constexpr int kStyleCount = 15;
  static constexpr int kShapeCount = 4;
  static constexpr int kBandH = kStyleCount * kCellH;
  static constexpr int kWidth = kShapeCount * kCellW;

  // Unused bytes of the destination and source, the first band is the reference.
  static constexpr uint32_t bands[][2] = { { 0xFF, 0xFF }, { 0xFF, 0x00 }, { 0xFF, 0x80 }, { 0x00, 0xFF }, { 0x80, 0xFF } };

  // Only XRGB32 has the unused byte.
  int band_count = dst_format == BL_FORMAT_XRGB32 ? 5 : 3;

  BLImage dst;
  BLImageData dst_data;
  comp_op_create_dst(dst, kWidth, kBandH * band_count, dst_format);
  EXPECT_SUCCESS(dst.make_mutable(&dst_data));

  auto dst_line = [&](int y) noexcept { return static_cast<uint8_t*>(dst_data.pixel_data) + intptr_t(y) * dst_data.stride; };
  size_t bpp = dst_format == BL_FORMAT_A8 ? 1 : 4;

  for (int y = kBandH; y < kBandH * band_count; y++) {
    memcpy(dst_line(y), dst_line(y % kBandH), size_t(kWidth) * bpp);
  }

  if (dst_format == BL_FORMAT_XRGB32) {
    for (int y = 0; y < kBandH * band_count; y++) {
      uint32_t* line = reinterpret_cast<uint32_t*>(dst_line(y));
      for (int x = 0; x < kWidth; x++) {
        line[x] = (line[x] & 0x00FFFFFFu) | (bands[y / kBandH][0] << 24);
      }
    }
  }

  BLImage mask;
  comp_op_create_dst(mask, kSrcW, kSrcH, BL_FORMAT_A8);

  BLGradient gradient(BLLinearGradientValues(0, 0, kSrcW, 0));
  EXPECT_SUCCESS(gradient.add_stop(0.0, BLRgba32(0x20FF8020u)));
  EXPECT_SUCCESS(gradient.add_stop(1.0, BLRgba32(0xE02040FFu)));

  BLPath path;
  EXPECT_SUCCESS(path.move_to(kSrcW, 0.25));
  EXPECT_SUCCESS(path.line_to(kSrcW * 0.5, kSrcH));
  EXPECT_SUCCESS(path.line_to(0.5, 4.5));
  EXPECT_SUCCESS(path.close());

  BLContext ctx;
  EXPECT_SUCCESS(ctx.begin(dst, create_info));
  EXPECT_SUCCESS(ctx.set_comp_op(comp_op));

  for (int band = 0; band < band_count; band++) {
    BLImage src;
    BLImageData src_data;
    EXPECT_SUCCESS(src.create(kSrcW, kSrcH, BL_FORMAT_XRGB32));
    EXPECT_SUCCESS(src.make_mutable(&src_data));

    for (int y = 0; y < kSrcH; y++) {
      uint32_t* line = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(src_data.pixel_data) + intptr_t(y) * src_data.stride);
      for (int x = 0; x < kSrcW; x++) {
        line[x] = (comp_op_dst_pixel(x + 100, y + 100, 0xFFu) & 0x00FFFFFFu) | (bands[band][1] << 24);
      }
    }

    // Images with a negative stride use a different nearest-neighbor fetcher.
    BLImage bottom_up;
    EXPECT_SUCCESS(bottom_up.create_from_data(kSrcW, kSrcH, BL_FORMAT_XRGB32,
      static_cast<uint8_t*>(src_data.pixel_data) + intptr_t(kSrcH - 1) * src_data.stride, -src_data.stride));

    for (int style = 0; style < kStyleCount; style++) {
      for (int shape = 0; shape < kShapeCount; shape++) {
        EXPECT_SUCCESS(ctx.save());
        EXPECT_SUCCESS(ctx.translate(shape * kCellW, band * kBandH + style * kCellH));

        if (shape == 1)
          EXPECT_SUCCESS(ctx.set_global_alpha(0.6));

        BLPattern pattern(style == 14 ? bottom_up : src, BL_EXTEND_MODE_PAD);
        switch (style) {
          case  4: EXPECT_SUCCESS(pattern.translate(0.25, 0.0)); break;
          case  5: EXPECT_SUCCESS(pattern.translate(0.0, 0.25)); break;
          case  6: EXPECT_SUCCESS(pattern.translate(20.25, 3.5)); break;
          case  7: EXPECT_SUCCESS(pattern.translate(13.0, 2.0)); break;
          case  8: EXPECT_SUCCESS(pattern.translate(13.0, 2.0)); break;
          case  9: EXPECT_SUCCESS(pattern.translate(20.25, 3.5)); break;
          case 10: EXPECT_SUCCESS(pattern.set_transform(BLMatrix2D(0.5, 0.5, -0.5, 0.5, 8.25, 0.5))); break;
          case 11: EXPECT_SUCCESS(pattern.set_transform(BLMatrix2D(0.5, 0.5, -0.5, 0.5, 8.25, 0.5))); break;
          case 12: EXPECT_SUCCESS(pattern.set_transform(BLMatrix2D(2.0, 0.0, 0.0, 2.0, 0.0, 0.0))); break;
          case 13: EXPECT_SUCCESS(pattern.set_transform(BLMatrix2D(0.5, 0.5, -0.5, 0.5, 8.25, 0.5))); break;
          case 14: EXPECT_SUCCESS(pattern.set_transform(BLMatrix2D(0.5, 0.5, -0.5, 0.5, 8.25, 0.5))); break;
        }

        if (style == 7 || style == 9 || style == 11)
          EXPECT_SUCCESS(pattern.set_extend_mode(BL_EXTEND_MODE_REPEAT));

        if (style == 8 || style == 13)
          EXPECT_SUCCESS(pattern.set_extend_mode(BL_EXTEND_MODE_REFLECT));

        if (style >= 12)
          EXPECT_SUCCESS(ctx.set_pattern_quality(BL_PATTERN_QUALITY_NEAREST));

        if (style == 0)
          EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0xFF40A0E0u)));
        else if (style == 1)
          EXPECT_SUCCESS(ctx.set_fill_style(BLRgba32(0x9040A0E0u)));
        else if (style == 2)
          EXPECT_SUCCESS(ctx.set_fill_style(gradient));
        else
          EXPECT_SUCCESS(ctx.set_fill_style(pattern));

        if (shape == 2)
          EXPECT_SUCCESS(ctx.fill_path(path));
        else if (shape == 3)
          EXPECT_SUCCESS(ctx.fill_mask(BLPointI(0, 0), mask));
        else if (style == 3)
          EXPECT_SUCCESS(ctx.blit_image(BLPointI(0, 0), src));
        else
          EXPECT_SUCCESS(ctx.fill_rect(BLRectI(0, 0, kSrcW, kSrcH)));

        EXPECT_SUCCESS(ctx.restore());
      }
    }
  }

  EXPECT_SUCCESS(ctx.end());
  EXPECT_SUCCESS(dst.make_mutable(&dst_data));

  for (int y = kBandH; y < kBandH * band_count; y++) {
    const uint8_t* a_line = dst_line(y % kBandH);
    const uint8_t* b_line = dst_line(y);

    for (int i = 0; i < kWidth * int(bpp); i++) {
      if (dst_format == BL_FORMAT_XRGB32 && (i & 3) == 3)
        continue;

      int band = y / kBandH;
      int x = i / int(bpp);
      EXPECT_EQ(b_line[i], a_line[i])
        .message("Unused byte of XRGB32 changes the result (flags=0x%08X, cpu_features=0x%08X, dst_format=%u, comp_op=%u, dst_byte=0x%02X, src_byte=0x%02X, style=%d, shape=%d, x=%d)",
          create_info.flags, create_info.cpu_features, uint32_t(dst_format), uint32_t(comp_op), bands[band][0], bands[band][1], (y % kBandH) / kCellH, x / kCellW, x % kCellW);
    }
  }
}

static void test_context_xrgb32_unused_byte() {
  INFO("Testing whether the unused byte of XRGB32 is ignored");

  auto run = [](const BLContextCreateInfo& create_info) {
    bool is_reference = (create_info.flags & BL_CONTEXT_CREATE_FLAG_DISABLE_JIT) != 0;

    for (BLFormat dst_format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 }) {
      for (uint32_t comp_op = 0; comp_op <= BL_COMP_OP_MAX_VALUE; comp_op++) {
        // The reference pipeline only supports SRC_OVER and SRC_COPY.
        if (is_reference && comp_op != BL_COMP_OP_SRC_OVER && comp_op != BL_COMP_OP_SRC_COPY)
          continue;

        test_context_xrgb32_unused_byte_with(create_info, dst_format, BLCompOp(comp_op));
      }
    }
  };

  BLContextCreateInfo no_jit_info {};
  no_jit_info.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;
  run(no_jit_info);

#if !defined(BL_BUILD_NO_JIT)
  for_each_jit_cpu_level(run);
#endif // !BL_BUILD_NO_JIT
}

UNIT(context, BL_TEST_GROUP_RENDERING_CONTEXT) {
  BLImage img(256, 256, BL_FORMAT_PRGB32);
  BLContext ctx(img);

  test_context_state(ctx);
  test_context_blit_fill_clip(ctx);
  test_context_fill_mask_threads();
  test_context_fill_mask_release();
  test_context_style_release();
  test_context_stroke_options_threads();
  test_context_prgb128f_refused();
  test_context_blit_fractional_clip();
  test_context_radial_gradient_transform();
  test_context_radial_gradient_focal_circle();
  test_context_conic_gradient_transform();
  test_context_xrgb32_unused_byte();
#if !defined(BL_BUILD_NO_JIT)
  test_context_pin_light_opaque();
  test_context_minus_spans();
  test_context_minus_solid_alpha();
  test_context_comp_op_cpu_levels();
  test_context_a8_row_alignment();
  test_context_a8_alpha_inv();
  test_context_flat_edges();
  test_context_blit_cpu_levels();
#endif // !BL_BUILD_NO_JIT
}

} // {Tests}
} // {bl}

#endif // BL_TEST
