// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

// Benchmark of the experimental Direct3D 12 context against the CPU raster context (Task 6.9).
//
// Every workload draws the same frame with both contexts, `--frames` times after `--warmup` frames, and prints the
// median (and minimum) frame time of:
//
//   CPU       - `begin()` + draws + `end()` of a raster context on a persistent image (single threaded by default, the
//               way newui paints).
//   nojit     - the same as CPU, but with JIT disabled (portable pipelines).
//   float     - the same as CPU, but the image is PRGB128F (32-bit float per component, never uses JIT). The default
//               flatten tolerance of float targets is 0.01 instead of 0.2, use `--tolerance` to compare the same work.
//   GPU rec   - the draw calls of a D3D12 context on a persistent surface (host side: path preparation, stroking,
//               shaping, uploads into the transient ring, command recording).
//   GPU wait  - `flush(BL_CONTEXT_FLUSH_SYNC)` after the draws: submit and wait for the GPU.
//   GPU frame - begin + rec + wait + end, the wall time of the frame. No read-back: the pixels stay on the GPU (a
//               swap chain copy would follow in a real application).
//
// A second, profiled run (`bl_d3d12_surface_set_profiling()`, see blend2d/d3d12/d3d12profile_p.h) gives the GPU time
// per frame from timestamps, split into the flatten / binning / raster passes, plus batch, upload and reservation
// counters. It is a separate run because the timestamps themselves cost a little.
//
// Finally one frame is rendered by a D3D12 context into an image and compared with the CPU frame (max channel
// difference), so a workload that draws nothing or the wrong thing is noticed. The float frame is compared as well.
//
// `--image-cache` selects how the image cache of the persistent surface matches image draws (Task 6.11): verify
// (default: a hash hit is compared with a copy of the pixels), hash (the 128-bit hash alone, the measured
// alternative), tracked (verify, and the bench's images are tracked with `BLD3D12Surface::track_image()`: keyed by
// address + version, neither hashed nor compared) or off (no cache).
//
// `--interval=<ms>` sleeps that long between GPU frames (Task 6.16): a UI sends a frame now and then, not back to back,
// and a GPU that gets work only now and then stays at a low clock. 0 (default) draws back to back.
//
// Usage: bl_bench_d3d12 [--workload=<name>|all] [--frames=N] [--warmup=N] [--cpu-threads=N] [--tolerance=<flatten>]
//                       [--size=WxH] [--csv=<file>] [--save=<dir>] [--image-cache=verify|hash|tracked|off]
//                       [--interval=<ms>] [--list]

#include <blend2d/blend2d.h>
#include <blend2d/d3d12/d3d12profile_p.h>
#include <blend2d-testing/resources/abeezee_regular_ttf.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace {

// Bench - Shared Resources
// ========================

struct Resources {
  BLFontFace face;
  BLFont font11;
  BLFont font14;
  BLFont font24;
  BLImage icon16;
  BLImage icon32;
  BLImage panel256;
  BLImage mask24;
  BLPath glyph_like;
  BLPath star;

  BLResult init() noexcept {
    BLFontData data;
    BL_PROPAGATE(data.create_from_data(resource_abeezee_regular_ttf, sizeof(resource_abeezee_regular_ttf)));
    BL_PROPAGATE(face.create_from_data(data, 0));
    BL_PROPAGATE(font11.create_from_face(face, 11.0f));
    BL_PROPAGATE(font14.create_from_face(face, 14.0f));
    BL_PROPAGATE(font24.create_from_face(face, 24.0f));

    BL_PROPAGATE(make_icon(icon16, 16));
    BL_PROPAGATE(make_icon(icon32, 32));
    BL_PROPAGATE(make_icon(panel256, 256));
    BL_PROPAGATE(make_mask(mask24, 24));

    // About the size and complexity of a glyph at 12-16px: two contours, quads and cubics.
    glyph_like.move_to(0, 12);
    glyph_like.quad_to(0, 0, 6, 0);
    glyph_like.cubic_to(10, 0, 12, 4, 12, 7);
    glyph_like.line_to(12, 12);
    glyph_like.line_to(9.5, 12);
    glyph_like.line_to(9.5, 10.5);
    glyph_like.cubic_to(8.5, 12, 7, 12.3, 5.5, 12.3);
    glyph_like.quad_to(0, 12.3, 0, 12);
    glyph_like.close();
    glyph_like.move_to(3, 8);
    glyph_like.quad_to(3, 10, 6, 10);
    glyph_like.quad_to(9.5, 10, 9.5, 7);
    glyph_like.close();

    // A large path with many curves (sketch / chart style), drawn at full frame size.
    for (int i = 0; i < 64; i++) {
      const double a0 = 6.283185307179586 * i / 64.0;
      const double a1 = 6.283185307179586 * (i + 0.5) / 64.0;
      const double r0 = (i & 1) ? 0.45 : 0.30;
      if (i == 0)
        star.move_to(0.5 + r0 * cos(a0), 0.5 + r0 * sin(a0));
      else
        star.line_to(0.5 + r0 * cos(a0), 0.5 + r0 * sin(a0));
      star.quad_to(0.5 + 0.48 * cos(a1), 0.5 + 0.48 * sin(a1), 0.5 + r0 * cos(a1 + 0.05), 0.5 + r0 * sin(a1 + 0.05));
    }
    star.close();
    return BL_SUCCESS;
  }

  static BLResult make_icon(BLImage& img, int size) noexcept {
    BL_PROPAGATE(img.create(size, size, BL_FORMAT_PRGB32));
    BLContext c(img);
    c.clear_all();
    BLGradient g(BLLinearGradientValues(0, 0, size, size));
    g.add_stop(0.0, BLRgba32(0xFF3060E0u));
    g.add_stop(1.0, BLRgba32(0xFFE06030u));
    c.fill_round_rect(BLRoundRect(1, 1, size - 2, size - 2, size * 0.2), g);
    c.fill_circle(BLCircle(size * 0.5, size * 0.5, size * 0.25), BLRgba32(0xC0FFFFFFu));
    return c.end();
  }

  //! An A8 icon mask (Task 6.15), like an icon font or a glyph mask: an antialiased outline ring and a dot.
  static BLResult make_mask(BLImage& img, int size) noexcept {
    BL_PROPAGATE(img.create(size, size, BL_FORMAT_A8));
    BLContext c(img);
    c.clear_all();
    c.set_stroke_width(size * 0.12);
    c.stroke_round_rect(BLRoundRect(size * 0.1, size * 0.1, size * 0.8, size * 0.8, size * 0.2), BLRgba32(0xFFFFFFFFu));
    c.fill_circle(BLCircle(size * 0.5, size * 0.5, size * 0.18), BLRgba32(0xB0FFFFFFu));
    return c.end();
  }
};

// Bench - Workloads
// =================

struct Workload {
  const char* name;
  const char* description;
  int width;
  int height;
  //! Draws one frame; returns the number of draw calls issued (for the per-draw figures).
  uint32_t (*draw)(BLContext& ctx, const Resources& res);
};

static uint32_t lcg(uint32_t& s) noexcept { s = s * 1664525u + 1013904223u; return s >> 8; }

static uint32_t draw_rects_aligned(BLContext& ctx, const Resources&) {
  ctx.fill_all(BLRgba32(0xFFF0F0F0u));
  uint32_t n = 1;
  for (int i = 0; i < 1000; i++, n++)
    ctx.fill_rect(BLRectI((i % 40) * 32, (i / 40) * 32, 24, 16), BLRgba32(0xFF000000u | (i * 2654435761u & 0xFFFFFFu)));
  return n;
}

static uint32_t draw_rects_fractional(BLContext& ctx, const Resources&) {
  ctx.fill_all(BLRgba32(0xFFF0F0F0u));
  uint32_t n = 1;
  for (int i = 0; i < 1000; i++, n++)
    ctx.fill_rect(BLRect((i % 40) * 32 + 0.3, (i / 40) * 32 + 0.6, 23.5, 15.25), BLRgba32(0xC0000000u | (i * 2654435761u & 0xFFFFFFu)));
  return n;
}

static uint32_t draw_circles_small(BLContext& ctx, const Resources&) {
  ctx.fill_all(BLRgba32(0xFFF0F0F0u));
  uint32_t s = 1, n = 1;
  for (int i = 0; i < 1000; i++, n++)
    ctx.fill_circle(BLCircle(double(lcg(s) % 1280), double(lcg(s) % 800), 6.0), BLRgba32(0xFF000000u | (lcg(s) & 0xFFFFFFu)));
  return n;
}

static uint32_t draw_glyph_paths(BLContext& ctx, const Resources& res) {
  ctx.fill_all(BLRgba32(0xFFFFFFFFu));
  uint32_t n = 1;
  for (int i = 0; i < 2000; i++, n++)
    ctx.fill_path(BLPoint(4 + (i % 80) * 16, 4 + (i / 80) * 20), res.glyph_like, BLRgba32(0xFF202020u));
  return n;
}

static uint32_t draw_buttons(BLContext& ctx, const Resources&) {
  ctx.fill_all(BLRgba32(0xFFE8E8E8u));
  uint32_t n = 1;
  ctx.set_stroke_width(1.0);
  for (int i = 0; i < 400; i++) {
    const double x = (i % 20) * 64 + 4.5, y = (i / 20) * 40 + 4.5;
    ctx.fill_round_rect(BLRoundRect(x, y, 56, 30, 4), BLRgba32(0xFFFAFAFAu));
    ctx.stroke_round_rect(BLRoundRect(x, y, 56, 30, 4), BLRgba32(0xFF8090A0u));
    n += 2;
  }
  return n;
}

static uint32_t draw_gradient_buttons(BLContext& ctx, const Resources&) {
  ctx.fill_all(BLRgba32(0xFFE8E8E8u));
  uint32_t n = 1;
  for (int i = 0; i < 400; i++, n++) {
    const double x = (i % 20) * 64 + 4, y = (i / 20) * 40 + 4;
    BLGradient g(BLLinearGradientValues(0, y, 0, y + 30));
    g.add_stop(0.0, BLRgba32(0xFFFFFFFFu));
    g.add_stop(1.0, BLRgba32(0xFFC8D4E8u));
    ctx.fill_round_rect(BLRoundRect(x, y, 56, 30, 4), g);
  }
  return n;
}

static uint32_t draw_text_labels(BLContext& ctx, const Resources& res) {
  ctx.fill_all(BLRgba32(0xFFFFFFFFu));
  uint32_t n = 1;
  char buf[32];
  for (int i = 0; i < 400; i++, n++) {
    snprintf(buf, sizeof(buf), "Label text %d", i);
    ctx.fill_utf8_text(BLPoint(8 + (i % 16) * 80, 16 + (i / 16) * 30), res.font11, buf, SIZE_MAX, BLRgba32(0xFF202020u));
  }
  return n;
}

static uint32_t draw_text_paragraph(BLContext& ctx, const Resources& res) {
  ctx.fill_all(BLRgba32(0xFFFFFFFFu));
  static const char kLine[] = "The quick brown fox jumps over the lazy dog. Pack my box with five dozen liquor jugs. 0123456789 "
                              "The quick brown fox jumps over the lazy dog.";
  uint32_t n = 1;
  for (int i = 0; i < 50; i++, n++)
    ctx.fill_utf8_text(BLPoint(8, 14 + i * 15), res.font11, kLine, SIZE_MAX, BLRgba32(0xFF202020u));
  return n;
}

static uint32_t draw_icons_small(BLContext& ctx, const Resources& res) {
  ctx.fill_all(BLRgba32(0xFFF0F0F0u));
  uint32_t n = 1;
  for (int i = 0; i < 400; i++, n++)
    ctx.blit_image(BLPointI(8 + (i % 20) * 60, 8 + (i / 20) * 38), res.icon32);
  return n;
}

static uint32_t draw_icons_scaled(BLContext& ctx, const Resources& res) {
  ctx.fill_all(BLRgba32(0xFFF0F0F0u));
  uint32_t n = 1;
  for (int i = 0; i < 400; i++, n++)
    ctx.blit_image(BLRect(8.5 + (i % 20) * 60, 8.25 + (i / 20) * 38, 24, 24), res.icon32);
  return n;
}

//! A8 icon masks (Task 6.15): 400 fill_mask of a 24x24 mask, solid colors and every fourth with a gradient.
static uint32_t draw_mask_icons(BLContext& ctx, const Resources& res) {
  ctx.fill_all(BLRgba32(0xFFF0F0F0u));
  BLGradient g(BLLinearGradientValues(0, 0, 1280, 800));
  g.add_stop(0.0, BLRgba32(0xFF3060E0u));
  g.add_stop(1.0, BLRgba32(0xFFE06030u));
  uint32_t n = 1;
  for (int i = 0; i < 400; i++, n++) {
    const BLPointI at(8 + (i % 20) * 60, 8 + (i / 20) * 38);
    if ((i & 3) == 3)
      ctx.fill_mask(at, res.mask24, g);
    else
      ctx.fill_mask(at, res.mask24, BLRgba32(0xFF000000u | (uint32_t(i) * 2654435761u & 0x7F7F7Fu)));
  }
  return n;
}

static uint32_t draw_panels_large(BLContext& ctx, const Resources& res) {
  ctx.fill_all(BLRgba32(0xFFF0F0F0u));
  uint32_t n = 1;
  for (int i = 0; i < 15; i++, n++)
    ctx.blit_image(BLPointI(10 + (i % 5) * 256, 10 + (i / 5) * 260), res.panel256);
  return n;
}

//! Blend mode layers over a picture (Task 6.12): the picture is made of image blits, then MULTIPLY, SCREEN, OVERLAY
//! and SOFT_LIGHT layers (gradients, solid colors, global alpha) are drawn over it, the way an editor composites layers.
static uint32_t draw_blend_layers(BLContext& ctx, const Resources& res) {
  ctx.fill_all(BLRgba32(0xFF202020u));
  uint32_t n = 1;
  for (int i = 0; i < 15; i++, n++)
    ctx.blit_image(BLPointI((i % 5) * 256, (i / 5) * 256 - 40), res.panel256);

  BLGradient shade(BLLinearGradientValues(0, 0, 0, 720));
  shade.add_stop(0.0, BLRgba32(0xFFFFE0C0u));
  shade.add_stop(1.0, BLRgba32(0xFF4060A0u));
  BLGradient glow(BLRadialGradientValues(640, 360, 640, 360, 420));
  glow.add_stop(0.0, BLRgba32(0xC0FFF0A0u));
  glow.add_stop(1.0, BLRgba32(0x00000000u));

  ctx.set_comp_op(BL_COMP_OP_MULTIPLY);
  ctx.fill_round_rect(BLRoundRect(40.5, 30.5, 1200, 660, 24), shade);
  n++;
  ctx.set_comp_op(BL_COMP_OP_SCREEN);
  for (int i = 0; i < 40; i++, n++)
    ctx.fill_circle(BLCircle(80 + (i % 10) * 125, 120 + (i / 10) * 160, 38.5), BLRgba32(0xFF000000u | (i * 2654435761u & 0x7F7F7Fu)));
  ctx.set_comp_op(BL_COMP_OP_OVERLAY);
  ctx.fill_rect(BLRect(0, 0, 1280, 720), glow);
  n++;
  ctx.set_comp_op(BL_COMP_OP_SOFT_LIGHT);
  ctx.set_global_alpha(0.7);
  for (int i = 0; i < 8; i++, n++)
    ctx.fill_ellipse(BLEllipse(160 + i * 140, 360 + 180 * sin(i * 0.8), 120, 70), BLRgba32(i & 1 ? 0xFF20C0F0u : 0xFFF04020u));
  ctx.set_global_alpha(1.0);
  ctx.set_comp_op(BL_COMP_OP_SRC_OVER);
  return n;
}

//! Shared by the UI frame workloads: a toolbar, a side bar, a list and a status bar in the style of newui.
static uint32_t draw_ui(BLContext& ctx, const Resources& res) {
  uint32_t n = 0;
  char buf[48];
  ctx.fill_all(BLRgba32(0xFFF3F3F3u)); n++;

  // Toolbar: gradient background, 16 icon buttons with labels.
  BLGradient bar(BLLinearGradientValues(0, 0, 0, 48));
  bar.add_stop(0.0, BLRgba32(0xFFFFFFFFu));
  bar.add_stop(1.0, BLRgba32(0xFFE0E4EAu));
  ctx.fill_rect(BLRect(0, 0, 1280, 48), bar); n++;
  for (int i = 0; i < 16; i++) {
    ctx.blit_image(BLPointI(12 + i * 76, 8), res.icon16); n++;
    snprintf(buf, sizeof(buf), "Tool %d", i);
    ctx.fill_utf8_text(BLPoint(32 + i * 76, 21), res.font11, buf, SIZE_MAX, BLRgba32(0xFF303030u)); n++;
  }

  // Side bar: 24 tree items.
  ctx.fill_rect(BLRect(0, 48, 220, 728), BLRgba32(0xFFFAFAFAu)); n++;
  ctx.stroke_line(BLPoint(220.5, 48), BLPoint(220.5, 776), BLRgba32(0xFFD0D0D0u)); n++;
  for (int i = 0; i < 24; i++) {
    if (i == 5) {
      ctx.fill_round_rect(BLRoundRect(6, 54 + i * 28, 208, 24, 3), BLRgba32(0xFFCCE0FFu)); n++;
    }
    ctx.blit_image(BLPointI(14, 58 + i * 28), res.icon16); n++;
    snprintf(buf, sizeof(buf), "Folder item %d", i);
    ctx.fill_utf8_text(BLPoint(38, 71 + i * 28), res.font14, buf, SIZE_MAX, BLRgba32(0xFF202020u)); n++;
  }

  // List: header and 30 rows with 4 columns, every row inside its own clip like a child view.
  ctx.fill_rect(BLRect(221, 48, 1059, 28), BLRgba32(0xFFEAEAEAu)); n++;
  for (int c = 0; c < 4; c++) {
    ctx.fill_utf8_text(BLPoint(232 + c * 260, 66), res.font14, c == 0 ? "Name" : c == 1 ? "Size" : c == 2 ? "Type" : "Modified", SIZE_MAX, BLRgba32(0xFF404040u)); n++;
  }
  for (int r = 0; r < 30; r++) {
    const int y = 76 + r * 23;
    ctx.save();
    ctx.clip_to_rect(BLRectI(221, y, 1059, 23));
    if (r & 1) {
      ctx.fill_rect(BLRectI(221, y, 1059, 23), BLRgba32(0xFFFFFFFFu)); n++;
    }
    for (int c = 0; c < 4; c++) {
      snprintf(buf, sizeof(buf), c == 0 ? "document_%03d.txt" : c == 1 ? "%d KB" : c == 2 ? "Text file %d" : "2026-12-%02d 10:00", c == 3 ? r % 28 + 1 : r * 7 + c);
      ctx.fill_utf8_text(BLPoint(232 + c * 260, y + 16), res.font11, buf, SIZE_MAX, BLRgba32(0xFF202020u)); n++;
    }
    ctx.restore();
  }

  // Two buttons and a status bar.
  for (int b = 0; b < 2; b++) {
    BLGradient g(BLLinearGradientValues(0, 740, 0, 766));
    g.add_stop(0.0, BLRgba32(0xFFFDFDFDu));
    g.add_stop(1.0, BLRgba32(0xFFDDE3EAu));
    ctx.fill_round_rect(BLRoundRect(1060.5 + b * 104, 740.5, 96, 26, 4), g); n++;
    ctx.stroke_round_rect(BLRoundRect(1060.5 + b * 104, 740.5, 96, 26, 4), BLRgba32(0xFF8A9AAAu)); n++;
    ctx.fill_utf8_text(BLPoint(1088 + b * 104, 758), res.font14, b ? "Cancel" : "OK", SIZE_MAX, BLRgba32(0xFF202020u)); n++;
  }
  ctx.fill_rect(BLRect(0, 776, 1280, 24), BLRgba32(0xFF2B5797u)); n++;
  ctx.fill_utf8_text(BLPoint(10, 793), res.font11, "Ready - 30 items", SIZE_MAX, BLRgba32(0xFFFFFFFFu)); n++;
  return n;
}

static uint32_t draw_ui_frame(BLContext& ctx, const Resources& res) {
  return draw_ui(ctx, res);
}

//! The frame as newui paints it (Task 6.17): `clear_all()` first, then the tree. On the GPU the clear is a draw of the
//! first group.
static uint32_t draw_ui_frame_cleared(BLContext& ctx, const Resources& res) {
  ctx.clear_all();
  return 1u + draw_ui(ctx, res);
}

//! The same window at 125% DPI, scaled by the transform (Task 6.14): 1600x1000 pixels, and the whole-pixel clips of the
//! list rows get fractional edges (row 1 ends at 99 * 1.25 = 123.75).
static uint32_t draw_ui_frame_dpi(BLContext& ctx, const Resources& res) {
  ctx.scale(1.25);
  return draw_ui(ctx, res);
}

//! newui repaints the dirty rect only: the whole tree is painted inside a clip of one list row.
static uint32_t draw_ui_dirty_rect(BLContext& ctx, const Resources& res) {
  ctx.clip_to_rect(BLRectI(221, 76 + 5 * 23, 1059, 23));
  return draw_ui(ctx, res);
}

static uint32_t draw_large_paths(BLContext& ctx, const Resources& res) {
  ctx.fill_all(BLRgba32(0xFFFFFFFFu));
  uint32_t n = 1;
  for (int i = 0; i < 20; i++, n++) {
    ctx.save();
    ctx.translate(960, 540);
    ctx.rotate(i * 0.157);
    ctx.scale(1000 - i * 30);
    ctx.translate(-0.5, -0.5);
    ctx.fill_path(res.star, BLRgba32(0x30000000u | (i * 2654435761u & 0xFFFFFFu)));
    ctx.restore();
  }
  return n;
}

static uint32_t draw_large_strokes(BLContext& ctx, const Resources& res) {
  ctx.fill_all(BLRgba32(0xFFFFFFFFu));
  ctx.set_stroke_width(3.0);
  uint32_t n = 1;
  for (int i = 0; i < 20; i++, n++) {
    ctx.save();
    ctx.translate(960, 540);
    ctx.rotate(i * 0.157);
    ctx.scale(1000 - i * 30);
    ctx.translate(-0.5, -0.5);
    ctx.set_stroke_transform_order(BL_STROKE_TRANSFORM_ORDER_BEFORE);
    ctx.stroke_path(res.star, BLRgba32(0xC0000000u | (i * 2654435761u & 0xFFFFFFu)));
    ctx.restore();
  }
  return n;
}

static const Workload kWorkloads[] = {
  { "rects-aligned"   , "1000 pixel-aligned 24x16 rects"                    , 1280,  800, draw_rects_aligned    },
  { "rects-fractional", "1000 fractional 23.5x15.25 rects, alpha"           , 1280,  800, draw_rects_fractional },
  { "circles-small"   , "1000 circles r=6"                                  , 1280,  800, draw_circles_small    },
  { "glyph-paths"     , "2000 glyph-sized fill_path (quads + cubics)"       , 1280,  800, draw_glyph_paths      },
  { "buttons"         , "400 round rects, fill + 1px stroke (800 draws)"    , 1280,  800, draw_buttons          },
  { "gradient-buttons", "400 round rects with a linear gradient"           , 1280,  800, draw_gradient_buttons },
  { "text-labels"     , "400 labels, 11px"                                  , 1280,  800, draw_text_labels      },
  { "text-paragraph"  , "50 lines of 11px text"                             , 1280,  800, draw_text_paragraph   },
  { "icons-32"        , "400 blit_image of a 32x32 icon"                    , 1280,  800, draw_icons_small      },
  { "icons-scaled"    , "400 blit_image 32x32 -> 24x24 (bilinear)"          , 1280,  800, draw_icons_scaled     },
  { "mask-icons"      , "400 fill_mask of a 24x24 A8 mask (100 gradient)"   , 1280,  800, draw_mask_icons       },
  { "panels-256"      , "15 blit_image of a 256x256 image"                  , 1280,  800, draw_panels_large     },
  { "blend-layers"    , "15 blits + MULTIPLY/SCREEN/OVERLAY/SOFT_LIGHT"     , 1280,  720, draw_blend_layers     },
  { "ui-frame"        , "newui-like window: toolbar, tree, list, buttons"   , 1280,  800, draw_ui_frame         },
  { "ui-frame-cleared", "clear_all() then ui-frame, as newui paints"        , 1280,  800, draw_ui_frame_cleared },
  { "ui-frame-dpi"    , "ui-frame at 125% (scale 1.25): fractional clips"   , 1600, 1000, draw_ui_frame_dpi     },
  { "ui-dirty-row"    , "same frame clipped to one list row (dirty rect)"   , 1280,  800, draw_ui_dirty_rect    },
  { "large-paths"     , "20 full-screen 128-curve paths, alpha"             , 1920, 1080, draw_large_paths      },
  { "large-strokes"   , "20 full-screen 128-curve paths, 3px stroke"        , 1920, 1080, draw_large_strokes    },
};

// Bench - Timing
// ==============

using Clock = std::chrono::steady_clock;

static double ms_since(Clock::time_point t0, Clock::time_point t1) noexcept {
  return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

struct Series {
  std::vector<double> v;
  void add(double x) { v.push_back(x); }
  double median() const {
    if (v.empty()) return 0.0;
    std::vector<double> s(v);
    std::sort(s.begin(), s.end());
    return s.size() & 1 ? s[s.size() / 2] : 0.5 * (s[s.size() / 2 - 1] + s[s.size() / 2]);
  }
  double min() const { return v.empty() ? 0.0 : *std::min_element(v.begin(), v.end()); }
};

struct Options {
  const char* workload = "all";
  uint32_t frames = 30;
  uint32_t warmup = 5;
  uint32_t cpu_threads = 0;
  //! Flatten tolerance set on every context, 0 keeps the default (0.2). The `diff` column compares two different
  //! flatteners at the default; 0.01 makes it measure the rasterizers (like the tests do).
  double tolerance = 0.0;
  //! Target size override (`--size=WxH`), 0 keeps the size of each workload.
  uint32_t width = 0;
  uint32_t height = 0;
  const char* csv = nullptr;
  //! Directory where the compared CPU and GPU frames are written as `<workload>-cpu.png` / `-gpu.png` (optional).
  const char* save = nullptr;
  //! Image cache mode of the persistent surface: "verify", "hash", "tracked" or "off".
  const char* image_cache = "verify";
  //! Milliseconds slept between GPU frames (`--interval`), 0 = back to back.
  uint32_t interval_ms = 0;
};

//! Applies `--image-cache` to a new surface.
static BLResult setup_image_cache(BLD3D12Surface& surface, const Resources& res, const Options& opt) noexcept {
  if (strcmp(opt.image_cache, "off") == 0)
    return bl_d3d12_surface_set_image_cache_limit(&surface, 1, 0);
  if (strcmp(opt.image_cache, "hash") == 0)
    return bl_d3d12_surface_set_image_cache_match(&surface, 0);
  if (strcmp(opt.image_cache, "tracked") == 0) {
    BL_PROPAGATE(surface.track_image(res.icon16));
    BL_PROPAGATE(surface.track_image(res.icon32));
    return surface.track_image(res.panel256);
  }
  return strcmp(opt.image_cache, "verify") == 0 ? BL_SUCCESS : bl_make_error(BL_ERROR_INVALID_VALUE);
}

struct Result {
  uint32_t draw_calls = 0;
  Series cpu;
  Series cpu_nojit;
  Series cpu_float;
  Series gpu_rec;
  Series gpu_wait;
  Series gpu_frame;
  Series gpu_frame_profiled;
  BLD3D12SurfaceProfile profile {};  // Sum over the profiled frames.
  uint32_t profiled_frames = 0;
  uint32_t max_diff = 0;
  uint32_t float_max_diff = 0;
  BLResult error = BL_SUCCESS;
};

static uint32_t image_max_diff(const BLImage& a, const BLImage& b) noexcept {
  BLImageData da, db;
  if (a.get_data(&da) != BL_SUCCESS || b.get_data(&db) != BL_SUCCESS || da.size != db.size)
    return 256;
  uint32_t m = 0;
  for (int y = 0; y < da.size.h; y++) {
    const uint32_t* pa = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(da.pixel_data) + y * da.stride);
    const uint32_t* pb = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(db.pixel_data) + y * db.stride);
    for (int x = 0; x < da.size.w; x++) {
      for (uint32_t s = 0; s < 32; s += 8) {
        const int ca = int((pa[x] >> s) & 0xFFu), cb = int((pb[x] >> s) & 0xFFu);
        m = std::max<uint32_t>(m, uint32_t(ca > cb ? ca - cb : cb - ca));
      }
    }
  }
  return m;
}

//! Compares an 8-bit image with a floating point image, which is rounded to 8 bits per component first.
static uint32_t image_max_diff_float(const BLImage& a, const BLImage& f) noexcept {
  BLImageData da, df;
  if (a.get_data(&da) != BL_SUCCESS || f.get_data(&df) != BL_SUCCESS || da.size != df.size)
    return 256;
  uint32_t m = 0;
  for (int y = 0; y < da.size.h; y++) {
    const uint32_t* pa = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(da.pixel_data) + y * da.stride);
    const float* pf = reinterpret_cast<const float*>(static_cast<const uint8_t*>(df.pixel_data) + y * df.stride);
    for (int x = 0; x < da.size.w; x++) {
      for (uint32_t c = 0; c < 4; c++) {
        // Components are stored as RGBA, but PRGB32 is 0xAARRGGBB.
        const int ca = int((pa[x] >> (c == 3 ? 24 : 16 - c * 8)) & 0xFFu);
        const int cf = int(std::min(std::max(pf[x * 4 + c], 0.0f), 1.0f) * 255.0f + 0.5f);
        m = std::max<uint32_t>(m, uint32_t(ca > cf ? ca - cf : cf - ca));
      }
    }
  }
  return m;
}

//! Measures frames of a raster context - a context per frame on a persistent image (what newui does per paint).
static BLResult run_cpu(const Workload& w, const Resources& res, const Options& opt, BLImage& img, bool jit, Series& series, uint32_t* draw_calls) {
  BLContextCreateInfo cci {};
  cci.thread_count = opt.cpu_threads;
  if (!jit)
    cci.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;

  // A workload that paints a dirty rect only leaves the rest untouched.
  {
    BLContext c(img);
    c.clear_all();
    c.end();
  }

  for (uint32_t f = 0; f < opt.warmup + opt.frames; f++) {
    Clock::time_point t0 = Clock::now();
    BLContext ctx;
    BL_PROPAGATE(ctx.begin(img, cci));
    if (opt.tolerance > 0.0)
      ctx.set_flatten_tolerance(opt.tolerance);
    *draw_calls = w.draw(ctx, res);
    BL_PROPAGATE(ctx.end());
    Clock::time_point t1 = Clock::now();
    if (f >= opt.warmup)
      series.add(ms_since(t0, t1));
  }
  return BL_SUCCESS;
}

static void run_workload(const Workload& w, const Resources& res, const Options& opt, Result& r) {
  const uint32_t total = opt.warmup + opt.frames;

  BLImage cpu_img(w.width, w.height, BL_FORMAT_PRGB32);
  BLImage nojit_img(w.width, w.height, BL_FORMAT_PRGB32);
  BLImage float_img(w.width, w.height, BL_FORMAT_PRGB128F);
  BLImage gpu_img(w.width, w.height, BL_FORMAT_PRGB32);
  {
    BLContext c(gpu_img);
    c.clear_all();
    c.end();
  }

  if ((r.error = run_cpu(w, res, opt, cpu_img, true, r.cpu, &r.draw_calls)) != BL_SUCCESS ||
      (r.error = run_cpu(w, res, opt, nojit_img, false, r.cpu_nojit, &r.draw_calls)) != BL_SUCCESS ||
      (r.error = run_cpu(w, res, opt, float_img, true, r.cpu_float, &r.draw_calls)) != BL_SUCCESS)
    return;
  r.float_max_diff = image_max_diff_float(cpu_img, float_img);

  // GPU: a context per frame on a persistent surface.
  BLD3D12SurfaceCreateInfo sci {};
  sci.width = uint32_t(w.width);
  sci.height = uint32_t(w.height);
  BLD3D12Surface surface;
  if ((r.error = surface.create(sci)) != BL_SUCCESS)
    return;
  if ((r.error = setup_image_cache(surface, res, opt)) != BL_SUCCESS)
    return;

  for (int pass = 0; pass < 2; pass++) {
    const bool profiled = pass == 1;
    if (profiled && (r.error = bl_d3d12_surface_set_profiling(&surface, true)) != BL_SUCCESS)
      return;

    for (uint32_t f = 0; f < total; f++) {
      if (opt.interval_ms)
        std::this_thread::sleep_for(std::chrono::milliseconds(opt.interval_ms));
      Clock::time_point t0 = Clock::now();
      BLContext ctx;
      BLResult e = ctx.begin(surface);
      if (opt.tolerance > 0.0)
        ctx.set_flatten_tolerance(opt.tolerance);
      Clock::time_point t1 = Clock::now();
      w.draw(ctx, res);
      Clock::time_point t2 = Clock::now();
      if (e == BL_SUCCESS)
        e = ctx.flush(BL_CONTEXT_FLUSH_SYNC);
      Clock::time_point t3 = Clock::now();
      ctx.end();
      Clock::time_point t4 = Clock::now();
      if (e != BL_SUCCESS) {
        r.error = e;
        return;
      }

      if (f < opt.warmup) {
        if (profiled && f + 1 == opt.warmup) {
          BLD3D12SurfaceProfile discard;
          bl_d3d12_surface_get_profile(&surface, &discard, true);
        }
        continue;
      }

      if (profiled) {
        r.gpu_frame_profiled.add(ms_since(t0, t4));
      }
      else {
        r.gpu_rec.add(ms_since(t1, t2));
        r.gpu_wait.add(ms_since(t2, t3));
        r.gpu_frame.add(ms_since(t0, t4));
      }
    }

    if (profiled) {
      if ((r.error = bl_d3d12_surface_get_profile(&surface, &r.profile, true)) != BL_SUCCESS)
        return;
      r.profiled_frames = opt.frames;
      bl_d3d12_surface_set_profiling(&surface, false);
    }
  }

  // One frame into an image to compare with the CPU result.
  {
    BLContextCreateInfo gci {};
    gci.flags = BL_CONTEXT_CREATE_FLAG_GPU_D3D12;
    BLContext ctx;
    if ((r.error = ctx.begin(gpu_img, gci)) != BL_SUCCESS)
      return;
    if (opt.tolerance > 0.0)
      ctx.set_flatten_tolerance(opt.tolerance);
    w.draw(ctx, res);
    if ((r.error = ctx.end()) != BL_SUCCESS)
      return;
  }
  r.max_diff = image_max_diff(cpu_img, gpu_img);

  if (opt.save) {
    const std::string base = std::string(opt.save) + "/" + w.name;
    cpu_img.write_to_file((base + "-cpu.png").c_str());
    gpu_img.write_to_file((base + "-gpu.png").c_str());
  }
}

static bool parse_uint(const char* arg, const char* key, uint32_t* out) {
  const size_t n = strlen(key);
  if (strncmp(arg, key, n) != 0)
    return false;
  *out = uint32_t(strtoul(arg + n, nullptr, 10));
  return true;
}

} // {anonymous}

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; i++) {
    const char* a = argv[i];
    if (strncmp(a, "--workload=", 11) == 0)
      opt.workload = a + 11;
    else if (strncmp(a, "--csv=", 6) == 0)
      opt.csv = a + 6;
    else if (strncmp(a, "--save=", 7) == 0)
      opt.save = a + 7;
    else if (strncmp(a, "--tolerance=", 12) == 0)
      opt.tolerance = atof(a + 12);
    else if (strncmp(a, "--image-cache=", 14) == 0)
      opt.image_cache = a + 14;
    else if (strncmp(a, "--size=", 7) == 0) {
      char* end = nullptr;
      opt.width = uint32_t(strtoul(a + 7, &end, 10));
      opt.height = (end && *end == 'x') ? uint32_t(strtoul(end + 1, nullptr, 10)) : 0u;
    }
    else if (parse_uint(a, "--frames=", &opt.frames) || parse_uint(a, "--warmup=", &opt.warmup) || parse_uint(a, "--cpu-threads=", &opt.cpu_threads) ||
             parse_uint(a, "--interval=", &opt.interval_ms))
      continue;
    else if (strcmp(a, "--list") == 0) {
      for (const Workload& w : kWorkloads)
        printf("%-18s %4dx%-4d  %s\n", w.name, w.width, w.height, w.description);
      return 0;
    }
    else {
      printf("Usage: bl_bench_d3d12 [--workload=<name>|all] [--frames=N] [--warmup=N] [--cpu-threads=N] [--tolerance=<flatten>]\n"
             "                      [--size=WxH] [--csv=<file>] [--save=<dir>] [--image-cache=verify|hash|tracked|off]\n"
             "                      [--interval=<ms>] [--list]\n");
      return strcmp(a, "--help") == 0 ? 0 : 1;
    }
  }
  if (opt.frames == 0)
    opt.frames = 1;

  Resources res;
  if (res.init() != BL_SUCCESS) {
    printf("Failed to create the benchmark resources\n");
    return 1;
  }

  // Skip cleanly on machines without a D3D12 adapter.
  {
    BLD3D12SurfaceCreateInfo sci {};
    sci.width = 16;
    sci.height = 16;
    BLD3D12Surface probe;
    BLResult e = probe.create(sci);
    if (e != BL_SUCCESS) {
      printf("SKIPPED: no usable D3D12 device (error 0x%08X)\n", unsigned(e));
      return 0;
    }
  }

  FILE* csv = nullptr;
  if (opt.csv && fopen_s(&csv, opt.csv, "w") != 0)
    csv = nullptr;
  if (csv)
    fprintf(csv, "workload,width,height,draw_calls,cpu_ms,cpu_min_ms,gpu_rec_ms,gpu_wait_ms,gpu_frame_ms,gpu_frame_min_ms,gpu_frame_profiled_ms,"
                 "gpu_batch_ms,gpu_flatten_ms,gpu_bin_ms,gpu_raster_ms,batches,oom_submits,gpu_draws,uploads,upload_kb,scratch_kb,"
                 "segments_reserved,segments_used,entries_reserved,entries_used,max_diff,"
                 "image_cache,image_hits,image_misses,image_inserts,image_verify_failures,"
                 "gpu_bin_count_ms,gpu_bin_scan_ms,gpu_bin_fill_ms,draw_tiles,fine_tiles,segment_threads,groups,interval_ms,cpu_nojit_ms,cpu_float_ms,float_max_diff\n");

  printf("Frames: %u (+%u warm-up), CPU threads: %u, image cache: %s. Times are medians per frame in ms; GPU time from timestamps (profiled run).\n\n",
         opt.frames, opt.warmup, opt.cpu_threads, opt.image_cache);
  printf("%-17s %6s | %7s %7s %7s | %7s %7s %7s | %7s %7s %7s %7s | %5s %8s %8s | %7s %7s | %4s %5s\n",
         "workload", "draws", "CPU", "nojit", "float", "rec", "wait", "frame", "GPU", "flat", "bin", "raster", "batch", "upKB/fr", "us/draw", "CPU/GPU", "rec/dr", "diff", "fdiff");

  int failures = 0;
  for (Workload w : kWorkloads) {
    if (strcmp(opt.workload, "all") != 0 && strcmp(opt.workload, w.name) != 0)
      continue;

    // `--size` changes the target only, the workload draws the same things (parts may fall outside a smaller target).
    if (opt.width && opt.height) {
      w.width = int(opt.width);
      w.height = int(opt.height);
    }

    Result r;
    run_workload(w, res, opt, r);
    if (r.error != BL_SUCCESS) {
      printf("%-17s FAILED (error 0x%08X)\n", w.name, unsigned(r.error));
      failures++;
      continue;
    }

    const double nf = r.profiled_frames ? double(r.profiled_frames) : 1.0;
    const BLD3D12SurfaceProfile& p = r.profile;
    const double gpu_ms = p.gpu_batch_ms / nf;
    const double cpu = r.cpu.median(), frame = r.gpu_frame.median(), rec = r.gpu_rec.median();
    printf("%-17s %6u | %7.3f %7.3f %7.3f | %7.3f %7.3f %7.3f | %7.3f %7.3f %7.3f %7.3f | %5.1f %8.0f %8.2f | %6.2fx %7.2f | %4u %5u\n",
           w.name, r.draw_calls, cpu, r.cpu_nojit.median(), r.cpu_float.median(), rec, r.gpu_wait.median(), frame,
           gpu_ms, p.gpu_flatten_ms / nf, p.gpu_bin_ms / nf, p.gpu_raster_ms / nf,
           double(p.batches) / nf, double(p.upload_bytes) / 1024.0 / nf,
           r.draw_calls ? 1000.0 * frame / r.draw_calls : 0.0,
           frame > 0.0 ? cpu / frame : 0.0,
           r.draw_calls ? 1000.0 * rec / r.draw_calls : 0.0,
           r.max_diff, r.float_max_diff);

    if (csv) {
      fprintf(csv, "%s,%d,%d,%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.2f,%.2f,%.1f,%.1f,%.1f,%.1f,%.0f,%.0f,%.0f,%.0f,%u,"
                   "%s,%.1f,%.1f,%.1f,%.1f,%.4f,%.4f,%.4f,%.0f,%.0f,%.0f,%.2f,%u,%.4f,%.4f,%u\n",
              w.name, w.width, w.height, r.draw_calls, cpu, r.cpu.min(), rec, r.gpu_wait.median(), frame, r.gpu_frame.min(), r.gpu_frame_profiled.median(),
              gpu_ms, p.gpu_flatten_ms / nf, p.gpu_bin_ms / nf, p.gpu_raster_ms / nf,
              double(p.batches) / nf, double(p.out_of_memory_submits) / nf, double(p.draws) / nf, double(p.uploads) / nf,
              double(p.upload_bytes) / 1024.0 / nf, double(p.scratch_bytes) / 1024.0 / nf,
              double(p.segments_reserved) / nf, double(p.segments_used) / nf, double(p.entries_reserved) / nf, double(p.entries_used) / nf,
              r.max_diff,
              opt.image_cache, double(p.image_hits) / nf, double(p.image_misses) / nf, double(p.image_inserts) / nf,
              double(p.image_verify_failures) / nf,
              p.gpu_bin_count_ms / nf, p.gpu_bin_scan_ms / nf, p.gpu_bin_fill_ms / nf,
              double(p.draw_tiles) / nf, double(p.fine_tiles) / nf, double(p.segment_threads) / nf,
              double(p.merged_groups) / nf, opt.interval_ms,
              r.cpu_nojit.median(), r.cpu_float.median(), r.float_max_diff);
    }
  }

  printf("\nCPU / nojit / float = raster context frame (8-bit JIT / 8-bit without JIT / PRGB128F); rec / wait / frame = GPU context draw calls / flush(SYNC) / whole frame (wall time);\n"
         "GPU / flat / bin / raster = GPU time per frame from timestamps (batch total and the three passes summed over draws);\n"
         "batch = batches per frame; upKB/fr = upload ring KB per frame; us/draw = GPU frame / draw calls; rec/dr = record us per draw;\n"
         "CPU/GPU > 1 means the GPU frame is faster; diff = max channel difference of one GPU frame vs the CPU frame;\n"
         "fdiff = the same for the float frame rounded to 8 bits.\n");

  if (csv)
    fclose(csv);
  return failures ? 1 : 0;
}
