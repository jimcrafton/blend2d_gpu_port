// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

// Tests rendering into floating point (BL_FORMAT_PRGB128F) targets and drawing floating point images into 8-bit targets.
//
// Expected results are either calculated independently in double precision or compared with an 8-bit rendering context,
// which can only catch differences greater than the precision of 8-bit pixels.

#include <blend2d/blend2d.h>
#include <blend2d-testing/resources/abeezee_regular_ttf.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdio.h>
#include <string.h>
#include <vector>

namespace FloatTests {

// Float Tests - Utilities
// =======================

static int failure_count = 0;
static int check_count = 0;

#define CHECK(COND, ...)                                                       \
  do {                                                                         \
    check_count++;                                                             \
    if (!(COND)) {                                                             \
      failure_count++;                                                         \
      printf("  FAILED: %s (line %d): ", #COND, __LINE__);                     \
      printf(__VA_ARGS__);                                                     \
      printf("\n");                                                            \
    }                                                                          \
  } while (0)

#define CHECK_RESULT(EXPR, EXPECTED)                                           \
  do {                                                                         \
    BLResult r_ = (EXPR);                                                      \
    CHECK(r_ == BLResult(EXPECTED), "%s returned 0x%08X", #EXPR, unsigned(r_));\
  } while (0)

struct Pixel { float r, g, b, a; };

// Creates a zero initialized image (pixels of a newly created BLImage are uninitialized).
static BLImage make_image(int w, int h, BLFormat format = BL_FORMAT_PRGB128F) {
  BLImage img;
  BLImageData data;

  CHECK_RESULT(img.create(w, h, format), BL_SUCCESS);
  CHECK_RESULT(img.make_mutable(&data), BL_SUCCESS);

  for (int y = 0; y < h; y++)
    memset(static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride, 0, size_t(w) * (img.depth() / 8u));
  return img;
}

static Pixel pixel_at(const BLImage& img, int x, int y) {
  BLImageData data;
  img.get_data(&data);

  Pixel p;
  memcpy(&p, static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride + size_t(x) * sizeof(Pixel), sizeof(Pixel));
  return p;
}

static bool pixel_near(const Pixel& p, double r, double g, double b, double a, double epsilon) {
  return std::abs(double(p.r) - r) <= epsilon && std::abs(double(p.g) - g) <= epsilon &&
         std::abs(double(p.b) - b) <= epsilon && std::abs(double(p.a) - a) <= epsilon;
}

#define CHECK_PIXEL(IMG, X, Y, R, G, B, A, EPSILON)                            \
  do {                                                                         \
    Pixel p_ = pixel_at(IMG, X, Y);                                            \
    CHECK(pixel_near(p_, R, G, B, A, EPSILON),                                 \
      "[%d, %d] is (%.9g, %.9g, %.9g, %.9g)",                                  \
      X, Y, double(p_.r), double(p_.g), double(p_.b), double(p_.a));           \
  } while (0)

// Float Tests - Exact Coverage
// ============================

typedef std::vector<BLPoint> Polygon;

// Clips the polygon by a half-plane `sign * (coordinate - limit) >= 0` (Sutherland-Hodgman).
static Polygon clip_polygon(const Polygon& in, bool vertical, double limit, double sign) {
  Polygon out;
  for (size_t i = 0; i < in.size(); i++) {
    BLPoint a = in[i];
    BLPoint b = in[(i + 1) % in.size()];

    double da = sign * ((vertical ? a.y : a.x) - limit);
    double db = sign * ((vertical ? b.y : b.x) - limit);

    if (da >= 0.0)
      out.push_back(a);
    if ((da > 0.0 && db < 0.0) || (da < 0.0 && db > 0.0)) {
      double t = da / (da - db);
      out.push_back(BLPoint(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t));
    }
  }
  return out;
}

// Returns an exact area of a pixel covered by a convex polygon.
static double exact_coverage(const Polygon& polygon, int x, int y) {
  Polygon p = clip_polygon(polygon, false, double(x), 1.0);
  p = clip_polygon(p, false, double(x + 1), -1.0);
  p = clip_polygon(p, true, double(y), 1.0);
  p = clip_polygon(p, true, double(y + 1), -1.0);

  double area = 0.0;
  for (size_t i = 0; i < p.size(); i++) {
    const BLPoint& a = p[i];
    const BLPoint& b = p[(i + 1) % p.size()];
    area += (a.x - double(x)) * (b.y - double(y)) - (b.x - double(x)) * (a.y - double(y));
  }
  return std::abs(area) * 0.5;
}

// Calculates exact coverage of an arbitrary polygon by accumulating signed areas in double precision. If edges cross each
// other the coverage of such pixel is not its real area, but it's what an analytic rasterizer is supposed to calculate.
class ExactRasterizer {
public:
  int _w, _h;
  std::vector<double> _cells;

  ExactRasterizer(int w, int h) : _w(w), _h(h), _cells(size_t(w + 1) * size_t(h)) {}

  void add_line(BLPoint a, BLPoint b) {
    if (a.y == b.y)
      return;

    double sign = a.y < b.y ? 1.0 : -1.0;
    if (sign < 0.0)
      std::swap(a, b);

    double dx = (b.x - a.x) / (b.y - a.y);
    double y0 = a.y;
    while (y0 < b.y) {
      double y1 = std::min(b.y, std::floor(y0) + 1.0);
      add_row(int(std::floor(y0)), a.x + (y0 - a.y) * dx, a.x + (y1 - a.y) * dx, (y1 - y0) * sign);
      y0 = y1;
    }
  }

  void add_row(int y, double x0, double x1, double dy) {
    if (x0 > x1)
      std::swap(x0, x1);

    double w = x1 - x0;
    double x = x0;
    do {
      double end = std::min(x1, std::floor(x) + 1.0);
      double part = w > 0.0 ? dy * (end - x) / w : dy;
      double mid = (x + end) * 0.5 - std::floor(x);
      double* cell = &_cells[size_t(y) * size_t(_w + 1) + size_t(std::floor(x))];
      cell[0] += part * (1.0 - mid);
      cell[1] += part * mid;
      x = end;
    } while (x < x1);
  }

  std::vector<double> finish(BLFillRule fill_rule = BL_FILL_RULE_NON_ZERO) const {
    std::vector<double> out;
    for (int y = 0; y < _h; y++) {
      double cover = 0.0;
      for (int x = 0; x < _w; x++) {
        cover += _cells[size_t(y) * size_t(_w + 1) + size_t(x)];
        double m = std::abs(cover);
        if (fill_rule == BL_FILL_RULE_EVEN_ODD)
          m = std::abs(m - 2.0 * std::floor(m * 0.5 + 0.5));
        out.push_back(std::min(m, 1.0));
      }
    }
    return out;
  }
};

// Float Tests - Color
// ===================

static void test_layering() {
  printf("Testing accumulation of translucent layers\n");

  static const double alphas[] = { 0.001, 0.002, 0.010, 0.5 };
  constexpr int kLayerCount = 200;

  for (double alpha : alphas) {
    // The alpha can be specified by a color, global alpha, or style alpha - and layers can be boxes or paths.
    for (int alpha_source = 0; alpha_source < 3; alpha_source++) {
      BLImage img = make_image(16, 16);
      BLContext ctx;
      CHECK_RESULT(ctx.begin(img), BL_SUCCESS);
      CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);

      BLRgba color(1.0f, 1.0f, 1.0f, alpha_source == 0 ? float(alpha) : 1.0f);
      if (alpha_source == 1) CHECK_RESULT(ctx.set_global_alpha(alpha), BL_SUCCESS);
      if (alpha_source == 2) CHECK_RESULT(ctx.set_fill_alpha(alpha), BL_SUCCESS);
      CHECK_RESULT(ctx.set_fill_style(color), BL_SUCCESS);

      double expected = 0.0;
      for (int i = 0; i < kLayerCount; i++) {
        expected = expected * (1.0 - alpha) + alpha;
        if (i & 1)
          CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
        else
          CHECK_RESULT(ctx.fill_triangle(-100.0, -100.0, 200.0, -100.0, -100.0, 200.0), BL_SUCCESS);
      }
      CHECK_RESULT(ctx.end(), BL_SUCCESS);

      CHECK_PIXEL(img, 3, 3, expected, expected, expected, expected, 1e-5);
      if (alpha_source == 0)
        printf("  alpha=%.3f result=%.7f exact=%.7f\n", alpha, double(pixel_at(img, 3, 3).r), expected);
    }
  }
}

static void test_color_range() {
  printf("Testing colors outside of [0, 1] range\n");

  const float kInf = std::numeric_limits<float>::infinity();
  const float kNaN = std::numeric_limits<float>::quiet_NaN();
  const BLRgba hdr(4.0f, 0.5f, -0.2f, 1.0f);

  BLImage img = make_image(8, 8);
  BLContext ctx;
  CHECK_RESULT(ctx.begin(img), BL_SUCCESS);

  // Implicit style.
  CHECK_RESULT(ctx.set_fill_style(hdr), BL_SUCCESS);
  BLVar var;
  BLRgba stored;
  CHECK_RESULT(ctx.get_fill_style(var), BL_SUCCESS);
  CHECK_RESULT(var.to_rgba(&stored), BL_SUCCESS);
  CHECK(stored == hdr, "(%g, %g, %g, %g)", double(stored.r), double(stored.g), double(stored.b), double(stored.a));

  CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
  CHECK_PIXEL(img, 0, 0, double(hdr.r), double(hdr.g), double(hdr.b), double(hdr.a), 0.0);

  // Explicit style.
  CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
  CHECK_PIXEL(img, 7, 7, 0.0, 0.0, 0.0, 0.0, 0.0);
  CHECK_RESULT(ctx.fill_rect(BLRectI(0, 0, 8, 8), hdr), BL_SUCCESS);
  CHECK_PIXEL(img, 7, 7, double(hdr.r), double(hdr.g), double(hdr.b), double(hdr.a), 0.0);

  // Style passed as a variant.
  CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
  CHECK_RESULT(ctx.set_fill_style(BLVar(hdr)), BL_SUCCESS);
  CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
  CHECK_PIXEL(img, 5, 5, double(hdr.r), double(hdr.g), double(hdr.b), double(hdr.a), 0.0);

  // Colors are premultiplied and alpha is always clamped.
  CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
  CHECK_RESULT(ctx.fill_all(BLRgba(4.0f, 0.5f, -0.2f, 0.25f)), BL_SUCCESS);
  CHECK_PIXEL(img, 0, 0, 1.0, 0.125, -0.05, 0.25, 1e-7);

  CHECK_RESULT(ctx.fill_all(BLRgba(2.0f, 1.0f, 0.5f, 5.0f)), BL_SUCCESS);
  CHECK_PIXEL(img, 0, 0, 2.0, 1.0, 0.5, 1.0, 0.0);
  CHECK_RESULT(ctx.set_fill_style(BLRgba(3.0f, 1.0f, 0.5f, 5.0f)), BL_SUCCESS);
  CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
  CHECK_PIXEL(img, 0, 0, 3.0, 1.0, 0.5, 1.0, 0.0);

  // NaNs and infinities disable the style.
  const BLRgba invalid[] = {
    BLRgba(kNaN, 0.0f, 0.0f, 1.0f), BLRgba(0.0f, 0.0f, 0.0f, kNaN),
    BLRgba(0.0f, kInf, 0.0f, 1.0f), BLRgba(0.0f, 0.0f, -kInf, 1.0f), BLRgba(0.0f, 0.0f, 0.0f, kInf)
  };
  for (const BLRgba& c : invalid) {
    CHECK_RESULT(ctx.fill_all(c), BL_SUCCESS);
    CHECK_RESULT(ctx.set_fill_style(c), BL_SUCCESS);
    CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
    CHECK_PIXEL(img, 0, 0, 3.0, 1.0, 0.5, 1.0, 0.0);
  }

  // Integer colors must keep their precision.
  BLRgba64 c64(0x1234, 0x0102, 0xFFFE, 0x8001);
  double a64 = 0x8001 / 65535.0;
  for (int i = 0; i < 2; i++) {
    CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
    if (i == 0) {
      CHECK_RESULT(ctx.fill_all(c64), BL_SUCCESS);
    }
    else {
      CHECK_RESULT(ctx.set_fill_style(c64), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
    }
    CHECK_PIXEL(img, 1, 1, 0x1234 / 65535.0 * a64, 0x0102 / 65535.0 * a64, 0xFFFE / 65535.0 * a64, a64, 1e-6);
  }

  for (uint32_t i = 0; i < 256; i++) {
    CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
    BLRgba32 c32(i, 255 - i, 0, i);
    if (i & 1) {
      CHECK_RESULT(ctx.fill_all(c32), BL_SUCCESS);
    }
    else {
      CHECK_RESULT(ctx.set_fill_style(c32), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
    }
    double a = i / 255.0;
    CHECK_PIXEL(img, 1, 1, a * a, (255 - i) / 255.0 * a, 0.0, a, 1e-6);
  }

  // Opaque colors must stay exactly opaque.
  CHECK_RESULT(ctx.fill_all(BLRgba32(0xFFFFFFFFu)), BL_SUCCESS);
  for (int i = 1; i < 200; i++) {
    CHECK_RESULT(ctx.fill_all(BLRgba(0.5f, 0.25f, 1.0f, float(i) / 200.0f)), BL_SUCCESS);
    CHECK(pixel_at(img, 2, 2).a == 1.0f, "alpha is %.9g", double(pixel_at(img, 2, 2).a));
  }

  // The default style is opaque black, which should also be the color used after reattaching.
  CHECK_RESULT(ctx.end(), BL_SUCCESS);
  CHECK_RESULT(ctx.begin(img), BL_SUCCESS);
  CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
  CHECK_PIXEL(img, 2, 2, 0.0, 0.0, 0.0, 1.0, 0.0);
}

static void test_operators() {
  printf("Testing composition operators and alpha\n");

  const double d[4] = { 0.5, 2.0, -0.25, 0.5 };
  const double s[4] = { 1.5, 0.125, 0.25, 0.5 }; // Premultiplied.
  const BLRgba dst_color(1.0f, 4.0f, -0.5f, 0.5f);
  const BLRgba src_color(3.0f, 0.25f, 0.5f, 0.5f);

  static const double alphas[] = { 1.0, 0.7, 1.0 / 512.0, 1e-7, 0.0 };

  for (double alpha : alphas) {
    for (int op = 0; op < 4; op++) {
      for (int is_path = 0; is_path < 2; is_path++) {
        for (int alpha_mode = 0; alpha_mode < 2; alpha_mode++) {
          BLImage img = make_image(70, 5);
          BLContext ctx(img);

          CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_COPY), BL_SUCCESS);
          CHECK_RESULT(ctx.fill_all(dst_color), BL_SUCCESS);
          CHECK_PIXEL(img, 0, 0, d[0], d[1], d[2], d[3], 0.0);

          static const BLCompOp ops[] = { BL_COMP_OP_SRC_OVER, BL_COMP_OP_SRC_COPY, BL_COMP_OP_CLEAR, BL_COMP_OP_DST_COPY };
          CHECK_RESULT(ctx.set_comp_op(ops[op]), BL_SUCCESS);

          // Both orders must provide the same effective alpha.
          if (alpha_mode == 0) {
            CHECK_RESULT(ctx.set_global_alpha(alpha), BL_SUCCESS);
          }
          else {
            CHECK_RESULT(ctx.set_fill_alpha(alpha), BL_SUCCESS);
            CHECK_RESULT(ctx.set_global_alpha(1.0), BL_SUCCESS);
          }

          CHECK_RESULT(ctx.save(), BL_SUCCESS);
          CHECK_RESULT(ctx.set_global_alpha(0.0), BL_SUCCESS);
          CHECK_RESULT(ctx.fill_all(src_color), BL_SUCCESS);
          CHECK_RESULT(ctx.restore(), BL_SUCCESS);

          if (is_path)
            CHECK_RESULT(ctx.fill_triangle(-100.0, -100.0, 300.0, -100.0, -100.0, 300.0, src_color), BL_SUCCESS);
          else
            CHECK_RESULT(ctx.fill_all(src_color), BL_SUCCESS);
          CHECK_RESULT(ctx.end(), BL_SUCCESS);

          double e[4];
          for (int i = 0; i < 4; i++) {
            if (op == 0) e[i] = s[i] * alpha + d[i] * (1.0 - s[3] * alpha);
            if (op == 1) e[i] = s[i] * alpha + d[i] * (1.0 - alpha);
            if (op == 2) e[i] = d[i] * (1.0 - alpha);
            if (op == 3) e[i] = d[i];
          }
          for (int x = 0; x < 70; x += 23)
            CHECK_PIXEL(img, x, 4, e[0], e[1], e[2], e[3], 5e-7);
        }
      }
    }
  }

  // Clearing ignores the operator, style, and alpha.
  BLImage img = make_image(16, 16);
  BLContext ctx(img);
  CHECK_RESULT(ctx.fill_all(src_color), BL_SUCCESS);
  CHECK_RESULT(ctx.set_global_alpha(0.25), BL_SUCCESS);
  CHECK_RESULT(ctx.clear_rect(BLRectI(4, 4, 8, 8)), BL_SUCCESS);
  for (int y = 0; y < 16; y++) {
    for (int x = 0; x < 16; x++) {
      bool inside = x >= 4 && x < 12 && y >= 4 && y < 12;
      CHECK_PIXEL(img, x, y, inside ? 0.0 : s[0], inside ? 0.0 : s[1], inside ? 0.0 : s[2], inside ? 0.0 : s[3], 0.0);
    }
  }
}

// Float Tests - Coverage
// ======================

struct CoverageStats {
  double sum = 0.0;
  double max = 0.0;
  size_t count = 0;

  void add(double error) {
    sum += error;
    max = std::max(max, error);
    count++;
  }

  double mean() const { return count ? sum / double(count) : 0.0; }
};

static void test_triangle_coverage() {
  printf("Testing coverage of triangles\n");

  // Widths that are not a multiple of 4 and those that span multiple bit-words are important for the filler.
  static const int widths[] = { 64, 61, 300, 517, 3, 1 };
  constexpr int kHeight = 90;

  BLRandom rnd(0x1234);
  CoverageStats stats;

  for (int w : widths) {
    for (int n = 0; n < 60; n++) {
      Polygon tri(3);
      for (BLPoint& pt : tri) {
        pt.x = rnd.next_double() * w;
        pt.y = rnd.next_double() * kHeight;
      }

      BLImage img = make_image(w, kHeight);
      BLContext ctx(img);
      CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
      CHECK_RESULT(ctx.set_fill_rule(n & 1 ? BL_FILL_RULE_EVEN_ODD : BL_FILL_RULE_NON_ZERO), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_polygon(tri.data(), tri.size(), BLRgba(1.0f, 1.0f, 1.0f, 1.0f)), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);

      for (int y = 0; y < kHeight; y++) {
        for (int x = 0; x < w; x++) {
          double exact = exact_coverage(tri, x, y);
          Pixel p = pixel_at(img, x, y);
          double error = std::abs(exact - double(p.a));

          // Only edges are interesting, the inner and outer area would only make the mean error smaller.
          if ((exact > 0.0 && exact < 1.0) || error != 0.0)
            stats.add(error);
          if (p.r != p.a || p.g != p.a || p.b != p.a || !(p.a >= 0.0f && p.a <= 1.0f))
            CHECK(false, "[%d, %d] is (%g, %g, %g, %g)", x, y, double(p.r), double(p.g), double(p.b), double(p.a));
        }
      }
    }
  }

  printf("  pixels=%u mean=%.5f max=%.5f\n", unsigned(stats.count), stats.mean(), stats.max);
  CHECK(stats.mean() <= 0.0002, "mean error is %.6f", stats.mean());
  CHECK(stats.max <= 0.0010, "max error is %.6f", stats.max);
}

// Tests polygons having edges that cross each other. The 8-bit context is only measured to know how accurate it is, which
// is important for tests that compare both contexts.
static void test_polygon_coverage() {
  printf("Testing coverage of self-intersecting polygons\n");

  constexpr int kW = 200;
  constexpr int kH = 120;
  constexpr size_t kPointCount = 12;

  BLRandom rnd(0x9876);
  CoverageStats stats[2];

  for (int n = 0; n < 600; n++) {
    BLFillRule fill_rule = n & 1 ? BL_FILL_RULE_EVEN_ODD : BL_FILL_RULE_NON_ZERO;
    ExactRasterizer reference(kW, kH);
    BLPoint pts[kPointCount];

    for (BLPoint& pt : pts) {
      pt.x = rnd.next_double() * kW;
      pt.y = rnd.next_double() * kH;
    }
    for (size_t i = 0; i < kPointCount; i++)
      reference.add_line(pts[i], pts[(i + 1) % kPointCount]);
    std::vector<double> exact = reference.finish(fill_rule);

    for (int i = 0; i < 2; i++) {
      BLContextCreateInfo create_info {};
      create_info.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;

      BLImage img = make_image(kW, kH, i ? BL_FORMAT_PRGB32 : BL_FORMAT_PRGB128F);
      BLContext ctx(img, create_info);
      CHECK_RESULT(ctx.set_fill_rule(fill_rule), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_polygon(pts, kPointCount, BLRgba32(0xFFFFFFFFu)), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);

      BLImageData data;
      img.get_data(&data);

      for (int y = 0; y < kH; y++) {
        // All components of a pixel are the same.
        const uint8_t* line = static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride;
        for (int x = 0; x < kW; x++) {
          double e = exact[size_t(y * kW + x)];
          double error = std::abs(e - (i ? double(line[x * 4]) / 255.0 : double(pixel_at(img, x, y).a)));
          if ((e > 1e-9 && e < 1.0 - 1e-9) || error > 1e-9)
            stats[i].add(error);
        }
      }
    }
  }

  printf("  mean=%.5f max=%.5f (8-bit context mean=%.5f max=%.5f)\n", stats[0].mean(), stats[0].max, stats[1].mean(), stats[1].max);
  CHECK(stats[0].mean() <= 0.0002, "mean error is %.6f", stats[0].mean());
  CHECK(stats[0].max <= 0.0020, "max error is %.6f", stats[0].max);
}

// Tests that accumulated coverage doesn't overflow if a path covers the same area many times.
static void test_winding_number() {
  printf("Testing paths that have a high winding number\n");

  for (int count : { 63, 64, 127, 128, 129, 255, 256, 1000, 4096 }) {
    for (int mode = 0; mode < 3; mode++) {
      BLPath path;
      for (int i = 0; i < count; i++) {
        path.move_to(2.25, 2.0);
        path.line_to(40.0, 2.0);
        path.line_to(40.0, 30.0);
        path.line_to(2.25, 30.0);
        path.close();
      }

      BLImage img = make_image(44, 32);
      BLContextCreateInfo create_info {};
      create_info.thread_count = mode == 2 ? 2 : 0;

      BLContext ctx(img, create_info);
      CHECK_RESULT(ctx.set_fill_rule(mode == 1 ? BL_FILL_RULE_EVEN_ODD : BL_FILL_RULE_NON_ZERO), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_path(path, BLRgba(1.0f, 1.0f, 1.0f, 1.0f)), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);

      double e = mode == 1 ? double(count & 1) : 1.0;
      CHECK_PIXEL(img,  1, 10, 0.0, 0.0, 0.0, 0.0, 0.0);
      CHECK_PIXEL(img, 20, 10, e, e, e, e, 0.0);
      CHECK_PIXEL(img, 39, 29, e, e, e, e, 0.0);
      CHECK_PIXEL(img, 41, 10, 0.0, 0.0, 0.0, 0.0, 0.0);
    }
  }

  // Polygons that cancel each other out must leave nothing behind, even if their area has to be rounded.
  BLRandom rnd(0x2468);
  for (int n = 0; n < 200; n++) {
    BLPoint pts[2][7];
    for (size_t i = 0; i < 7; i++) {
      pts[0][i].x = rnd.next_double() * 100.0;
      pts[0][i].y = rnd.next_double() * 80.0;
      pts[1][6 - i] = pts[0][i];
    }

    BLPath path;
    CHECK_RESULT(path.add_polygon(pts[0], 7), BL_SUCCESS);
    CHECK_RESULT(path.add_polygon(pts[1], 7), BL_SUCCESS);

    BLImage img = make_image(100, 80);
    BLContext ctx(img);
    CHECK_RESULT(ctx.fill_path(path, BLRgba(1.0f, 1.0f, 1.0f, 1.0f)), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);
    CHECK(img.equals(make_image(100, 80)), "n=%d", n);
  }
}

// Tests coordinates close to the maximum size of an image, which have the greatest fixed point representation.
static void test_large_targets() {
  printf("Testing coverage of large targets\n");

  constexpr int kLarge = 65535;
  constexpr int kSmall = 9;

  for (int vertical = 0; vertical < 2; vertical++) {
    for (uint32_t thread_count = 0; thread_count <= 2; thread_count += 2) {
      BLContextCreateInfo create_info {};
      create_info.thread_count = thread_count;

      BLImage img = vertical ? make_image(kSmall, kLarge) : make_image(kLarge, kSmall);
      BLContext ctx(img, create_info);

      auto point = [&](double a, double b) { return vertical ? BLPoint(b, a) : BLPoint(a, b); };

      // The first triangle spans the whole target, others are small, and there is a fractional rectangle at the end.
      Polygon triangles[3] = {
        { point(0.3, 0.4), point(65534.7, 1.3), point(70.1, 2.9) },
        { point(65500.3, 3.2), point(65534.9, 5.1), point(65510.2, 5.9) },
        { point(65529.1, 6.1), point(65534.3, 6.4), point(65531.7, 8.8) }
      };
      for (const Polygon& triangle : triangles)
        CHECK_RESULT(ctx.fill_polygon(triangle.data(), triangle.size(), BLRgba(1.0f, 1.0f, 1.0f, 1.0f)), BL_SUCCESS);
      BLPoint r0 = point(65520.25, 6.5), r1 = point(65525.5, 8.125);
      CHECK_RESULT(ctx.fill_rect(BLRect(r0.x, r0.y, r1.x - r0.x, r1.y - r0.y), BLRgba(1.0f, 1.0f, 1.0f, 1.0f)), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);

      double max_error = 0.0;
      Polygon rect { r0, BLPoint(r1.x, r0.y), r1, BLPoint(r0.x, r1.y) };
      for (int a = 0; a < kLarge; a += a == 200 ? 65200 : 1) {
        for (int b = 0; b < kSmall; b++) {
          int x = vertical ? b : a;
          int y = vertical ? a : b;
          double transparent = 1.0 - exact_coverage(rect, x, y);
          for (const Polygon& triangle : triangles)
            transparent *= 1.0 - exact_coverage(triangle, x, y);
          max_error = std::max(max_error, std::abs(1.0 - transparent - double(pixel_at(img, x, y).a)));
        }
      }
      CHECK(max_error <= 0.001, "vertical=%d threads=%u error=%g", vertical, thread_count, max_error);
    }
  }
}

// Tests filled and stroked cubic curves. The reference stroke is calculated by offsetting points of the curve in the
// direction of its normal, so it doesn't depend on how Blend2D approximates it.
static void test_curve_coverage() {
  printf("Testing coverage of curves\n");

  constexpr int kSize = 450;
  constexpr int kStepCount = 5000;
  constexpr double kStrokeWidth = 10.0;

  const BLPoint c[4] = { BLPoint(25.3, 105.7), BLPoint(265.3, 45.7), BLPoint(185.3, 405.7), BLPoint(425.3, 345.7) };

  ExactRasterizer fill_reference(kSize, kSize);
  ExactRasterizer stroke_reference(kSize, kSize);
  BLPoint prev[3];
  BLPoint first[3];

  for (int i = 0; i <= kStepCount; i++) {
    double t = double(i) / kStepCount;
    double u = 1.0 - t;
    BLPoint p = c[0] * (u * u * u) + c[1] * (3.0 * u * u * t) + c[2] * (3.0 * u * t * t) + c[3] * (t * t * t);
    BLPoint d = (c[1] - c[0]) * (u * u) + (c[2] - c[1]) * (2.0 * u * t) + (c[3] - c[2]) * (t * t);
    BLPoint n = BLPoint(d.y, -d.x) * (kStrokeWidth * 0.5 / std::sqrt(d.x * d.x + d.y * d.y));

    BLPoint pts[3] = { p, p + n, p - n };
    if (i == 0) {
      memcpy(first, pts, sizeof(pts));
    }
    else {
      fill_reference.add_line(prev[0], pts[0]);
      stroke_reference.add_line(prev[1], pts[1]);
      stroke_reference.add_line(pts[2], prev[2]);
    }
    memcpy(prev, pts, sizeof(pts));
  }

  // The fill is closed by two lines, so the area is only on a single side of the curve.
  BLPoint corner(25.3, 425.7);
  fill_reference.add_line(prev[0], corner);
  fill_reference.add_line(corner, first[0]);
  stroke_reference.add_line(prev[1], prev[2]);
  stroke_reference.add_line(first[2], first[1]);

  const std::vector<double> references[2] = { fill_reference.finish(), stroke_reference.finish() };

  struct TestCase { const char* name; int op; double scale; double tolerance; double max_error; };
  static const TestCase test_cases[] = {
    { "fill   default"         , 0,  1.0, 0.0   , 0.0120 },
    { "fill   tolerance=0.0005", 0,  1.0, 0.0005, 0.0010 },
    { "stroke default"         , 1,  1.0, 0.0   , 0.0500 },
    { "stroke default scale=10", 1, 10.0, 0.0   , 0.0800 }
  };

  for (const TestCase& tc : test_cases) {
    BLPath path;
    path.move_to(c[0] / tc.scale);
    path.cubic_to(c[1] / tc.scale, c[2] / tc.scale, c[3] / tc.scale);
    if (tc.op == 0)
      path.line_to(corner / tc.scale);

    BLImage img = make_image(kSize, kSize);
    BLContext ctx(img);
    if (tc.tolerance != 0.0)
      CHECK_RESULT(ctx.set_flatten_tolerance(tc.tolerance), BL_SUCCESS);
    CHECK_RESULT(ctx.scale(tc.scale), BL_SUCCESS);
    CHECK_RESULT(ctx.set_stroke_width(kStrokeWidth / tc.scale), BL_SUCCESS);
    if (tc.op == 0)
      CHECK_RESULT(ctx.fill_path(path, BLRgba(1.0f, 1.0f, 1.0f, 1.0f)), BL_SUCCESS);
    else
      CHECK_RESULT(ctx.stroke_path(path, BLRgba(1.0f, 1.0f, 1.0f, 1.0f)), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);

    CoverageStats stats;
    for (int y = 0; y < kSize; y++) {
      for (int x = 0; x < kSize; x++) {
        double exact = references[tc.op][size_t(y * kSize + x)];
        double error = std::abs(exact - double(pixel_at(img, x, y).a));
        if ((exact > 1e-9 && exact < 1.0 - 1e-9) || error > 1e-9)
          stats.add(error);
      }
    }

    printf("  %s mean=%.5f max=%.5f\n", tc.name, stats.mean(), stats.max);
    CHECK(stats.max <= tc.max_error, "%s - max error is %.6f", tc.name, stats.max);
  }
}

static void test_approximation_options() {
  printf("Testing approximation options\n");

  struct Limits { BLFormat format; double flatten_default, flatten_min, simplify_default, simplify_min, simplify_max; };
  static const Limits limits[] = {
    { BL_FORMAT_PRGB32  , 0.2 , 0.01  , 0.05 , 0.05  , 0.05 },
    { BL_FORMAT_PRGB128F, 0.01, 0.0005, 0.001, 0.0001, 0.50 }
  };

  for (const Limits& l : limits) {
    BLImage img = make_image(8, 8, l.format);
    BLContext ctx(img);

    // The second pass verifies that attaching the image again resets the options.
    for (int pass = 0; pass < 2; pass++) {
      CHECK(ctx.flatten_tolerance() == l.flatten_default, "%g", ctx.flatten_tolerance());
      CHECK(ctx.approximation_options().simplify_tolerance == l.simplify_default, "%g", ctx.approximation_options().simplify_tolerance);

      CHECK_RESULT(ctx.save(), BL_SUCCESS);
      CHECK_RESULT(ctx.set_flatten_tolerance(0.0), BL_SUCCESS);
      CHECK(ctx.flatten_tolerance() == l.flatten_min, "%g", ctx.flatten_tolerance());

      BLApproximationOptions options = bl_default_approximation_options;
      options.flatten_tolerance = 0.0;
      options.simplify_tolerance = 0.0;
      CHECK_RESULT(ctx.set_approximation_options(options), BL_SUCCESS);
      CHECK(ctx.flatten_tolerance() == l.flatten_min, "%g", ctx.flatten_tolerance());
      CHECK(ctx.approximation_options().simplify_tolerance == l.simplify_min, "%g", ctx.approximation_options().simplify_tolerance);

      options.flatten_tolerance = 100.0;
      options.simplify_tolerance = 100.0;
      CHECK_RESULT(ctx.set_approximation_options(options), BL_SUCCESS);
      CHECK(ctx.flatten_tolerance() == 0.5, "%g", ctx.flatten_tolerance());
      CHECK(ctx.approximation_options().simplify_tolerance == l.simplify_max, "%g", ctx.approximation_options().simplify_tolerance);

      options.simplify_tolerance = std::numeric_limits<double>::quiet_NaN();
      CHECK_RESULT(ctx.set_approximation_options(options), l.format == BL_FORMAT_PRGB128F ? BL_ERROR_INVALID_VALUE : BL_SUCCESS);
      CHECK_RESULT(ctx.set_flatten_tolerance(std::numeric_limits<double>::quiet_NaN()), BL_ERROR_INVALID_VALUE);

      CHECK_RESULT(ctx.restore(), BL_SUCCESS);
      CHECK(ctx.flatten_tolerance() == l.flatten_default, "%g", ctx.flatten_tolerance());
      CHECK(ctx.approximation_options().simplify_tolerance == l.simplify_default, "%g", ctx.approximation_options().simplify_tolerance);

      CHECK_RESULT(ctx.set_flatten_tolerance(0.3), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);
      CHECK_RESULT(ctx.begin(img), BL_SUCCESS);
    }
  }
}

static void test_exact_coverage() {
  printf("Testing coverage that is exactly representable\n");

  // All coordinates are multiplies of 1/4096, so the rasterizer doesn't round them. Area is exact as well if coordinates
  // are multiplies of 1/256, otherwise it can be rounded to a multiply of 1/131072.
  static const double widths[] = { 1.0 / 256.0, 2.0 / 256.0, 0.25, 0.5, 255.0 / 256.0, 1.0 / 4096.0, 77.0 / 4096.0, 4095.0 / 4096.0 };
  const BLFillRule rules[] = { BL_FILL_RULE_NON_ZERO, BL_FILL_RULE_EVEN_ODD };

  for (BLFillRule rule : rules) {
    for (double cw : widths) {
      double epsilon = cw * 256.0 == std::floor(cw * 256.0) ? 0.0 : 1.0 / 131072.0;
      BLImage img = make_image(150, 4);
      BLContext ctx(img);
      CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
      CHECK_RESULT(ctx.set_fill_rule(rule), BL_SUCCESS);

      // Covers `cw` of the first and the last column, which are far from each other, and `cw` of the first row.
      BLPath path;
      path.move_to(10.0 + 1.0 - cw, 2.0 - cw);
      path.line_to(140.0 + cw, 2.0 - cw);
      path.line_to(140.0 + cw, 4.0);
      path.line_to(10.0 + 1.0 - cw, 4.0);
      path.close();
      CHECK_RESULT(ctx.fill_path(path, BLRgba(1.0f, 1.0f, 1.0f, 1.0f)), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);

      for (int y = 0; y < 4; y++) {
        double cy = y == 0 ? 0.0 : y == 1 ? cw : 1.0;
        for (int x = 0; x < 150; x++) {
          double cx = x < 10 || x > 140 ? 0.0 : x == 10 || x == 140 ? cw : 1.0;
          double e = cx * cy;
          CHECK_PIXEL(img, x, y, e, e, e, e, epsilon);
        }
      }
    }
  }

  // Overlapping rectangles, all are paths - the area covered twice is a hole if the fill rule is even-odd, and the area
  // covered three times is filled again.
  for (BLFillRule rule : rules) {
    BLPath path;
    for (int i = 0; i < 3; i++) {
      double o = i * 10.5;
      path.move_to(2.0 + o, 2.0);
      path.line_to(80.0 - o, 2.0);
      path.line_to(80.0 - o, 10.0);
      path.line_to(2.0 + o, 10.0);
      path.close();
    }

    BLImage img = make_image(83, 12);
    BLContext ctx(img);
    CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
    CHECK_RESULT(ctx.set_fill_rule(rule), BL_SUCCESS);
    CHECK_RESULT(ctx.fill_path(path, BLRgba(1.0f, 1.0f, 1.0f, 1.0f)), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);

    bool even_odd = rule == BL_FILL_RULE_EVEN_ODD;
    CHECK_PIXEL(img,  0, 5, 0.0, 0.0, 0.0, 0.0, 0.0);
    CHECK_PIXEL(img,  5, 5, 1.0, 1.0, 1.0, 1.0, 0.0);
    CHECK_PIXEL(img, 12, 5, even_odd ? 0.5 : 1.0, even_odd ? 0.5 : 1.0, even_odd ? 0.5 : 1.0, even_odd ? 0.5 : 1.0, 0.0);
    CHECK_PIXEL(img, 17, 5, even_odd ? 0.0 : 1.0, even_odd ? 0.0 : 1.0, even_odd ? 0.0 : 1.0, even_odd ? 0.0 : 1.0, 0.0);
    CHECK_PIXEL(img, 40, 5, 1.0, 1.0, 1.0, 1.0, 0.0);
    CHECK_PIXEL(img, 81, 5, 0.0, 0.0, 0.0, 0.0, 0.0);
  }
}

// Tests rectangles that have fractional coordinates, which are not rendered by the rasterizer.
static void test_fractional_rects() {
  printf("Testing coverage of fractional rectangles\n");

  constexpr int kW = 150;
  constexpr int kH = 20;
  constexpr int kScale = 4096;
  static const double alphas[] = { 1.0, 0.7, 1.0 / 512.0 };

  BLRandom rnd(0x4321);
  const BLRgba color(4.0f, 0.5f, -0.25f, 1.0f);

  for (int n = 0; n < 1500; n++) {
    // Small rectangles are important, because edges can share the same pixel. Coordinates are multiplies of 1/4096.
    int max_w = n % 3 == 0 ? kScale * 2 : kW * kScale;
    int max_h = n % 5 <= 1 ? kScale * 2 : kH * kScale;
    int x0 = int(rnd.next_uint32() % unsigned(kW * kScale - 1));
    int y0 = int(rnd.next_uint32() % unsigned(kH * kScale - 1));
    int x1 = std::min(x0 + 1 + int(rnd.next_uint32() % unsigned(max_w)), kW * kScale);
    int y1 = std::min(y0 + 1 + int(rnd.next_uint32() % unsigned(max_h)), kH * kScale);

    // Only some edges are fractional.
    if (n & 0x10) x0 &= ~(kScale - 1);
    if (n & 0x20) x1 = (x1 + kScale - 1) & ~(kScale - 1);
    if (n & 0x40) y0 &= ~(kScale - 1);
    if (n & 0x80) y1 = (y1 + kScale - 1) & ~(kScale - 1);

    double rx0 = double(x0) / kScale, rx1 = double(x1) / kScale;
    double ry0 = double(y0) / kScale, ry1 = double(y1) / kScale;
    BLRect rect(rx0, ry0, rx1 - rx0, ry1 - ry0);
    double alpha = alphas[n % 3];
    bool src_copy = (n & 4) != 0;

    BLImage img = make_image(kW, kH);
    BLContext ctx(img);
    CHECK_RESULT(ctx.fill_all(BLRgba(1.0f, 1.0f, 1.0f, 1.0f)), BL_SUCCESS);
    CHECK_RESULT(ctx.set_comp_op(src_copy ? BL_COMP_OP_SRC_COPY : BL_COMP_OP_SRC_OVER), BL_SUCCESS);
    CHECK_RESULT(ctx.set_global_alpha(alpha), BL_SUCCESS);

    // A fractional clip must provide the same result as a fractional rectangle.
    if (n & 8) {
      CHECK_RESULT(ctx.clip_to_rect(rect), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(color), BL_SUCCESS);
    }
    else {
      CHECK_RESULT(ctx.fill_rect(rect, color), BL_SUCCESS);
    }
    CHECK_RESULT(ctx.end(), BL_SUCCESS);

    double max_error = 0.0;
    for (int y = 0; y < kH; y++) {
      double cy = std::max(std::min(y + 1.0, ry1) - std::max(double(y), ry0), 0.0);
      for (int x = 0; x < kW; x++) {
        double cx = std::max(std::min(x + 1.0, rx1) - std::max(double(x), rx0), 0.0);
        double m = cx * cy * alpha;
        Pixel p = pixel_at(img, x, y);

        max_error = std::max(max_error, std::abs(double(p.r) - (4.0 * m + 1.0 - m)));
        max_error = std::max(max_error, std::abs(double(p.g) - (0.5 * m + 1.0 - m)));
        max_error = std::max(max_error, std::abs(double(p.b) - (-0.25 * m + 1.0 - m)));
        max_error = std::max(max_error, std::abs(double(p.a) - 1.0));
      }
    }
    CHECK(max_error <= 5e-7, "n=%d rect=[%g %g %g %g] error=%g", n, rect.x, rect.y, rect.w, rect.h, max_error);
  }
}

// Float Tests - Images
// ====================

static const BLFormat image_formats[] = { BL_FORMAT_PRGB128F, BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 };

// Creates an image that has random pixels. Floating point pixels are not limited to [0, 1] range and some of them have a
// zero alpha, but non-zero color. Bytes of XRGB32 pixels that are not used are random as well.
static BLImage make_random_image(int w, int h, BLFormat format, uint64_t seed) {
  BLImage img = make_image(w, h, format);
  BLImageData data;
  CHECK_RESULT(img.make_mutable(&data), BL_SUCCESS);

  BLRandom rnd(seed);
  for (int y = 0; y < h; y++) {
    uint8_t* line = static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride;
    for (int x = 0; x < w; x++) {
      uint32_t v = rnd.next_uint32();
      if (format == BL_FORMAT_PRGB128F) {
        Pixel p;
        p.r = float(rnd.next_double() * 5.0 - 1.0);
        p.g = float(rnd.next_double());
        p.b = float(rnd.next_double());
        p.a = v % 8u == 0 ? 0.0f : v % 8u == 1 ? 1.0f : float(rnd.next_double());
        memcpy(line + size_t(x) * 16u, &p, 16);
      }
      else if (format == BL_FORMAT_A8) {
        line[x] = uint8_t(v >> 24);
      }
      else {
        // Color must not be greater than alpha.
        uint32_t a = v >> 24;
        if (format == BL_FORMAT_PRGB32)
          v = (a << 24) | ((((v >> 16) & 0xFFu) * a / 255u) << 16) | ((((v >> 8) & 0xFFu) * a / 255u) << 8) | ((v & 0xFFu) * a / 255u);
        memcpy(line + size_t(x) * 4u, &v, 4);
      }
    }
  }
  return img;
}

// Returns a pixel of an image having any format.
static Pixel source_pixel_at(const BLImage& img, int x, int y) {
  BLImageData data;
  img.get_data(&data);
  const uint8_t* line = static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride;

  if (img.format() == BL_FORMAT_PRGB128F)
    return pixel_at(img, x, y);

  if (img.format() == BL_FORMAT_A8) {
    float a = float(line[x]) / 255.0f;
    return Pixel{a, a, a, a};
  }

  uint32_t v;
  memcpy(&v, line + size_t(x) * 4u, 4);
  float a = img.format() == BL_FORMAT_XRGB32 ? 1.0f : float(v >> 24) / 255.0f;
  return Pixel{float((v >> 16) & 0xFFu) / 255.0f, float((v >> 8) & 0xFFu) / 255.0f, float(v & 0xFFu) / 255.0f, a};
}

static void test_image_blit() {
  printf("Testing images that are not transformed\n");

  constexpr int kW = 150;
  constexpr int kH = 40;

  struct Case { BLPointI origin; BLRectI area; };
  static const Case cases[] = {
    { BLPointI(  0,  0), BLRectI( 0,  0, 150, 40) },
    { BLPointI(  5,  3), BLRectI( 0,  0, 100, 30) },
    { BLPointI(-13, -7), BLRectI( 0,  0, 150, 40) },
    { BLPointI(100, 20), BLRectI( 9,  8, 141, 32) },
    { BLPointI(-20, 10), BLRectI(30,  5,  90, 21) }
  };

  for (BLFormat format : image_formats) {
    BLImage src = make_random_image(kW, kH, format, uint64_t(format) + 10u);

    for (const Case& c : cases) {
      // Blit with integer and floating point coordinates, scaled blit that doesn't scale, and patterns.
      for (int mode = 0; mode < 6; mode++) {
        for (int src_over = 0; src_over < 2; src_over++) {
          BLImage img = make_image(kW, kH);
          BLContext ctx(img);
          CHECK_RESULT(ctx.set_comp_op(src_over ? BL_COMP_OP_SRC_OVER : BL_COMP_OP_SRC_COPY), BL_SUCCESS);

          BLRectI dst(c.origin.x, c.origin.y, c.area.w, c.area.h);
          BLPattern pattern(src, c.area, BL_EXTEND_MODE_PAD);
          CHECK_RESULT(pattern.translate(c.origin.x, c.origin.y), BL_SUCCESS);

          BLResult result = BL_SUCCESS;
          switch (mode) {
            case 0: result = ctx.blit_image(c.origin, src, c.area); break;
            case 1: result = ctx.blit_image(BLPoint(c.origin), src, c.area); break;
            case 2: result = ctx.blit_image(dst, src, c.area); break;
            case 3: result = ctx.fill_rect(dst, pattern); break;
            case 4: {
              // The final translation is an integer, but only if rounding errors are ignored.
              CHECK_RESULT(ctx.translate(0.1, 0.7), BL_SUCCESS);
              CHECK_RESULT(ctx.scale(0.3, 0.3), BL_SUCCESS);
              CHECK_RESULT(ctx.scale(1.0 / 0.3, 1.0 / 0.3), BL_SUCCESS);
              CHECK_RESULT(ctx.translate(-0.1, -0.7), BL_SUCCESS);
              CHECK_RESULT(ctx.set_fill_style(pattern), BL_SUCCESS);
              CHECK_RESULT(ctx.reset_transform(), BL_SUCCESS);
              result = ctx.fill_rect(dst);
              break;
            }
            default: {
              CHECK_RESULT(ctx.set_fill_style(pattern), BL_SUCCESS);
              result = ctx.fill_rect(dst);
              break;
            }
          }
          CHECK_RESULT(result, BL_SUCCESS);
          CHECK_RESULT(ctx.end(), BL_SUCCESS);

          size_t mismatches = 0;
          for (int y = 0; y < kH; y++) {
            for (int x = 0; x < kW; x++) {
              int sx = x - dst.x;
              int sy = y - dst.y;
              Pixel expected {};
              if (sx >= 0 && sy >= 0 && sx < dst.w && sy < dst.h)
                expected = source_pixel_at(src, c.area.x + sx, c.area.y + sy);
              Pixel p = pixel_at(img, x, y);
              mismatches += memcmp(&p, &expected, sizeof(Pixel)) != 0;
            }
          }
          CHECK(mismatches == 0, "format=%d mode=%d src_over=%d - %zu pixels are wrong", int(format), mode, src_over, mismatches);
        }
      }
    }
  }
}

// Applies an extend mode to a pixel index.
static int extend_index(double i, int size, BLExtendMode mode) {
  if (mode == BL_EXTEND_MODE_PAD)
    return int(std::min(std::max(i, 0.0), size - 1.0));

  double period = mode == BL_EXTEND_MODE_REFLECT ? size * 2.0 : double(size);
  int v = int(i - std::floor(i / period) * period);
  return v < size ? v : size * 2 - 1 - v;
}

struct ExtendXY { BLExtendMode mode, x, y; };

static const ExtendXY extend_modes[] = {
  { BL_EXTEND_MODE_PAD                 , BL_EXTEND_MODE_PAD    , BL_EXTEND_MODE_PAD     },
  { BL_EXTEND_MODE_REPEAT              , BL_EXTEND_MODE_REPEAT , BL_EXTEND_MODE_REPEAT  },
  { BL_EXTEND_MODE_REFLECT             , BL_EXTEND_MODE_REFLECT, BL_EXTEND_MODE_REFLECT },
  { BL_EXTEND_MODE_PAD_X_REPEAT_Y      , BL_EXTEND_MODE_PAD    , BL_EXTEND_MODE_REPEAT  },
  { BL_EXTEND_MODE_PAD_X_REFLECT_Y     , BL_EXTEND_MODE_PAD    , BL_EXTEND_MODE_REFLECT },
  { BL_EXTEND_MODE_REPEAT_X_PAD_Y      , BL_EXTEND_MODE_REPEAT , BL_EXTEND_MODE_PAD     },
  { BL_EXTEND_MODE_REPEAT_X_REFLECT_Y  , BL_EXTEND_MODE_REPEAT , BL_EXTEND_MODE_REFLECT },
  { BL_EXTEND_MODE_REFLECT_X_PAD_Y     , BL_EXTEND_MODE_REFLECT, BL_EXTEND_MODE_PAD     },
  { BL_EXTEND_MODE_REFLECT_X_REPEAT_Y  , BL_EXTEND_MODE_REFLECT, BL_EXTEND_MODE_REPEAT  }
};

// Compares pixels in `box` with an image `area` transformed by `m`, which is calculated in double precision. Returns the
// greatest error, pixels that use nearest filter and are too close to a boundary of two source pixels are ignored.
static double compare_with_transformed_image(const BLImage& img, const BLBoxI& box, const BLImage& src, const BLRectI& area, const BLMatrix2D& m, const ExtendXY& extend, bool nearest) {
  double det = m.m00 * m.m11 - m.m01 * m.m10;
  double max_error = 0.0;

  for (int y = box.y0; y < box.y1; y++) {
    for (int x = box.x0; x < box.x1; x++) {
      double dx = x + 0.5 - m.m20;
      double dy = y + 0.5 - m.m21;
      double sx = (dx * m.m11 - dy * m.m10) / det;
      double sy = (dy * m.m00 - dx * m.m01) / det;

      double expected[4] {};
      if (nearest) {
        if (std::abs(sx - std::floor(sx + 0.5)) < 1e-6 || std::abs(sy - std::floor(sy + 0.5)) < 1e-6)
          continue;
        Pixel p = source_pixel_at(src, area.x + extend_index(std::floor(sx), area.w, extend.x), area.y + extend_index(std::floor(sy), area.h, extend.y));
        expected[0] = double(p.r);
        expected[1] = double(p.g);
        expected[2] = double(p.b);
        expected[3] = double(p.a);
      }
      else {
        double fx = std::floor(sx - 0.5);
        double fy = std::floor(sy - 0.5);
        double wx = sx - 0.5 - fx;
        double wy = sy - 0.5 - fy;
        for (int i = 0; i < 4; i++) {
          double weight = (i & 1 ? wx : 1.0 - wx) * (i & 2 ? wy : 1.0 - wy);
          Pixel p = source_pixel_at(src, area.x + extend_index(fx + (i & 1), area.w, extend.x), area.y + extend_index(fy + (i >> 1), area.h, extend.y));
          expected[0] += double(p.r) * weight;
          expected[1] += double(p.g) * weight;
          expected[2] += double(p.b) * weight;
          expected[3] += double(p.a) * weight;
        }
      }

      Pixel p = pixel_at(img, x, y);
      max_error = std::max(max_error, std::abs(double(p.r) - expected[0]));
      max_error = std::max(max_error, std::abs(double(p.g) - expected[1]));
      max_error = std::max(max_error, std::abs(double(p.b) - expected[2]));
      max_error = std::max(max_error, std::abs(double(p.a) - expected[3]));
    }
  }
  return max_error;
}

static BLMatrix2D random_pattern_transform(BLRandom& rnd, int kind) {
  auto rand = [&](double lo, double hi) { return lo + rnd.next_double() * (hi - lo); };
  double tx = rand(-200.0, 200.0);
  double ty = rand(-200.0, 200.0);
  double sx = rand(0.05, 6.0);
  double sy = rand(0.05, 6.0);

  BLMatrix2D m = BLMatrix2D::make_translation(tx, ty);
  switch (kind % 6) {
    case 0: m = BLMatrix2D::make_translation(std::floor(tx), std::floor(ty)); break;
    case 1: break;
    case 2: m.scale(sx, sy); break;
    case 3: m.scale(-sx, kind & 1 ? sy : -sy); break;
    case 4: m.rotate(rand(-4.0, 4.0)); m.scale(sx, sy); break;
    default: m.rotate(rand(-4.0, 4.0)); m.skew(rand(-1.0, 1.0), 0.2); m.scale(sx, -sy); break;
  }
  return m;
}

static void test_image_transform() {
  printf("Testing transformed images against double precision\n");

  constexpr int kW = 130;
  constexpr int kH = 60;

  BLRandom rnd(0x9876);
  double max_pattern_error = 0.0;
  double max_blit_error = 0.0;

  for (int n = 0; n < 1296; n++) {
    const ExtendXY& extend = extend_modes[n % 9];
    int kind = (n / 9) % 6;
    BLFormat format = image_formats[(n / 54) % 4];
    bool nearest = (n / 216) & 1;

    // Images that have a single row or column are special.
    int w = n % 11 == 0 ? 1 : 1 + int(rnd.next_uint32() % 60u);
    int h = n % 13 == 0 ? 1 : 1 + int(rnd.next_uint32() % 60u);
    BLImage src = make_random_image(w, h, format, uint64_t(n));

    BLRectI area(0, 0, w, h);
    if (n & 1) {
      area.x = int(rnd.next_uint32() % unsigned(w));
      area.y = int(rnd.next_uint32() % unsigned(h));
      area.w = 1 + int(rnd.next_uint32() % unsigned(w - area.x));
      area.h = 1 + int(rnd.next_uint32() % unsigned(h - area.y));
    }

    BLMatrix2D m = random_pattern_transform(rnd, kind);
    BLImage img = make_image(kW, kH);
    BLContext ctx(img);
    CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_COPY), BL_SUCCESS);
    CHECK_RESULT(ctx.set_pattern_quality(nearest ? BL_PATTERN_QUALITY_NEAREST : BL_PATTERN_QUALITY_BILINEAR), BL_SUCCESS);

    BLPattern pattern(src, area, extend.mode, m);
    if (n & 2) {
      CHECK_RESULT(ctx.fill_all(pattern), BL_SUCCESS);
    }
    else {
      // Pattern transformation is combined with the transformation of the rendering context.
      BLMatrix2D translation = BLMatrix2D::make_translation(-3.25, 7.5);
      CHECK_RESULT(pattern.post_transform(translation), BL_SUCCESS);
      CHECK_RESULT(ctx.translate(3.25, -7.5), BL_SUCCESS);
      CHECK_RESULT(ctx.set_fill_style(pattern), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
    }
    CHECK_RESULT(ctx.flush(BL_CONTEXT_FLUSH_SYNC), BL_SUCCESS);

    double error = compare_with_transformed_image(img, BLBoxI(0, 0, kW, kH), src, area, m, extend, nearest);
    max_pattern_error = std::max(max_pattern_error, error);
    CHECK(error <= (nearest ? 0.0 : 1e-5), "pattern n=%d format=%d nearest=%d extend=%d kind=%d error=%g", n, int(format), nearest, int(extend.mode), kind, error);

    // Blits always use PAD - pixels at edges are only partially covered, so only compare what is inside of a clip box.
    if (extend.mode == BL_EXTEND_MODE_PAD) {
      m = BLMatrix2D::make_translation(rnd.next_double() * -5.0, rnd.next_double() * -5.0);
      if (kind >= 2)
        m.scale((kW + 10.0) / area.w, (kH + 10.0) / area.h);

      BLBoxI box(3, 3, std::min(kW, int(m.m20 + area.w * m.m00) - 1), std::min(kH, int(m.m21 + area.h * m.m11) - 1));
      if (box.x0 < box.x1 && box.y0 < box.y1) {
        CHECK_RESULT(ctx.reset_transform(), BL_SUCCESS);
        CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
        CHECK_RESULT(ctx.clip_to_rect(BLRectI(box.x0, box.y0, box.x1 - box.x0, box.y1 - box.y0)), BL_SUCCESS);
        if (kind >= 4) {
          CHECK_RESULT(ctx.set_transform(m), BL_SUCCESS);
          CHECK_RESULT(ctx.blit_image(BLPoint(0.0, 0.0), src, area), BL_SUCCESS);
        }
        else {
          CHECK_RESULT(ctx.blit_image(BLRect(m.m20, m.m21, area.w * m.m00, area.h * m.m11), src, area), BL_SUCCESS);
        }
        CHECK_RESULT(ctx.flush(BL_CONTEXT_FLUSH_SYNC), BL_SUCCESS);

        error = compare_with_transformed_image(img, box, src, area, m, extend, nearest);
        max_blit_error = std::max(max_blit_error, error);
        CHECK(error <= (nearest ? 0.0 : 1e-5), "blit n=%d format=%d nearest=%d kind=%d error=%g", n, int(format), nearest, kind, error);
      }
    }
  }
  printf("  max error: patterns %g, blits %g\n", max_pattern_error, max_blit_error);
}

// Tests translations that are very close to whole pixels.
static void test_image_subpixel_translation() {
  printf("Testing subpixel translation of images\n");

  constexpr int kSize = 40;
  const ExtendXY& pad = extend_modes[0];
  BLImage src = make_random_image(kSize, kSize, BL_FORMAT_PRGB128F, 5);
  BLRectI area(0, 0, kSize, kSize);

  // Translation that is smaller than the precision of the rasterizer (1/4096) must not be ignored.
  static const double offsets[] = { 0.001, 0.003, 0.5, 0.999, -0.001, 1e-5 };
  for (double offset : offsets) {
    BLImage img = make_image(kSize, kSize);
    BLContext ctx(img);
    CHECK_RESULT(ctx.blit_image(BLPoint(offset, 2.0 + offset), src), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);

    double error = compare_with_transformed_image(img, BLBoxI(2, 4, kSize - 2, kSize - 2), src, area, BLMatrix2D::make_translation(offset, 2.0 + offset), pad, false);
    CHECK(error <= 1e-5, "offset=%g error=%g", offset, error);
  }

  // Rounding errors of the transformation matrix must be ignored, so the output is still exact.
  for (int mode = 0; mode < 2; mode++) {
    BLImage img = make_image(kSize, kSize);
    BLContext ctx(img);
    for (int i = 0; i < 10; i++)
      CHECK_RESULT(ctx.translate(0.1, 0.1), BL_SUCCESS);
    CHECK(ctx.user_transform().m20 != 1.0, "translation is exact, so there is nothing to test");

    if (mode)
      CHECK_RESULT(ctx.blit_image(BLPoint(0.0, 0.0), src), BL_SUCCESS);
    else
      CHECK_RESULT(ctx.fill_all(BLPattern(src)), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);

    size_t mismatches = 0;
    for (int y = 2; y < kSize; y++) {
      for (int x = 2; x < kSize; x++) {
        Pixel a = pixel_at(img, x, y);
        Pixel b = pixel_at(src, x - 1, y - 1);
        mismatches += memcmp(&a, &b, sizeof(Pixel)) != 0;
      }
    }
    CHECK(mismatches == 0, "mode=%d - %zu pixels are wrong", mode, mismatches);
  }

  // Samples of an image, which is downscaled by an even number, are exactly between two pixels. Rounding errors must not
  // change which one is selected by the nearest filter.
  BLImage wide = make_random_image(1200, 1, BL_FORMAT_PRGB128F, 6);
  for (int scale = 2; scale <= 40; scale += 2) {
    for (int translation = 0; translation < 5; translation++) {
      BLImage img = make_image(30, 1);
      BLContext ctx(img);
      CHECK_RESULT(ctx.set_pattern_quality(BL_PATTERN_QUALITY_NEAREST), BL_SUCCESS);
      for (int i = 0; i < translation * 10; i++)
        CHECK_RESULT(ctx.translate(0.1, 0.0), BL_SUCCESS);
      CHECK_RESULT(ctx.scale(1.0 / scale, 1.0), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(BLPattern(wide)), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);

      size_t mismatches = 0;
      for (int x = translation; x < 30; x++) {
        Pixel a = pixel_at(img, x, 0);
        Pixel b = pixel_at(wide, (x - translation) * scale + scale / 2, 0);
        mismatches += memcmp(&a, &b, sizeof(Pixel)) != 0;
      }
      CHECK(mismatches == 0, "scale=1/%d translation=%d - %zu pixels are wrong", scale, translation, mismatches);
    }
  }

  // A pixel that is not finite must not affect pixels that don't use it.
  {
    BLImage inf_src = make_image(kSize, kSize);
    BLImageData data;
    CHECK_RESULT(inf_src.make_mutable(&data), BL_SUCCESS);
    Pixel p { std::numeric_limits<float>::infinity(), 0.0f, 0.0f, 1.0f };
    memcpy(static_cast<uint8_t*>(data.pixel_data) + 10 * data.stride + 10 * sizeof(Pixel), &p, sizeof(Pixel));

    BLImage img = make_image(kSize, kSize);
    BLContext ctx(img);
    CHECK_RESULT(ctx.blit_image(BLPoint(0.0, 0.5), inf_src), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);

    size_t affected = 0;
    for (int y = 0; y < kSize; y++)
      for (int x = 0; x < kSize; x++)
        affected += !std::isfinite(pixel_at(img, x, y).r);
    CHECK(affected == 2, "%zu pixels are not finite", affected);
  }
}

// Tests that images are placed the same way as in an 8-bit rendering context.
static void test_image_geometry() {
  printf("Testing geometry of images against an 8-bit rendering context\n");

  constexpr int kW = 130;
  constexpr int kH = 60;

  // Neighboring pixels of this image are similar so quantized weights of the 8-bit context are not important.
  BLImage smooth = make_image(40, 30, BL_FORMAT_PRGB32);
  BLImageData data;
  CHECK_RESULT(smooth.make_mutable(&data), BL_SUCCESS);
  for (int y = 0; y < 30; y++) {
    for (int x = 0; x < 40; x++) {
      uint32_t p = 0xFF000000u | (uint32_t(x * 6) << 16) | (uint32_t(y * 8) << 8) | uint32_t(x * 2 + y * 3);
      memcpy(static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride + size_t(x) * 4u, &p, 4);
    }
  }

  BLRandom rnd(0x5555);
  int max_diff = 0;

  for (int n = 0; n < 540; n++) {
    const ExtendXY& extend = extend_modes[n % 9];
    int kind = (n / 9) % 6;

    // Half of a pixel is rounded the same way if the pattern is only translated.
    BLMatrix2D m = random_pattern_transform(rnd, kind);
    bool nearest = kind == 0 || (n / 54) % 3 == 0;
    if (kind == 1 && nearest)
      m = BLMatrix2D::make_translation(std::floor(m.m20) + 0.25 * (n & 3), std::floor(m.m21) + 0.25 * ((n >> 2) & 3));

    BLImage out[2];
    for (int i = 0; i < 2; i++) {
      out[i] = make_image(kW, kH, i ? BL_FORMAT_PRGB128F : BL_FORMAT_PRGB32);
      BLContextCreateInfo create_info {};
      create_info.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;

      BLContext ctx(out[i], create_info);
      CHECK_RESULT(ctx.set_pattern_quality(nearest ? BL_PATTERN_QUALITY_NEAREST : BL_PATTERN_QUALITY_BILINEAR), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(BLPattern(smooth, extend.mode, m)), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);
    }
    CHECK_RESULT(out[1].convert(BL_FORMAT_PRGB32), BL_SUCCESS);

    BLImageData ad, bd;
    out[0].get_data(&ad);
    out[1].get_data(&bd);

    int diff = 0;
    size_t different_pixels = 0;
    for (int y = 0; y < kH; y++) {
      const uint8_t* ap = static_cast<const uint8_t*>(ad.pixel_data) + y * ad.stride;
      const uint8_t* bp = static_cast<const uint8_t*>(bd.pixel_data) + y * bd.stride;
      for (int x = 0; x < kW; x++) {
        int pixel_diff = 0;
        for (int i = 0; i < 4; i++)
          pixel_diff = std::max(pixel_diff, std::abs(int(ap[x * 4 + i]) - int(bp[x * 4 + i])));
        different_pixels += pixel_diff != 0;
        diff = std::max(diff, pixel_diff);
      }
    }

    if (nearest && kind <= 1) {
      CHECK(diff == 0, "n=%d extend=%d kind=%d differs by %d", n, int(extend.mode), kind, diff);
    }
    else if (nearest) {
      // The 8-bit context uses fixed point, so it can pick a different pixel if the position is close to a boundary.
      CHECK(different_pixels <= 4, "n=%d extend=%d kind=%d - %zu pixels differ", n, int(extend.mode), kind, different_pixels);
    }
    else {
      max_diff = std::max(max_diff, diff);
      CHECK(diff <= 3, "n=%d extend=%d kind=%d differs by %d", n, int(extend.mode), kind, diff);
    }
  }
  printf("  max difference of bilinear filter: %d\n", max_diff);
}

// Tests patterns combined with masks and coverage.
static void test_image_coverage() {
  printf("Testing images with coverage, masks, and alpha\n");

  constexpr int kSize = 100;
  BLImage src = make_random_image(kSize, kSize, BL_FORMAT_PRGB128F, 77);
  BLPattern pattern(src);

  BLImage mask = make_image(kSize, kSize, BL_FORMAT_A8);
  {
    BLContext ctx(mask);
    CHECK_RESULT(ctx.fill_circle(50.0, 50.0, 47.3, BLRgba32(0xB4FFFFFFu)), BL_SUCCESS);
  }

  for (int mode = 0; mode < 4; mode++) {
    for (int src_copy = 0; src_copy < 2; src_copy++) {
      // The first image contains coverage and the second one the pattern.
      BLImage out[2] = { make_image(kSize, kSize), make_image(kSize, kSize) };
      BLRgba white(1.0f, 1.0f, 1.0f, 1.0f);

      for (int i = 0; i < 2; i++) {
        BLContext ctx(out[i]);
        if (i)
          CHECK_RESULT(ctx.set_fill_style(pattern), BL_SUCCESS);
        else
          CHECK_RESULT(ctx.set_fill_style(white), BL_SUCCESS);
        CHECK_RESULT(ctx.set_comp_op(src_copy ? BL_COMP_OP_SRC_COPY : BL_COMP_OP_SRC_OVER), BL_SUCCESS);
        CHECK_RESULT(ctx.set_global_alpha(0.7), BL_SUCCESS);
        CHECK_RESULT(ctx.set_fill_alpha(0.9), BL_SUCCESS);

        switch (mode) {
          case 0: CHECK_RESULT(ctx.fill_rect(BLRectI(5, 5, 80, 80)), BL_SUCCESS); break;
          case 1: CHECK_RESULT(ctx.fill_rect(BLRect(5.3, 5.6, 80.7, 80.1)), BL_SUCCESS); break;
          case 2: CHECK_RESULT(ctx.fill_triangle(1.3, 2.0, 97.0, 40.0, 20.0, 95.0), BL_SUCCESS); break;
          default: CHECK_RESULT(ctx.fill_mask(BLPointI(0, 0), mask), BL_SUCCESS); break;
        }
        CHECK_RESULT(ctx.end(), BL_SUCCESS);
      }

      double max_error = 0.0;
      for (int y = 0; y < kSize; y++) {
        for (int x = 0; x < kSize; x++) {
          double m = double(pixel_at(out[0], x, y).a);
          Pixel s = pixel_at(src, x, y);
          Pixel p = pixel_at(out[1], x, y);
          max_error = std::max(max_error, std::abs(double(p.r) - double(s.r) * m));
          max_error = std::max(max_error, std::abs(double(p.g) - double(s.g) * m));
          max_error = std::max(max_error, std::abs(double(p.b) - double(s.b) * m));
          max_error = std::max(max_error, std::abs(double(p.a) - double(s.a) * m));
        }
      }
      CHECK(max_error <= 1e-6, "mode=%d src_copy=%d error=%g", mode, src_copy, max_error);
    }
  }
}

// Float Tests - Gradients
// =======================

static constexpr double kPI = 3.14159265358979323846;

static BLGradientStop make_stop(double offset, double r, double g, double b, double a) {
  auto cvt = [](double v) { return uint32_t(v * 65535.0 + 0.5); };
  return BLGradientStop(offset, BLRgba64(cvt(r), cvt(g), cvt(b), cvt(a)));
}

// Creates a random gradient of the given type that is visible in an image of size [w, h].
//
// If `hdr` is true about two thirds of its stops are floating point colors, which can be outside of [0, 1] range.
static BLGradient make_random_gradient(BLRandom& rnd, BLGradientType type, BLExtendMode extend_mode, int w, int h, bool hdr = false) {
  auto rand = [&](double lo, double hi) { return lo + rnd.next_double() * (hi - lo); };

  BLGradient gradient;
  double x0 = rand(0.0, w);
  double y0 = rand(0.0, h);

  switch (type) {
    case BL_GRADIENT_TYPE_LINEAR:
      gradient.create(BLLinearGradientValues(x0, y0, rand(0.0, w), rand(0.0, h)), extend_mode);
      break;

    case BL_GRADIENT_TYPE_RADIAL: {
      // The focal point can be outside of the outer circle and the focal circle can be greater than the outer one.
      double r0 = rand(1.0, h);
      double angle = rand(0.0, 7.0);
      double distance = rand(0.0, 1.3) * r0;
      double r1 = rnd.next_uint32() & 1u ? 0.0 : rand(0.0, 1.3) * r0;
      gradient.create(BLRadialGradientValues(x0, y0, x0 + std::cos(angle) * distance, y0 + std::sin(angle) * distance, r0, r1), extend_mode);
      break;
    }

    default:
      gradient.create(BLConicGradientValues(x0, y0, rand(-10.0, 10.0), rnd.next_uint32() & 1u ? 1.0 : rand(0.2, 5.0)), extend_mode);
      break;
  }

  // Every third stop has the same offset as the previous one, some gradients neither start at 0 nor end at 1.
  size_t count = 1u + rnd.next_uint32() % 7u;
  bool opaque = (rnd.next_uint32() & 1u) != 0;
  double offset = rnd.next_uint32() & 1u ? 0.0 : rand(0.0, 0.3);
  for (size_t i = 0; i < count; i++) {
    BLGradientStop stop = make_stop(offset, rnd.next_double(), rnd.next_double(), rnd.next_double(), opaque ? 1.0 : rnd.next_double());
    if (hdr && rnd.next_uint32() % 3u) {
      BLRgba rgba(4.0f, 0.5f, -0.2f, 1.0f);
      if (rnd.next_uint32() & 1u)
        rgba.reset(float(rand(-2.0, 8.0)), float(rand(-2.0, 8.0)), float(rand(-0.1, 1.1)), opaque ? 1.0f : float(rand(-0.1, 1.1)));
      CHECK_RESULT(gradient.add_stop(offset, rgba), BL_SUCCESS);
    }
    else {
      CHECK_RESULT(gradient.add_stop(stop.offset, stop.rgba), BL_SUCCESS);
    }
    if (i % 3 != 1)
      offset = std::min(offset + rand(0.05, 0.5), 1.0);
  }
  return gradient;
}

// Returns a premultiplied color of a gradient at `t` after an extend mode is applied.
static void expected_gradient_color(double out[4], const BLGradient& gradient, double t, BLExtendMode extend_mode) {
  if (extend_mode == BL_EXTEND_MODE_REPEAT)
    t -= std::floor(t);
  else if (extend_mode == BL_EXTEND_MODE_REFLECT)
    t = std::abs(t - 2.0 * std::floor(t / 2.0 + 0.5));

  const BLGradientStop* stops = gradient.stops();
  size_t count = gradient.size();

  BLRgba a = gradient.stop_rgba_at(0);
  BLRgba b = a;
  double w = 0.0;

  for (size_t i = 0; i < count; i++) {
    if (t < stops[i].offset) {
      if (i) {
        b = gradient.stop_rgba_at(i);
        w = (t - stops[i - 1].offset) / (stops[i].offset - stops[i - 1].offset);
      }
      break;
    }
    a = gradient.stop_rgba_at(i);
    b = a;
  }

  auto mix = [&](float x, float y) { return double(x) * (1.0 - w) + double(y) * w; };
  out[3] = mix(a.a, b.a);
  out[0] = mix(a.r, b.r) * out[3];
  out[1] = mix(a.g, b.g) * out[3];
  out[2] = mix(a.b, b.b) * out[3];
}

// Returns an offset of a gradient at [x, y] in user space.
static double expected_gradient_offset(const BLGradient& gradient, double x, double y) {
  switch (gradient.type()) {
    case BL_GRADIENT_TYPE_LINEAR: {
      BLLinearGradientValues v = gradient.linear();
      double dx = v.x1 - v.x0;
      double dy = v.y1 - v.y0;
      return ((x - v.x0) * dx + (y - v.y0) * dy) / (dx * dx + dy * dy);
    }

    case BL_GRADIENT_TYPE_RADIAL: {
      // Solve |p - (focal + t * (center - focal))| = r1 + t * (r0 - r1).
      BLRadialGradientValues v = gradient.radial();
      double qx = x - v.x1, qy = y - v.y1;
      double dx = v.x0 - v.x1, dy = v.y0 - v.y1, dr = v.r0 - v.r1;

      double qa = dx * dx + dy * dy - dr * dr;
      double qb = -2.0 * (qx * dx + qy * dy + v.r1 * dr);
      double qc = qx * qx + qy * qy - v.r1 * v.r1;
      double s = std::sqrt(std::abs(qb * qb - 4.0 * qa * qc));

      double t0 = (-qb - s) / (2.0 * qa);
      double t1 = (-qb + s) / (2.0 * qa);
      double lo = std::min(t0, t1);
      double hi = std::max(t0, t1);
      return v.r1 + hi * dr < 0.0 && v.r1 + lo * dr >= 0.0 ? lo : hi;
    }

    default: {
      BLConicGradientValues v = gradient.conic();
      double t = (std::atan2(y - v.y0, x - v.x0) - v.angle) / (2.0 * kPI);
      return (t - std::floor(t)) * v.repeat;
    }
  }
}

static void test_gradient_ramp() {
  printf("Testing precision of gradients\n");

  constexpr int kW = 4096;
  BLImage img = make_image(kW, 1);
  BLGradient gradient(BLLinearGradientValues(0.0, 0.0, kW, 0.0));
  gradient.add_stop(0.0, BLRgba64(0u, 0u, 0u, 0xFFFFu));
  gradient.add_stop(1.0, BLRgba64(6554u, 6554u, 6554u, 0xFFFFu));

  BLContext ctx(img);
  CHECK_RESULT(ctx.fill_all(gradient), BL_SUCCESS);
  CHECK_RESULT(ctx.end(), BL_SUCCESS);

  int levels = 1;
  double max_error = 0.0;
  for (int x = 0; x < kW; x++) {
    Pixel p = pixel_at(img, x, 0);
    if (x)
      levels += p.r > pixel_at(img, x - 1, 0).r;
    max_error = std::max(max_error, std::abs(double(p.r) - (x + 0.5) / kW * 6554.0 / 65535.0));
  }
  CHECK(levels == kW, "gradient has %d levels", levels);
  CHECK(max_error <= 1e-7, "error=%g", max_error);

  // Colors of these stops are the same if they are converted to 8 bits.
  gradient.reset_stops();
  gradient.add_stop(0.0, BLRgba64(0x8000u, 0x8000u, 0x8000u, 0xFFFFu));
  gradient.add_stop(1.0, BLRgba64(0x80FFu, 0x80FFu, 0x80FFu, 0xFFFFu));
  ctx.begin(img);
  CHECK_RESULT(ctx.set_fill_style(gradient), BL_SUCCESS);
  CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
  CHECK_RESULT(ctx.end(), BL_SUCCESS);
  CHECK(pixel_at(img, kW - 1, 0).r - pixel_at(img, 0, 0).r > 0.0038f, "subtle gradient is a solid color");
}

static void test_gradient_transform(bool hdr) {
  printf("Testing gradients having %s stops against double precision\n", hdr ? "floating point" : "16-bit");

  constexpr int kW = 130;
  constexpr int kH = 60;

  BLRandom rnd(0x1357);
  size_t pixel_count = 0;
  size_t skipped_count[3] {};
  double max_error[3] {};

  for (int n = 0; n < 1800; n++) {
    BLGradientType type = BLGradientType(n % 3);
    BLExtendMode extend_mode = BLExtendMode((n / 3) % 3);
    BLGradient gradient = make_random_gradient(rnd, type, extend_mode, kW, kH, hdr);

    // The final transformation is composed of the transformation of the gradient and of the rendering context.
    BLMatrix2D m = BLMatrix2D::make_identity();
    if ((n / 9) % 4) {
      m.translate(kW * 0.5, kH * 0.5);
      m.rotate(rnd.next_double() * 6.0);
      m.scale(0.3 + rnd.next_double() * 2.0, ((n / 9) & 1 ? -1.0 : 1.0) * (0.3 + rnd.next_double() * 2.0));
      m.skew(rnd.next_double() - 0.5, 0.0);
      m.translate(kW * -0.5, kH * -0.5);
    }

    BLImage img = make_image(kW, kH);
    BLContext ctx(img);
    CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_COPY), BL_SUCCESS);
    if (n & 1) {
      CHECK_RESULT(gradient.set_transform(m), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(gradient), BL_SUCCESS);
    }
    else {
      CHECK_RESULT(ctx.set_transform(m), BL_SUCCESS);
      CHECK_RESULT(ctx.set_fill_style(gradient), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
    }
    CHECK_RESULT(ctx.end(), BL_SUCCESS);

    double det = m.m00 * m.m11 - m.m01 * m.m10;
    double error = 0.0;
    BLExtendMode effective_mode = type == BL_GRADIENT_TYPE_CONIC ? BL_EXTEND_MODE_REPEAT : extend_mode;

    for (int y = 0; y < kH; y++) {
      for (int x = 0; x < kW; x++) {
        double dx = x + 0.5 - m.m20;
        double dy = y + 0.5 - m.m21;
        double t = expected_gradient_offset(gradient, (dx * m.m11 - dy * m.m10) / det, (dy * m.m00 - dx * m.m01) / det);

        // Skip pixels that are too close to a hard stop.
        double expected[3][4];
        double eps = 1e-8 * std::max(1.0, std::abs(t));
        for (int i = 0; i < 3; i++)
          expected_gradient_color(expected[i], gradient, t + eps * (i - 1), effective_mode);

        // The error is relative if the expected value is not in [-1, 1] range.
        double limit[4];
        for (int i = 0; i < 4; i++)
          limit[i] = std::max(1.0, std::abs(expected[1][i]));

        pixel_count++;
        bool skip = false;
        for (int i = 0; i < 4; i++)
          skip |= !(std::abs(expected[0][i] - expected[2][i]) <= 1e-5 * limit[i]);
        if (skip) {
          skipped_count[type]++;
          continue;
        }

        Pixel p = pixel_at(img, x, y);
        error = std::max(error, std::abs(double(p.r) - expected[1][0]) / limit[0]);
        error = std::max(error, std::abs(double(p.g) - expected[1][1]) / limit[1]);
        error = std::max(error, std::abs(double(p.b) - expected[1][2]) / limit[2]);
        error = std::max(error, std::abs(double(p.a) - expected[1][3]) / limit[3]);
      }
    }
    max_error[type] = std::max(max_error[type], error);
    CHECK(error <= 1e-5, "n=%d type=%d extend=%d error=%g", n, int(type), int(extend_mode), error);
  }

  printf("  max error: linear %g, radial %g, conic %g\n", max_error[0], max_error[1], max_error[2]);
  printf("  skipped pixels: linear %zu, radial %zu, conic %zu of %zu\n", skipped_count[0], skipped_count[1], skipped_count[2], pixel_count);

  // Offsets of radial gradients can be very large if the focal point is close to the outer circle or outside of it.
  CHECK(skipped_count[0] < pixel_count / 100000, "%zu pixels were skipped", skipped_count[0]);
  CHECK(skipped_count[1] < pixel_count / 200, "%zu pixels were skipped", skipped_count[1]);
  CHECK(skipped_count[2] < pixel_count / 100000, "%zu pixels were skipped", skipped_count[2]);
}

// Tests that gradients have the same geometry as in an 8-bit rendering context.
//
// NOTE: The 8-bit context is not precise if a radial gradient is rotated, if its radius is small or its focal point is close
// to the outer circle, or if a conic gradient uses non-uniform scaling or repeats a fractional number of times, so these are
// not compared.
static void test_gradient_geometry() {
  printf("Testing geometry of gradients against an 8-bit rendering context\n");

  constexpr int kW = 130;
  constexpr int kH = 100;

  BLRandom rnd(0x2468);
  auto rand = [&](double lo, double hi) { return lo + rnd.next_double() * (hi - lo); };
  int max_diff[3] {};

  for (int n = 0; n < 540; n++) {
    int type = n % 3;
    BLExtendMode extend_mode = BLExtendMode((n / 3) % 3);

    BLGradient gradient;
    double x0 = rand(30.0, 100.0);
    double y0 = rand(30.0, 70.0);
    if (type == 0)
      gradient.create(BLLinearGradientValues(x0, y0, x0 + rand(80.0, 200.0), y0 + rand(-90.0, 90.0)), extend_mode);
    else if (type == 1)
      gradient.create(BLRadialGradientValues(x0, y0, x0 + rand(-30.0, 30.0), y0 + rand(-30.0, 30.0), rand(90.0, 200.0), rand(0.0, 30.0)), extend_mode);
    else
      gradient.create(BLConicGradientValues(x0, y0, rand(-7.0, 7.0), 1.0));

    // Starts and ends with the same color, so there is no discontinuity.
    gradient.add_stop(0.0, BLRgba32(0xFF103050u));
    gradient.add_stop(0.4, BLRgba32(0xFF60A020u));
    gradient.add_stop(1.0, BLRgba32(0xFF103050u));

    BLImage out[2];
    for (int i = 0; i < 2; i++) {
      out[i] = make_image(kW, kH, i ? BL_FORMAT_PRGB128F : BL_FORMAT_PRGB32);
      BLContextCreateInfo create_info {};
      create_info.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;

      BLContext ctx(out[i], create_info);
      if ((n & 1) && type != 1)
        CHECK_RESULT(ctx.rotate(0.01 * n, 65.0, 50.0), BL_SUCCESS);
      if (n & 2)
        CHECK_RESULT(ctx.scale(1.5), BL_SUCCESS);
      CHECK_RESULT(ctx.set_fill_style(gradient), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);
    }
    CHECK_RESULT(out[1].convert(BL_FORMAT_PRGB32), BL_SUCCESS);

    BLImageData ad, bd;
    out[0].get_data(&ad);
    out[1].get_data(&bd);

    int diff = 0;
    for (int y = 0; y < kH; y++) {
      const uint8_t* ap = static_cast<const uint8_t*>(ad.pixel_data) + y * ad.stride;
      const uint8_t* bp = static_cast<const uint8_t*>(bd.pixel_data) + y * bd.stride;
      for (int x = 0; x < kW * 4; x++)
        diff = std::max(diff, std::abs(int(ap[x]) - int(bp[x])));
    }
    max_diff[type] = std::max(max_diff[type], diff);
    CHECK(diff <= 3, "n=%d type=%d extend=%d differs by %d", n, type, int(extend_mode), diff);
  }
  printf("  max difference: linear %d, radial %d, conic %d\n", max_diff[0], max_diff[1], max_diff[2]);
}

// Tests gradients that have a special geometry or special stops.
static void test_gradient_special_cases() {
  printf("Testing special cases of gradients\n");

  constexpr int kSize = 100;
  double inf = std::numeric_limits<double>::infinity();
  double nan = std::numeric_limits<double>::quiet_NaN();

  // Offset from 0 to 1 is stored in the red channel.
  auto with_stops = [](BLGradient gradient) {
    gradient.add_stop(0.0, BLRgba64(0u, 0u, 0u, 0xFFFFu));
    gradient.add_stop(1.0, BLRgba64(0xFFFFu, 0u, 0u, 0xFFFFu));
    return gradient;
  };

  auto render = [&](const BLGradient& gradient, double scale = 1.0) {
    BLImage img = make_image(kSize, kSize);
    BLContext ctx(img);
    CHECK_RESULT(ctx.scale(scale), BL_SUCCESS);
    CHECK_RESULT(ctx.set_fill_style(gradient), BL_SUCCESS);
    CHECK_RESULT(ctx.fill_all(), BL_SUCCESS);
    CHECK_RESULT(ctx.fill_all(gradient), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);
    return img;
  };

  // Compares each pixel with a color returned by `func(x, y)`, which accepts the center of the pixel.
  auto check = [&](const char* name, const BLImage& img, double alpha, auto&& func) {
    double max_error = 0.0;
    for (int y = 0; y < kSize; y++) {
      for (int x = 0; x < kSize; x++) {
        Pixel p = pixel_at(img, x, y);
        double error = std::max(std::abs(double(p.r) - func(x + 0.5, y + 0.5)), std::abs(double(p.a) - alpha));
        max_error = std::max(max_error, error == error ? error : inf);
      }
    }
    CHECK(max_error <= 1e-6, "%s: error=%g", name, max_error);
  };

  auto one = [](double, double) { return 1.0; };
  auto zero = [](double, double) { return 0.0; };
  auto clamp01 = [](double v) { return std::min(std::max(v, 0.0), 1.0); };
  auto distance = [](double x, double y) { return std::sqrt((x - 50.0) * (x - 50.0) + (y - 50.0) * (y - 50.0)); };

  for (BLExtendMode extend_mode : { BL_EXTEND_MODE_PAD, BL_EXTEND_MODE_REPEAT, BL_EXTEND_MODE_REFLECT })
    check("linear without direction", render(with_stops(BLGradient(BLLinearGradientValues(50.0, 50.0, 50.0, 50.0), extend_mode))), 1.0, one);

  check("radial without radius", render(with_stops(BLGradient(BLRadialGradientValues(50.0, 50.0, 50.0, 50.0, 0.0)))), 1.0, one);
  check("radial having the same circles", render(with_stops(BLGradient(BLRadialGradientValues(50.0, 50.0, 50.0, 50.0, 30.0, 30.0)))), 1.0,
    [&](double x, double y) { return distance(x, y) >= 30.0 ? 1.0 : 0.0; });

  // Radius that is small before the transformation is applied.
  check("radial having a small radius", render(with_stops(BLGradient(BLRadialGradientValues(0.05, 0.05, 0.05, 0.05, 0.04))), 1000.0), 1.0,
    [&](double x, double y) { return clamp01(distance(x, y) / 40.0); });

  check("radial having a greater focal radius", render(with_stops(BLGradient(BLRadialGradientValues(50.0, 50.0, 50.0, 50.0, 10.0, 40.0)))), 1.0,
    [&](double x, double y) { return clamp01((40.0 - distance(x, y)) / 30.0); });

  // The focal point is at the circle. The distance [30, 40] is exact, but rounding errors can move the scaled one to
  // either side of the circle.
  for (int i = 1; i <= 40; i++) {
    double s = i * 0.025;
    check("radial having a focal point at the circle", render(with_stops(BLGradient(BLRadialGradientValues(50.0, 50.0, 50.0 - 30.0 * s, 50.0 - 40.0 * s, 50.0 * s)))), 1.0,
      [&](double x, double y) {
        double qx = x - (50.0 - 30.0 * s);
        double qy = y - (50.0 - 40.0 * s);
        double b = qx * 30.0 * s + qy * 40.0 * s;
        return b <= 0.0 ? 1.0 : clamp01((qx * qx + qy * qy) / (2.0 * b));
      });
  }

  // The gradient must start at its angle even if it repeats a fractional number of times.
  check("conic having a fractional repeat", render(with_stops(BLGradient(BLConicGradientValues(50.0, 50.0, 1.0, 1.5)))), 1.0,
    [&](double x, double y) {
      double t = (std::atan2(y - 50.0, x - 50.0) - 1.0) / (2.0 * kPI);
      t = (t - std::floor(t)) * 1.5;
      return t - std::floor(t);
    });

  // Gradients that cannot be rendered.
  check("no stops", render(BLGradient(BLLinearGradientValues(0.0, 0.0, 50.0, 50.0))), 0.0, zero);
  check("degenerate transformation", render(with_stops(BLGradient(BLLinearGradientValues(0.0, 0.0, 50.0, 50.0))), 0.0), 0.0, zero);
  check("infinite linear", render(with_stops(BLGradient(BLLinearGradientValues(0.0, 0.0, inf, 50.0)))), 0.0, zero);
  check("infinite radial", render(with_stops(BLGradient(BLRadialGradientValues(0.0, 0.0, 0.0, 0.0, inf)))), 0.0, zero);
  check("NaN conic", render(with_stops(BLGradient(BLConicGradientValues(0.0, 0.0, nan)))), 0.0, zero);

  // Values that overflow must not produce NaNs.
  for (double v : { 1e-300, 1e-160, 1e150, 1e200 }) {
    BLGradient gradients[] = {
      BLGradient(BLLinearGradientValues(0.0, 0.0, v, v), BL_EXTEND_MODE_REFLECT),
      BLGradient(BLRadialGradientValues(v, 0.0, 0.0, 0.0, v * 2.0, v), BL_EXTEND_MODE_REPEAT),
      BLGradient(BLConicGradientValues(v, v, v, v))
    };
    for (const BLGradient& gradient : gradients) {
      BLImage img = render(with_stops(gradient));
      bool ok = true;
      for (int y = 0; y < kSize; y++) {
        for (int x = 0; x < kSize; x++) {
          Pixel p = pixel_at(img, x, y);
          ok &= p.r >= 0.0f && p.r <= 1.0f && (p.a == 0.0f || p.a == 1.0f);
        }
      }
      CHECK(ok, "type=%d v=%g", int(gradient.type()), v);
    }
  }

  // A single stop is a solid color. Two stops at the same offset are a sharp edge - centers of pixels that have
  // `x + y == 69` are exactly at the edge, all of them must have the same color.
  {
    BLGradient gradient(BLLinearGradientValues(0.0, 0.0, 70.0, 70.0));
    gradient.add_stop(0.3, BLRgba64(0xFFFFu, 0u, 0u, 0x8000u));
    check("single stop", render(gradient), 1.0 - (1.0 - 32768.0 / 65535.0) * (1.0 - 32768.0 / 65535.0),
      [](double, double) { return 1.0 - (1.0 - 32768.0 / 65535.0) * (1.0 - 32768.0 / 65535.0); });

    gradient.reset_stops();
    gradient.add_stop(0.0, BLRgba32(0xFF000000u));
    gradient.add_stop(0.5, BLRgba32(0xFF000000u));
    gradient.add_stop(0.5, BLRgba32(0xFFFF0000u));
    gradient.add_stop(1.0, BLRgba32(0xFFFF0000u));
    check("hard stop", render(gradient), 1.0, [](double x, double y) { return x + y >= 70.0 ? 1.0 : 0.0; });

    // Stops in the middle are only used if they are at the edge.
    gradient.reset_stops();
    gradient.add_stop(0.0, BLRgba32(0xFF000000u));
    gradient.add_stop(0.5, BLRgba32(0xFF000000u));
    gradient.add_stop(0.5, BLRgba32(0xFF00FF00u));
    gradient.add_stop(0.5, BLRgba32(0xFFFF0000u));
    check("three stops at the same offset", render(gradient), 1.0, [](double x, double y) { return x + y >= 70.0 ? 1.0 : 0.0; });
  }
}

// Tests what is specific to gradients having floating point stops, see also `test_gradient_transform()`.
static void test_gradient_float_stops() {
  printf("Testing special cases of gradients having floating point stops\n");

  constexpr int kSize = 60;
  const BLRgba hdr(4.0f, 0.5f, -0.2f, 1.0f);

  auto render = [&](const BLGradient& gradient, BLFormat format = BL_FORMAT_PRGB128F, BLGradientQuality quality = BL_GRADIENT_QUALITY_NEAREST) {
    BLImage img = make_image(kSize, kSize, format);
    BLContext ctx(img);
    CHECK_RESULT(ctx.set_gradient_quality(quality), BL_SUCCESS);
    CHECK_RESULT(ctx.fill_all(gradient), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);
    return img;
  };

  BLGradient shapes[3] = {
    BLGradient(BLLinearGradientValues(5.0, 5.0, 50.0, 40.0)),
    BLGradient(BLRadialGradientValues(30.0, 30.0, 25.0, 27.0, 28.0)),
    BLGradient(BLConicGradientValues(30.0, 30.0, 0.5))
  };

  for (const BLGradient& shape : shapes) {
    int type = int(shape.type());

    // A single color must be exact.
    BLGradient gradient(shape);
    CHECK_RESULT(gradient.add_stop(0.0, hdr), BL_SUCCESS);
    CHECK_RESULT(gradient.add_stop(1.0, hdr), BL_SUCCESS);
    BLImage img = render(gradient);
    for (int i = 0; i < kSize; i++)
      CHECK_PIXEL(img, i, (i * 7) % kSize, double(hdr.r), double(hdr.g), double(hdr.b), 1.0, 0.0);

    // The output must not depend on how stops are described if 16-bit colors are precise enough.
    BLGradient a(shape), b(shape), c(shape);
    BLGradientStop stops[3] = { make_stop(0.1, 0.0, 1.0, 0.0, 1.0), make_stop(0.4, 0.3, 0.7, 0.9, 0.2), make_stop(1.0, 1.0, 0.2, 0.0, 0.6) };
    CHECK_RESULT(c.add_stop(0.2, hdr), BL_SUCCESS);
    for (const BLGradientStop& stop : stops) {
      BLRgba rgba(float(stop.rgba.r()) / 65535.0f, float(stop.rgba.g()) / 65535.0f, float(stop.rgba.b()) / 65535.0f, float(stop.rgba.a()) / 65535.0f);
      CHECK_RESULT(a.add_stop(stop.offset, stop.rgba), BL_SUCCESS);
      CHECK_RESULT(b.add_stop(stop.offset, rgba), BL_SUCCESS);
      CHECK_RESULT(c.add_stop(stop.offset, stop.rgba), BL_SUCCESS);
    }
    img = render(a);
    CHECK(render(b).equals(img), "type=%d", type);
    CHECK(!render(c).equals(img), "type=%d", type);
    CHECK_RESULT(c.remove_stop_by_offset(0.2), BL_SUCCESS);
    CHECK(render(c).equals(img), "type=%d", type);

    // Alpha that is almost one would be opaque if it was rounded to 16 bits.
    gradient.reset_stops();
    CHECK_RESULT(gradient.add_stop(0.0, BLRgba(0.0f, 0.0f, 0.0f, 1.0f - 1.0f / 16777216.0f)), BL_SUCCESS);
    CHECK(gradient.stop_at(0).rgba.a() == 0xFFFFu, "alpha=%u", gradient.stop_at(0).rgba.a());
    img = make_image(kSize, kSize);
    BLContext ctx(img);
    CHECK_RESULT(ctx.fill_all(BLRgba(16777216.0f, 0.0f, 0.0f, 1.0f)), BL_SUCCESS);
    CHECK_RESULT(ctx.fill_all(gradient), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);
    CHECK_PIXEL(img, 30, 20, 1.0, 0.0, 0.0, 1.0, 1e-6);

    // Other targets use colors that are clamped to [0, 1].
    BLGradient clamped(shape);
    gradient.reset_stops();
    gradient.add_stop(0.0, hdr);
    gradient.add_stop(0.5, BLRgba(-3.0f, 9.0f, 0.25f, 0.5f));
    gradient.add_stop(1.0, BLRgba(0.0f, 0.0f, 2.0f, 1.0f));
    clamped.add_stop(0.0, BLRgba64(0xFFFFu, 0x8000u, 0u, 0xFFFFu));
    clamped.add_stop(0.5, BLRgba64(0u, 0xFFFFu, 0x4000u, 0x8000u));
    clamped.add_stop(1.0, BLRgba64(0u, 0u, 0xFFFFu, 0xFFFFu));
    for (BLFormat format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 })
      for (BLGradientQuality quality : { BL_GRADIENT_QUALITY_NEAREST, BL_GRADIENT_QUALITY_DITHER })
        CHECK(render(gradient, format, quality).equals(render(clamped, format, quality)), "type=%d format=%d quality=%d", type, int(format), int(quality));
    CHECK(!render(gradient).equals(render(clamped)), "type=%d", type);
  }
}

// Tests gradients combined with masks and coverage. The result must be the same as if the gradient was an image.
static void test_gradient_coverage() {
  printf("Testing gradients with coverage, masks, and alpha\n");

  constexpr int kSize = 100;
  BLImage mask = make_image(kSize, kSize, BL_FORMAT_A8);
  {
    BLContext ctx(mask);
    CHECK_RESULT(ctx.fill_circle(50.0, 50.0, 47.3, BLRgba32(0xB4FFFFFFu)), BL_SUCCESS);
  }

  BLRandom rnd(0x7531);
  for (int n = 0; n < 240; n++) {
    bool hdr = n >= 120;
    BLGradient gradient = make_random_gradient(rnd, BLGradientType(n % 3), BLExtendMode((n / 3) % 3), kSize, kSize, hdr);

    BLImage image = make_image(kSize, kSize);
    {
      BLContext ctx(image);
      CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_COPY), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(gradient), BL_SUCCESS);
    }

    BLImage out[2] = { make_image(kSize, kSize), make_image(kSize, kSize) };
    for (int i = 0; i < 2; i++) {
      BLContext ctx(out[i]);
      CHECK_RESULT(ctx.fill_all(BLRgba(0.2f, 0.9f, 0.4f, 0.8f)), BL_SUCCESS);
      CHECK_RESULT(ctx.set_comp_op(n & 1 ? BL_COMP_OP_SRC_COPY : BL_COMP_OP_SRC_OVER), BL_SUCCESS);
      if (n & 2)
        CHECK_RESULT(ctx.set_global_alpha(0.7), BL_SUCCESS);

      for (uint32_t slot = 0; slot <= BL_CONTEXT_STYLE_SLOT_MAX_VALUE; slot++) {
        if (i)
          CHECK_RESULT(ctx.set_style(BLContextStyleSlot(slot), BLPattern(image)), BL_SUCCESS);
        else
          CHECK_RESULT(ctx.set_style(BLContextStyleSlot(slot), gradient), BL_SUCCESS);
      }

      CHECK_RESULT(ctx.fill_rect(BLRectI(5, 5, 30, 30)), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_rect(BLRect(35.3, 5.6, 50.7, 30.1)), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_triangle(1.3, 42.0, 97.0, 40.0, 20.0, 95.0), BL_SUCCESS);
      CHECK_RESULT(ctx.stroke_circle(50.0, 50.0, 40.0), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_mask(BLPointI(0, 0), mask), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);
    }

    double max_error = 0.0;
    for (int y = 0; y < kSize; y++) {
      for (int x = 0; x < kSize; x++) {
        Pixel a = pixel_at(out[0], x, y);
        Pixel b = pixel_at(out[1], x, y);
        max_error = std::max(max_error, std::abs(double(a.r) - double(b.r)));
        max_error = std::max(max_error, std::abs(double(a.g) - double(b.g)));
        max_error = std::max(max_error, std::abs(double(a.b) - double(b.b)));
        max_error = std::max(max_error, std::abs(double(a.a) - double(b.a)));
      }
    }
    // Colors of floating point stops are up to 8 times greater.
    CHECK(max_error <= (hdr ? 8e-6 : 1e-6), "n=%d error=%g", n, max_error);
  }
}

// Float Tests - Masks and Threads
// ===============================

static const uint32_t thread_counts[] = { 0, 1, 2, 4, 8 };

static BLImage make_a8_mask(int w, int h, uint64_t seed) {
  BLImage mask = make_image(w, h, BL_FORMAT_A8);
  BLImageData data;
  CHECK_RESULT(mask.make_mutable(&data), BL_SUCCESS);

  BLRandom rnd(seed);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++)
      static_cast<uint8_t*>(data.pixel_data)[intptr_t(y) * data.stride + x] = uint8_t(seed ? rnd.next_uint32() >> 24 : uint32_t(x + y));
  return mask;
}

static void test_masks() {
  printf("Testing A8 masks\n");

  constexpr int kSize = 256;
  static const double alphas[] = { 1.0, 0.5, 1.0 / 512.0 };

  BLImage mask = make_a8_mask(kSize, kSize, 0);
  const BLRgba white(1.0f, 1.0f, 1.0f, 1.0f);

  for (uint32_t thread_count : thread_counts) {
    for (double alpha : alphas) {
      for (int mode = 0; mode < 4; mode++) {
        BLContextCreateInfo create_info {};
        create_info.thread_count = thread_count;

        BLImage img = make_image(kSize, kSize);
        BLContext ctx;
        CHECK_RESULT(ctx.begin(img, create_info), BL_SUCCESS);
        CHECK_RESULT(ctx.set_global_alpha(alpha), BL_SUCCESS);
        CHECK_RESULT(ctx.set_comp_op(mode & 1 ? BL_COMP_OP_SRC_COPY : BL_COMP_OP_SRC_OVER), BL_SUCCESS);

        // The first two modes use the whole mask, others use a part of it, which is partially clipped.
        if (mode < 2)
          CHECK_RESULT(ctx.fill_mask(BLPointI(0, 0), mask, white), BL_SUCCESS);
        else
          CHECK_RESULT(ctx.fill_mask(BLPoint(-7.0, 11.0), mask, BLRectI(3, 5, 200, 181), white), BL_SUCCESS);
        CHECK_RESULT(ctx.end(), BL_SUCCESS);

        size_t mismatches = 0;
        for (int y = 0; y < kSize; y++) {
          for (int x = 0; x < kSize; x++) {
            bool inside = mode < 2 || (x < 193 && y >= 11 && y < 192);
            int mx = mode < 2 ? x : x + 7 + 3;
            int my = mode < 2 ? y : y - 11 + 5;
            float m = inside ? float((mx + my) & 0xFF) / 255.0f * float(alpha) : 0.0f;

            Pixel p = pixel_at(img, x, y);
            mismatches += p.r != m || p.g != m || p.b != m || p.a != m;
          }
        }
        CHECK(mismatches == 0, "threads=%u alpha=%g mode=%d - %zu pixels are wrong", thread_count, alpha, mode, mismatches);

        // A fully opaque mask must provide exactly the global alpha.
        if (mode == 0)
          CHECK_PIXEL(img, 255, 0, alpha, alpha, alpha, alpha, 0.0);
      }
    }
  }
}

// Renders many operations, which depend on each other, so everything that is supported by floating point targets is used.
static BLImage render_mixed_scene(uint32_t thread_count, uint64_t seed, BLFontFace& face, const BLImage& mask, const BLImage* images) {
  BLRandom rnd(seed);
  int w = 1 + int(rnd.next_uint32() % 700u);
  int h = 1 + int(rnd.next_uint32() % 500u);

  BLImage img = make_image(w, h);
  BLContextCreateInfo create_info {};
  create_info.thread_count = thread_count;

  BLContext ctx;
  CHECK_RESULT(ctx.begin(img, create_info), BL_SUCCESS);
  CHECK(thread_count == 0 || ctx.thread_count() == thread_count, "%u threads requested, %u acquired", thread_count, ctx.thread_count());

  BLFont font;
  CHECK_RESULT(font.create_from_face(face, 24.0f), BL_SUCCESS);

  auto rand = [&](double lo, double hi) { return lo + rnd.next_double() * (hi - lo); };
  auto x = [&]() { return rand(-20.0, w + 20.0); };
  auto y = [&]() { return rand(-20.0, h + 20.0); };
  auto rand_color = [&]() {
    float r = float(rand(-0.5, 3.0)), g = float(rand(0.0, 1.0)), b = float(rand(0.0, 1.0)), a = float(rand(0.0, 1.2));
    return BLRgba(r, g, b, a);
  };
  auto rand_path = [&](int segments) {
    BLPath path;
    double px = x(), py = y();
    path.move_to(px, py);
    for (int i = 0; i < segments; i++) {
      double x0 = x(), y0 = y(), x1 = x(), y1 = y(), x2 = x(), y2 = y();
      if (i % 3 == 0) path.line_to(x0, y0);
      if (i % 3 == 1) path.quad_to(x0, y0, x1, y1);
      if (i % 3 == 2) path.cubic_to(x0, y0, x1, y1, x2, y2);
    }
    return path;
  };

  int saved = 0;
  for (int i = 0; i < 60; i++) {
    BLResult result = BL_SUCCESS;
    BLRgba color = rand_color();
    BLRect rect(x(), 0.0, rand(0.1, w), rand(0.1, h));
    rect.y = y();

    const BLImage& image = images[rnd.next_uint32() % 4u];
    BLMatrix2D image_transform = random_pattern_transform(rnd, i);

    switch (rnd.next_uint32() % 24u) {
      case 0: result = ctx.fill_rect(BLRectI(int(rect.x), int(rect.y), int(rect.w) + 1, int(rect.h) + 1), color); break;
      case 1: result = ctx.fill_rect(rect, color); break;
      case 2: result = ctx.fill_mask(BLPointI(int(rect.x), int(rect.y)), mask, color); break;
      case 3: result = ctx.fill_path(rand_path(4), color); break;
      case 4: result = ctx.fill_path(rand_path(60), color); break;
      case 5: result = ctx.stroke_path(rand_path(7), color); break;
      case 6: result = ctx.stroke_circle(rect.x, rect.y, rect.w * 0.5, color); break;
      case 7: result = ctx.fill_utf8_text(BLPoint(rect.x * 0.5, rect.y), font, "Threads gjpq 0123", SIZE_MAX, color); break;
      case 8: result = ctx.stroke_utf8_text(BLPoint(rect.x * 0.5, rect.y), font, "Threads", SIZE_MAX, color); break;
      case 9: result = ctx.set_global_alpha(rand(0.3, 1.0)); break;
      case 10: result = ctx.set_comp_op(rnd.next_uint32() % 2u ? BL_COMP_OP_SRC_OVER : BLCompOp(rnd.next_uint32() % (BL_COMP_OP_MAX_VALUE + 1u))); break;
      case 11: result = ctx.set_stroke_width(rand(0.1, 20.0)); break;

      case 12: {
        BLApproximationOptions options = ctx.approximation_options();
        options.flatten_tolerance = rand(0.0005, 0.3);
        options.simplify_tolerance = rand(0.0001, 0.3);
        options.offset_parameter = rand(0.2, 0.9);
        result = ctx.set_approximation_options(options);
        break;
      }

      case 13: {
        result = ctx.save();
        saved++;
        break;
      }

      case 14: {
        if (saved) {
          result = ctx.restore();
          saved--;
        }
        break;
      }

      case 15: result = ctx.blit_image(BLPointI(int(rect.x), int(rect.y)), image); break;
      case 16: result = ctx.blit_image(BLPoint(rect.x, rect.y), image); break;
      case 17: result = ctx.blit_image(rect, image, BLRectI(5, 7, 60, 40)); break;
      case 18: result = ctx.set_pattern_quality(rnd.next_uint32() & 1u ? BL_PATTERN_QUALITY_NEAREST : BL_PATTERN_QUALITY_BILINEAR); break;

      case 19: {
        // The pattern goes out of scope before it's used by asynchronous rendering.
        BLPattern pattern(image, extend_modes[i % 9].mode, image_transform);
        if (i & 1)
          CHECK_RESULT(ctx.fill_path(rand_path(5), pattern), BL_SUCCESS);
        else
          CHECK_RESULT(ctx.fill_mask(BLPointI(int(rect.x), int(rect.y)), mask, pattern), BL_SUCCESS);
        CHECK_RESULT(ctx.set_fill_style(pattern), BL_SUCCESS);
        CHECK_RESULT(ctx.fill_rect(rect), BL_SUCCESS);
        result = ctx.fill_circle(rect.x, rect.y, rect.w * 0.3);
        break;
      }

      case 20:
      case 21: {
        // The gradient is changed before it's used by asynchronous rendering, which must not affect it.
        BLGradient gradient = make_random_gradient(rnd, BLGradientType(rnd.next_uint32() % 3u), BLExtendMode(rnd.next_uint32() % 3u), w, h, i % 3 != 0);
        if (i & 1)
          CHECK_RESULT(gradient.set_transform(image_transform), BL_SUCCESS);
        CHECK_RESULT(ctx.set_stroke_style(gradient), BL_SUCCESS);
        CHECK_RESULT(ctx.stroke_rect(rect), BL_SUCCESS);
        CHECK_RESULT(ctx.fill_path(rand_path(5), gradient), BL_SUCCESS);
        CHECK_RESULT(gradient.add_stop(0.5, BLRgba32(0xFFFF00FFu)), BL_SUCCESS);
        CHECK_RESULT(gradient.replace_stop(0, 0.7, color), BL_SUCCESS);
        CHECK_RESULT(ctx.fill_mask(BLPointI(int(rect.x), int(rect.y)), mask, gradient), BL_SUCCESS);
        CHECK_RESULT(gradient.reset_stops(), BL_SUCCESS);
        result = ctx.stroke_circle(rect.x, rect.y, rect.w * 0.3);
        break;
      }

      default: {
        // Translation is the only transformation that can be used with masks.
        double tx = rand(-10.0, 10.0);
        if (rnd.next_uint32() & 1) {
          result = ctx.translate(std::floor(tx), 3.0);
        }
        else {
          CHECK_RESULT(ctx.save(), BL_SUCCESS);
          CHECK_RESULT(ctx.clip_to_rect(rect), BL_SUCCESS);
          CHECK_RESULT(ctx.rotate(tx), BL_SUCCESS);
          CHECK_RESULT(ctx.fill_rect(BLRect(0.0, 0.0, w, h), color), BL_SUCCESS);
          CHECK_RESULT(ctx.stroke_rect(BLRect(5.0, 5.0, w, h), color), BL_SUCCESS);
          CHECK_RESULT(ctx.fill_all(rand_color()), BL_SUCCESS);
          result = ctx.restore();
        }
        break;
      }
    }
    CHECK_RESULT(result, BL_SUCCESS);
  }

  CHECK_RESULT(ctx.end(), BL_SUCCESS);
  return img;
}

static void test_threads() {
  printf("Testing that rendering doesn't depend on the number of threads\n");

  BLFontData font_data;
  BLFontFace face;
  CHECK_RESULT(font_data.create_from_data(resource_abeezee_regular_ttf, sizeof(resource_abeezee_regular_ttf)), BL_SUCCESS);
  CHECK_RESULT(face.create_from_data(font_data, 0), BL_SUCCESS);

  BLImage mask = make_a8_mask(150, 130, 0x1111);
  BLImage images[4];
  for (size_t i = 0; i < 4; i++)
    images[i] = make_random_image(90, 70, image_formats[i], i);

  for (uint32_t seed = 0; seed < 150; seed++) {
    BLImage reference = render_mixed_scene(0, seed, face, mask, images);
    for (uint32_t thread_count : thread_counts) {
      BLImage img = render_mixed_scene(thread_count, seed, face, mask, images);
      CHECK(img.equals(reference), "seed=%u threads=%u", seed, thread_count);
    }
  }

  // Many commands having a different color, which must not be mixed - this requires multiple command queues.
  for (uint32_t thread_count : thread_counts) {
    constexpr int kSize = 128;
    BLContextCreateInfo create_info {};
    create_info.thread_count = thread_count;

    BLImage img = make_image(kSize, kSize);
    BLContext ctx;
    CHECK_RESULT(ctx.begin(img, create_info), BL_SUCCESS);
    for (int y = 0; y < kSize; y++)
      for (int x = 0; x < kSize; x++)
        CHECK_RESULT(ctx.fill_rect(BLRectI(x, y, 1, 1), BLRgba(float(x), float(y), float(x * y) + 0.5f, 1.0f)), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);

    for (int y = 0; y < kSize; y++)
      for (int x = 0; x < kSize; x++)
        CHECK_PIXEL(img, x, y, double(x), double(y), double(x * y) + 0.5, 1.0, 0.0);
  }
}

// Float Tests - Operators
// =======================

static constexpr uint32_t kCompOpCount = BL_COMP_OP_MAX_VALUE + 1;

// Blend function `B(Dc, Sc)`, which accepts components that are not premultiplied. The functions are described by the W3C
// compositing and blending specification, which doesn't provide the ones that Blend2D has in addition.
static double blend_function(BLCompOp op, double d, double s) {
  auto hard_light = [](double b, double t) { return t <= 0.5 ? 2.0 * t * b : 1.0 - 2.0 * (1.0 - t) * (1.0 - b); };

  switch (op) {
    case BL_COMP_OP_MULTIPLY    : return d * s;
    case BL_COMP_OP_SCREEN      : return 1.0 - (1.0 - d) * (1.0 - s);
    case BL_COMP_OP_OVERLAY     : return hard_light(s, d);
    case BL_COMP_OP_DARKEN      : return std::min(d, s);
    case BL_COMP_OP_LIGHTEN     : return std::max(d, s);
    case BL_COMP_OP_COLOR_DODGE : return d == 0.0 ? 0.0 : s >= 1.0 ? 1.0 : std::min(1.0, d / (1.0 - s));
    case BL_COMP_OP_COLOR_BURN  : return d >= 1.0 ? 1.0 : s <= 0.0 ? 0.0 : 1.0 - std::min(1.0, (1.0 - d) / s);
    case BL_COMP_OP_LINEAR_LIGHT: return std::min(std::max(d + 2.0 * s - 1.0, 0.0), 1.0);
    case BL_COMP_OP_PIN_LIGHT   : return s <= 0.5 ? std::min(d, 2.0 * s) : std::max(d, 2.0 * s - 1.0);
    case BL_COMP_OP_HARD_LIGHT  : return hard_light(d, s);
    case BL_COMP_OP_SOFT_LIGHT  :
      if (s <= 0.5)
        return d - (1.0 - 2.0 * s) * d * (1.0 - d);
      return d + (2.0 * s - 1.0) * ((d <= 0.25 ? ((16.0 * d - 12.0) * d + 4.0) * d : std::sqrt(d)) - d);
    case BL_COMP_OP_DIFFERENCE  : return std::abs(d - s);
    case BL_COMP_OP_EXCLUSION   : return d + s - 2.0 * d * s;
    default                     : return 0.0;
  }
}

// Composites a pixel in double precision, `m` is a mask that includes alpha.
static void expected_composition(double out[4], BLCompOp op, const Pixel& dst, const Pixel& src, double m) {
  double d[4] = { dst.r, dst.g, dst.b, dst.a };
  double s[4] = { src.r, src.g, src.b, src.a };

  // The mask is a part of the source if the operator clamps, which matches 8-bit pipelines. It would make no difference
  // if the mask was a part of the source in other cases.
  if (op == BL_COMP_OP_PLUS || op == BL_COMP_OP_LINEAR_BURN) {
    for (double& v : s)
      v *= m;
    m = 1.0;
  }

  double da = d[3];
  double sa = s[3];

  for (int i = 0; i < 4; i++) {
    double v;
    switch (op) {
      case BL_COMP_OP_SRC_OVER: v = s[i] + d[i] * (1.0 - sa); break;
      case BL_COMP_OP_SRC_COPY: v = s[i]; break;
      case BL_COMP_OP_SRC_IN  : v = s[i] * da; break;
      case BL_COMP_OP_SRC_OUT : v = s[i] * (1.0 - da); break;
      case BL_COMP_OP_SRC_ATOP: v = s[i] * da + d[i] * (1.0 - sa); break;
      case BL_COMP_OP_DST_OVER: v = d[i] + s[i] * (1.0 - da); break;
      case BL_COMP_OP_DST_COPY: v = d[i]; break;
      case BL_COMP_OP_DST_IN  : v = d[i] * sa; break;
      case BL_COMP_OP_DST_OUT : v = d[i] * (1.0 - sa); break;
      case BL_COMP_OP_DST_ATOP: v = d[i] * sa + s[i] * (1.0 - da); break;
      case BL_COMP_OP_XOR     : v = d[i] * (1.0 - sa) + s[i] * (1.0 - da); break;
      case BL_COMP_OP_CLEAR   : v = 0.0; break;
      case BL_COMP_OP_PLUS    : v = i == 3 ? std::min(da + sa, 1.0) : d[i] + s[i]; break;
      case BL_COMP_OP_MODULATE: v = d[i] * s[i]; break;

      default:
        if (i == 3)
          v = 1.0 - (1.0 - da) * (1.0 - sa);
        else if (op == BL_COMP_OP_MINUS)
          v = std::max(d[i] - s[i], 0.0) + s[i] * (1.0 - da);
        else if (op == BL_COMP_OP_LINEAR_BURN)
          v = std::max(d[i] + s[i] - sa * da, 0.0);
        else
          v = (da > 0.0 && sa > 0.0 ? sa * da * blend_function(op, d[i] / da, s[i] / sa) : 0.0) + s[i] * (1.0 - da) + d[i] * (1.0 - sa);
        break;
    }
    out[i] = d[i] * (1.0 - m) + v * m;
  }
}

// Creates an image that has premultiplied colors in [0, 1] range. Values that need a special care are frequent.
static BLImage make_operator_image(int w, int h, uint64_t seed) {
  BLImage img = make_image(w, h);
  BLImageData data;
  CHECK_RESULT(img.make_mutable(&data), BL_SUCCESS);

  BLRandom rnd(seed);
  auto component = [&](float limit) {
    switch (rnd.next_uint32() % 8u) {
      case 0: return 0.0f;
      case 1: return limit;
      case 2: return limit * 0.5f;
      case 3: return limit * 0.25f;
      default: return limit * float(rnd.next_double());
    }
  };

  for (int y = 0; y < h; y++) {
    uint8_t* line = static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride;
    for (int x = 0; x < w; x++) {
      Pixel p;
      p.a = component(1.0f);
      p.r = component(p.a);
      p.g = component(p.a);
      p.b = component(p.a);
      memcpy(line + size_t(x) * 16u, &p, 16);
    }
  }
  return img;
}

// Returns the greatest error of all components, which is relative if the expected value is greater than one.
static double composition_error(const Pixel& p, const double e[4]) {
  const double v[4] = { p.r, p.g, p.b, p.a };
  double max_error = 0.0;
  for (int i = 0; i < 4; i++) {
    double error = std::abs(v[i] - e[i]) / std::max(1.0, std::abs(e[i]));
    max_error = std::max(max_error, error == error ? error : std::numeric_limits<double>::infinity());
  }
  return max_error;
}

// Tests all operators against double precision.
static void test_all_operators() {
  printf("Testing all composition operators against double precision\n");

  constexpr int kSize = 200;
  double worst = 0.0;

  for (int hdr = 0; hdr < 2; hdr++) {
    // Colors that are outside of [0, 1] are only well defined by operators that don't blend.
    BLImage dst = hdr ? make_random_image(kSize, kSize, BL_FORMAT_PRGB128F, 11) : make_operator_image(kSize, kSize, 11);
    BLImage src = hdr ? make_random_image(kSize, kSize, BL_FORMAT_PRGB128F, 22) : make_operator_image(kSize, kSize, 22);
    BLImage mask = make_a8_mask(kSize, kSize, 33);
    uint32_t op_count = hdr ? uint32_t(BL_COMP_OP_MULTIPLY) : kCompOpCount;

    for (uint32_t op = 0; op < op_count; op++) {
      for (int mode = 0; mode < 5; mode++) {
        BLImage img;
        CHECK_RESULT(img.assign_deep(dst), BL_SUCCESS);

        BLContext ctx(img);
        double alpha = mode & 1 ? 0.7 : 1.0;
        CHECK_RESULT(ctx.set_comp_op(BLCompOp(op)), BL_SUCCESS);
        CHECK_RESULT(ctx.set_global_alpha(alpha), BL_SUCCESS);
        CHECK_RESULT(ctx.set_fill_style(BLPattern(src)), BL_SUCCESS);

        if (mode < 2)
          CHECK_RESULT(ctx.blit_image(BLPointI(0, 0), src), BL_SUCCESS);
        else if (mode < 4)
          CHECK_RESULT(ctx.fill_mask(BLPointI(0, 0), mask), BL_SUCCESS);
        else
          CHECK_RESULT(ctx.fill_triangle(-100.0, -100.0, 900.0, -100.0, -100.0, 900.0), BL_SUCCESS);
        CHECK_RESULT(ctx.end(), BL_SUCCESS);

        double max_error = 0.0;
        for (int y = 0; y < kSize; y++) {
          for (int x = 0; x < kSize; x++) {
            double m = alpha;
            if (mode == 2 || mode == 3)
              m *= double(source_pixel_at(mask, x, y).a);

            double e[4];
            expected_composition(e, BLCompOp(op), pixel_at(dst, x, y), pixel_at(src, x, y), m);
            max_error = std::max(max_error, composition_error(pixel_at(img, x, y), e));
          }
        }
        worst = std::max(worst, max_error);
        CHECK(max_error <= 1e-6, "op=%u mode=%d hdr=%d error=%g", op, mode, hdr, max_error);
      }
    }
  }
  printf("  max error: %g\n", worst);
}

// Tests that no operator is simplified in a way that is not valid for floating point targets.
static void test_operator_styles() {
  printf("Testing all composition operators with solid, gradient, and 8-bit sources\n");

  constexpr int kSize = 40;
  BLImage dst = make_operator_image(kSize, kSize, 44);
  BLImage hdr_dst = make_random_image(kSize, kSize, BL_FORMAT_PRGB128F, 55);

  // Transparent, translucent, opaque, and having both alpha and colors that are not in [0, 1] range (not premultiplied).
  static const BLRgba colors[] = {
    BLRgba(0.3f, 0.6f, 1.0f, 0.0f), BLRgba(0.3f, 0.6f, 1.0f, 0.4f), BLRgba(0.0f, 0.5f, 1.0f, 1.0f), BLRgba(0.0f, 0.0f, 0.0f, 1.0f),
    BLRgba(1.0f, 1.0f, 1.0f, 1.0f), BLRgba(5.0f, -1.0f, 0.5f, 0.5f)
  };

  for (uint32_t op = 0; op < kCompOpCount; op++) {
    for (size_t i = 0; i < 6; i++) {
      bool hdr = i == 5;
      if (hdr && op >= BL_COMP_OP_MULTIPLY)
        continue;

      const BLImage& background = hdr ? hdr_dst : dst;
      const BLRgba& c = colors[i];
      Pixel src { c.r * c.a, c.g * c.a, c.b * c.a, c.a };

      for (int mode = 0; mode < 4; mode++) {
        BLImage img;
        CHECK_RESULT(img.assign_deep(background), BL_SUCCESS);
        BLContext ctx(img);
        CHECK_RESULT(ctx.set_comp_op(BLCompOp(op)), BL_SUCCESS);

        if (mode == 0) {
          CHECK_RESULT(ctx.fill_all(c), BL_SUCCESS);
        }
        else if (mode == 1) {
          CHECK_RESULT(ctx.set_fill_style(c), BL_SUCCESS);
          CHECK_RESULT(ctx.fill_triangle(-100.0, -100.0, 300.0, -100.0, -100.0, 300.0), BL_SUCCESS);
        }
        else {
          // Stops described by 16-bit colors cannot be used in this case.
          if (hdr && mode == 2)
            continue;
          BLGradient gradient(BLLinearGradientValues(0.0, 0.0, 10.0, 0.0));
          CHECK_RESULT(mode == 2 ? gradient.add_stop(0.0, make_stop(0.0, c.r, c.g, c.b, c.a).rgba) : gradient.add_stop(0.0, c), BL_SUCCESS);
          CHECK_RESULT(ctx.fill_all(gradient), BL_SUCCESS);
        }
        CHECK_RESULT(ctx.end(), BL_SUCCESS);

        // Stops used by the third mode have 16 bits per component.
        double epsilon = mode == 2 ? 4e-5 : 1e-6;
        double max_error = 0.0;
        for (int y = 0; y < kSize; y++) {
          for (int x = 0; x < kSize; x++) {
            double e[4];
            expected_composition(e, BLCompOp(op), pixel_at(background, x, y), src, 1.0);
            max_error = std::max(max_error, composition_error(pixel_at(img, x, y), e));
          }
        }
        CHECK(max_error <= epsilon, "op=%u color=%zu mode=%d error=%g", op, i, mode, max_error);
      }
    }

    for (BLFormat format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 }) {
      BLImage src = make_random_image(kSize, kSize, format, 66);
      BLImage img;
      CHECK_RESULT(img.assign_deep(dst), BL_SUCCESS);
      BLContext ctx(img);
      CHECK_RESULT(ctx.set_comp_op(BLCompOp(op)), BL_SUCCESS);
      CHECK_RESULT(ctx.blit_image(BLPointI(0, 0), src), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);

      double max_error = 0.0;
      for (int y = 0; y < kSize; y++) {
        for (int x = 0; x < kSize; x++) {
          double e[4];
          expected_composition(e, BLCompOp(op), pixel_at(dst, x, y), source_pixel_at(src, x, y), 1.0);
          max_error = std::max(max_error, composition_error(pixel_at(img, x, y), e));
        }
      }
      CHECK(max_error <= 1e-6, "op=%u format=%u error=%g", op, uint32_t(format), max_error);
    }
  }
}

// Tests that no combination of unusual colors and alphas produces NaN, infinity, or alpha that is outside of [0, 1].
static void test_operator_edge_cases() {
  printf("Testing composition operators with unusual colors\n");

  static const float values[] = { 0.0f, -1.0f, -1e-30f, 1e-40f, 1e-30f, 1e-7f, 0.25f, 0.5f, 0.99999994f, 1.0f, 1.0000001f, 2.0f, 1e6f };
  static const float alphas[] = { 0.0f, 1e-40f, 1e-30f, 1e-7f, 0.5f, 0.99999994f, 1.0f };
  constexpr int kCount = 13 * 7;

  BLImage src = make_image(kCount, kCount);
  BLImage dst = make_image(kCount, kCount);
  for (int i = 0; i < 2; i++) {
    BLImageData data;
    CHECK_RESULT((i ? dst : src).make_mutable(&data), BL_SUCCESS);
    for (int y = 0; y < kCount; y++) {
      for (int x = 0; x < kCount; x++) {
        int index = i ? y : x;
        Pixel p { values[index % 13], values[(index + 5) % 13], values[(index + 9) % 13], alphas[index / 13] };
        memcpy(static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride + x * 16, &p, 16);
      }
    }
  }

  for (uint32_t op = 0; op < kCompOpCount; op++) {
    for (double alpha : { 1.0, 0.3, 1e-7, 0.0 }) {
      BLImage img;
      CHECK_RESULT(img.assign_deep(dst), BL_SUCCESS);
      BLContext ctx(img);
      CHECK_RESULT(ctx.set_comp_op(BLCompOp(op)), BL_SUCCESS);
      CHECK_RESULT(ctx.set_global_alpha(alpha), BL_SUCCESS);
      CHECK_RESULT(ctx.blit_image(BLPointI(0, 0), src), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);

      size_t bad = 0;
      for (int y = 0; y < kCount; y++) {
        for (int x = 0; x < kCount; x++) {
          Pixel p = pixel_at(img, x, y);
          bad += !(std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b) && p.a >= 0.0f && p.a <= 1.0f);
        }
      }
      CHECK(bad == 0, "op=%u alpha=%g has %zu bad pixels", op, alpha, bad);
      if (alpha == 0.0)
        CHECK(img.equals(dst), "op=%u changed the destination", op);
    }
  }
}

// Tests that fully covered pixels replace the destination even if it's not finite. Pixels next to an edge are composited
// with a mask per pixel, so this is not the same as filling a rectangle.
static void test_src_copy_over_infinity() {
  printf("Testing SRC_COPY over a destination that is not finite\n");

  BLRgba color(0.25f, 0.5f, 0.75f, 1.0f);
  BLImage coverage = make_image(64, 64);
  BLImage img = make_image(64, 64);

  BLImageData data;
  CHECK_RESULT(img.make_mutable(&data), BL_SUCCESS);
  for (int y = 0; y < 64; y++) {
    for (int x = 0; x < 64; x++) {
      Pixel p { INFINITY, -INFINITY, NAN, 1.0f };
      memcpy(static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride + x * 16, &p, 16);
    }
  }

  for (BLImage* target : { &coverage, &img }) {
    BLContext ctx(*target);
    CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_COPY), BL_SUCCESS);
    CHECK_RESULT(ctx.fill_circle(BLCircle(32.3, 31.6, 27.4), color), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);
  }

  int covered = 0;
  int bad = 0;
  for (int y = 0; y < 64; y++) {
    for (int x = 0; x < 64; x++) {
      if (pixel_at(coverage, x, y).a != 1.0f)
        continue;
      Pixel p = pixel_at(img, x, y);
      covered++;
      bad += !(p.r == color.r && p.g == color.g && p.b == color.b && p.a == color.a);
    }
  }
  CHECK(covered > 2000 && bad == 0, "%d of %d covered pixels are wrong", bad, covered);
}

// Compares all operators with JIT compiled 8-bit pipelines, other 8-bit pipelines only implement few operators.
//
// NOTE: Bytes of XRGB32 pixels that are not used must be 0xFF here as some JIT compiled pipelines use them as alpha.
static void test_operators_vs_jit() {
  printf("Testing all composition operators against 8-bit JIT pipelines\n");

  constexpr int kSize = 256;
  int max_diff = 0;

  for (uint32_t op = 0; op < kCompOpCount; op++) {
    for (BLFormat format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32 }) {
      BLImage src = make_random_image(kSize, kSize, format, 77);
      BLImage dst = make_random_image(kSize, kSize, BL_FORMAT_PRGB32, 88);
      BLImage out[2] = { dst, make_image(kSize, kSize) };

      if (format == BL_FORMAT_XRGB32) {
        BLImageData data;
        CHECK_RESULT(src.make_mutable(&data), BL_SUCCESS);
        for (int y = 0; y < kSize; y++)
          for (int x = 0; x < kSize; x++)
            static_cast<uint8_t*>(data.pixel_data)[intptr_t(y) * data.stride + x * 4 + (BL_BYTE_ORDER == 1234 ? 3 : 0)] = 0xFFu;
      }

      for (int i = 0; i < 2; i++) {
        BLContext ctx(out[i]);
        if (i) {
          CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_COPY), BL_SUCCESS);
          CHECK_RESULT(ctx.blit_image(BLPointI(0, 0), dst), BL_SUCCESS);
        }
        CHECK_RESULT(ctx.set_comp_op(BLCompOp(op)), BL_SUCCESS);
        BLResult result = ctx.blit_image(BLPointI(0, 0), src);
        if (!i && result == BL_ERROR_NOT_IMPLEMENTED) {
          printf("  skipped (JIT is not available)\n");
          return;
        }
        CHECK_RESULT(result, BL_SUCCESS);
        CHECK_RESULT(ctx.end(), BL_SUCCESS);
      }

      double diff = 0.0;
      for (int y = 0; y < kSize; y++) {
        for (int x = 0; x < kSize; x++) {
          Pixel a = source_pixel_at(out[0], x, y);
          Pixel b = pixel_at(out[1], x, y);

          // Only 8-bit pipelines clamp the result of PLUS.
          if (op == BL_COMP_OP_PLUS)
            b = Pixel{std::min(b.r, 1.0f), std::min(b.g, 1.0f), std::min(b.b, 1.0f), b.a};

          double e[4] = { a.r, a.g, a.b, a.a };
          diff = std::max(diff, composition_error(b, e) * 255.0);
        }
      }
      max_diff = std::max(max_diff, int(std::ceil(diff - 1e-3)));
      CHECK(diff <= 2.0, "op=%u format=%u differs by %g", op, uint32_t(format), diff);
    }
  }
  printf("  max difference: %d\n", max_diff);
}

// Float Tests - Cross-Check
// =========================

// Scenes that use the rasterizer and aligned rectangles are followed by scenes that use fractional rectangles and masks.
static constexpr uint32_t kPathSceneCount = 5000;
static constexpr uint32_t kMaskSceneCount = 2000;

static BLImage render_scene(BLFormat format, int w, int h, uint64_t seed, BLFontFace& face, const BLImage& mask) {
  BLImage img = make_image(w, h, format);
  BLContextCreateInfo create_info {};
  create_info.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;

  BLContext ctx(img, create_info);
  BLRandom rnd(seed);

  // Both contexts must approximate curves the same way (8-bit contexts always use the default simplify tolerance).
  BLApproximationOptions approximation_options = bl_default_approximation_options;
  approximation_options.flatten_tolerance = 0.01;
  CHECK_RESULT(ctx.set_approximation_options(approximation_options), BL_SUCCESS);

  // NOTE: These must never be called twice by a single expression as the order of evaluation would be unspecified.
  auto rand_color = [&](bool opaque) { return BLRgba32(uint32_t(rnd.next_uint32()) | (opaque ? 0xFF000000u : 0u)); };
  auto x = [&]() { return rnd.next_double() * (w + 40) - 20; };
  auto y = [&]() { return rnd.next_double() * (h + 40) - 20; };

  CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
  CHECK_RESULT(ctx.fill_all(rand_color((seed & 1) != 0)), BL_SUCCESS);

  // Only a single operation is used as rounding errors of 8-bit pipelines accumulate.
  static const BLCompOp ops[] = { BL_COMP_OP_SRC_OVER, BL_COMP_OP_SRC_COPY, BL_COMP_OP_SRC_OVER, BL_COMP_OP_CLEAR };
  ctx.set_comp_op(ops[(seed / 8) % 4]);
  ctx.set_fill_rule(rnd.next_uint32() & 1 ? BL_FILL_RULE_EVEN_ODD : BL_FILL_RULE_NON_ZERO);

  // Quantized to 8 bits, because that's what the 8-bit rendering context does.
  if (seed & 2)
    ctx.set_global_alpha(double(rnd.next_uint32() & 0xFF) / 255.0);

  BLRgba32 color = rand_color((seed & 4) != 0);
  BLResult result = BL_SUCCESS;

  switch (seed < kPathSceneCount ? seed % 7 : 7 + seed % 2) {
    case 0: {
      int rx = int(x()), ry = int(y());
      int rw = 1 + int(rnd.next_double() * w), rh = 1 + int(rnd.next_double() * h);
      result = ctx.fill_rect(BLRectI(rx, ry, rw, rh), color);
      break;
    }

    case 1: {
      BLPoint pts[12];
      for (BLPoint& p : pts) {
        p.x = x();
        p.y = y();
      }
      result = ctx.fill_polygon(pts, 12, color);
      break;
    }

    case 2: {
      BLPath path;
      double sx = x(), sy = y();
      path.move_to(sx, sy);
      for (int i = 0; i < 6; i++) {
        double x0 = x(), y0 = y(), x1 = x(), y1 = y(), x2 = x(), y2 = y();
        path.cubic_to(x0, y0, x1, y1, x2, y2);
      }
      ctx.set_fill_style(color);
      result = ctx.fill_path(path);
      break;
    }

    case 3: {
      ctx.set_stroke_width(0.2 + rnd.next_double() * 10.0);
      double cx = x(), cy = y();
      result = ctx.stroke_circle(cx, cy, 5.0 + rnd.next_double() * w * 0.5, color);
      break;
    }

    case 4: {
      BLFont font;
      CHECK_RESULT(font.create_from_face(face, 8.0f + float(rnd.next_double()) * 40.0f), BL_SUCCESS);
      double tx = x() * 0.25, ty = 20.0 + rnd.next_double() * (h - 20);
      result = ctx.fill_utf8_text(BLPoint(tx, ty), font, "Float gjpq 0123", SIZE_MAX, color);
      break;
    }

    case 5: {
      ctx.rotate(rnd.next_double(), w * 0.5, h * 0.5);
      result = ctx.fill_rect(BLRect(w * 0.25, h * 0.25, w * 0.4, h * 0.4), color);
      break;
    }

    case 7: {
      double rx = x(), ry = y();
      double rw = 0.1 + rnd.next_double() * w, rh = 0.1 + rnd.next_double() * h;
      result = ctx.fill_rect(BLRect(rx, ry, rw, rh), color);
      break;
    }

    case 8: {
      int mx = int(x()), my = int(y());
      result = ctx.fill_mask(BLPointI(mx, my), mask, color);
      break;
    }

    default: {
      ctx.clip_to_rect(BLRectI(w / 5, h / 5, w / 2 + 1, h / 2 + 1));
      double cx = x(), cy = y();
      result = ctx.fill_circle(cx, cy, rnd.next_double() * w, color);
      break;
    }
  }

  CHECK_RESULT(result, BL_SUCCESS);
  CHECK_RESULT(ctx.end(), BL_SUCCESS);
  return img;
}

static void test_cross_check() {
  printf("Testing solid fills against an 8-bit rendering context\n");

  BLFontData font_data;
  BLFontFace face;
  CHECK_RESULT(font_data.create_from_data(resource_abeezee_regular_ttf, sizeof(resource_abeezee_regular_ttf)), BL_SUCCESS);
  CHECK_RESULT(face.create_from_data(font_data, 0), BL_SUCCESS);

  BLImage mask = make_a8_mask(150, 130, 0x2222);

  // NOTE: The 8-bit context truncates coordinates to 1/256 of a pixel, so its coverage alone can be wrong by 4 levels (see
  // `test_polygon_coverage()`). In addition, it truncates coverage twice (when it's calculated and when it's multiplied by
  // alpha) and rounds colors multiple times. So a difference of 3 or more is tolerated if it's exceptional. If there are
  // more of them, verify which context is wrong first.
  constexpr int kMaxDiff = 5;
  constexpr size_t kMaxExceptionalCount = 1000;
  int max_diff = 0;
  size_t histogram[4] {};

  for (uint32_t seed = 0; seed < kPathSceneCount + kMaskSceneCount; seed++) {
    BLRandom size_rnd(seed + 99999u);
    int w = 20 + int(size_rnd.next_uint32() % 300u);
    int h = 20 + int(size_rnd.next_uint32() % 200u);

    BLImage a = render_scene(BL_FORMAT_PRGB32, w, h, seed, face, mask);
    BLImage b = render_scene(BL_FORMAT_PRGB128F, w, h, seed, face, mask);
    CHECK_RESULT(b.convert(BL_FORMAT_PRGB32), BL_SUCCESS);

    BLImageData ad, bd;
    a.get_data(&ad);
    b.get_data(&bd);

    int scene_diff = 0;
    for (int y = 0; y < h; y++) {
      const uint8_t* ap = static_cast<const uint8_t*>(ad.pixel_data) + y * ad.stride;
      const uint8_t* bp = static_cast<const uint8_t*>(bd.pixel_data) + y * bd.stride;
      for (int x = 0; x < w * 4; x++) {
        int diff = std::abs(int(ap[x]) - int(bp[x]));
        scene_diff = std::max(scene_diff, diff);
        histogram[std::min(diff, 3)]++;
      }
    }

    max_diff = std::max(max_diff, scene_diff);
    CHECK(scene_diff <= kMaxDiff, "seed=%u size=%dx%d differs by %d", seed, w, h, scene_diff);
  }

  CHECK(histogram[3] <= kMaxExceptionalCount, "%zu components differ by 3 or more", histogram[3]);
  printf("  max=%d, components that differ by 0: %zu, 1: %zu, 2: %zu, more: %zu\n", max_diff, histogram[0], histogram[1], histogram[2], histogram[3]);
}

// Float Tests - Targets
// =====================

static void test_external_target() {
  printf("Testing external pixel data\n");

  // Unaligned data having a padding between scanlines, stored either top to bottom or bottom to top.
  constexpr int kW = 37;
  constexpr int kH = 70;
  constexpr intptr_t kStride = kW * 16 + 20;

  BLImage reference = make_image(kW, kH);
  auto render = [](BLImage& img) {
    BLContext ctx(img);
    CHECK_RESULT(ctx.clear_all(), BL_SUCCESS);
    CHECK_RESULT(ctx.fill_circle(18.0, 35.0, 30.0, BLRgba(2.0f, 1.0f, 0.5f, 0.5f)), BL_SUCCESS);
    CHECK_RESULT(ctx.fill_rect(BLRectI(5, 5, 20, 60), BLRgba(0.1f, 0.2f, 0.3f, 0.4f)), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);
  };
  render(reference);

  for (int bottom_up = 0; bottom_up < 2; bottom_up++) {
    std::vector<uint8_t> buffer(size_t(kStride) * kH + 64, uint8_t(0xAB));
    uint8_t* first = buffer.data() + 4 + (bottom_up ? kStride * (kH - 1) : 0);

    BLImage img;
    CHECK_RESULT(img.create_from_data(kW, kH, BL_FORMAT_PRGB128F, first, bottom_up ? -kStride : kStride), BL_SUCCESS);
    render(img);
    CHECK(img.equals(reference), "bottom_up=%d", bottom_up);

    // Such data can be used as a source as well.
    BLImage copy = make_image(kW, kH);
    BLContext ctx(copy);
    CHECK_RESULT(ctx.blit_image(BLPointI(0, 0), img), BL_SUCCESS);
    CHECK_RESULT(ctx.end(), BL_SUCCESS);
    CHECK(copy.equals(reference), "bottom_up=%d", bottom_up);

    bool padding_ok = true;
    for (int y = 0; y < kH; y++)
      for (int x = kW * 16; x < kStride; x++)
        padding_ok &= buffer[size_t(4 + y * kStride + x)] == 0xAB;
    for (int i = 0; i < 4; i++)
      padding_ok &= buffer[size_t(i)] == 0xAB;
    CHECK(padding_ok, "bottom_up=%d", bottom_up);
  }
}

// Float Tests - 8-Bit Targets
// ===========================

static const BLFormat target_formats[] = { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 };

// Floating point images don't use JIT, but they must work in contexts that use it.
static const uint32_t jit_flags[] = { BL_CONTEXT_CREATE_NO_FLAGS, BL_CONTEXT_CREATE_FLAG_DISABLE_JIT };

static BLImage converted(const BLImage& src, BLFormat format) {
  BLImage img(src);
  CHECK_RESULT(img.convert(format), BL_SUCCESS);
  return img;
}

// Compares all pixels bit by bit, including bits that are not used by the format.
static size_t count_mismatches(const BLImage& a, const BLImage& b) {
  BLImageData da, db;
  a.get_data(&da);
  b.get_data(&db);

  size_t bpp = a.depth() / 8u;
  size_t mismatches = 0;
  for (int y = 0; y < a.height(); y++) {
    for (int x = 0; x < a.width(); x++) {
      const uint8_t* pa = static_cast<const uint8_t*>(da.pixel_data) + intptr_t(y) * da.stride + size_t(x) * bpp;
      const uint8_t* pb = static_cast<const uint8_t*>(db.pixel_data) + intptr_t(y) * db.stride + size_t(x) * bpp;
      mismatches += memcmp(pa, pb, bpp) != 0;
    }
  }
  return mismatches;
}

static uint32_t pixel32_at(const BLImage& img, int x, int y) {
  BLImageData data;
  img.get_data(&data);

  uint32_t v;
  memcpy(&v, static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride + size_t(x) * 4u, 4);
  return v;
}

static void set_pixel(BLImage& img, int x, int y, const Pixel& p) {
  BLImageData data;
  CHECK_RESULT(img.make_mutable(&data), BL_SUCCESS);
  memcpy(static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride + size_t(x) * sizeof(Pixel), &p, sizeof(Pixel));
}

// Returns an image that has special values in all components, including alpha.
static BLImage make_special_image(int w, int h, uint64_t seed) {
  static const float special[] = {
    0.0f, -0.0f, -1.0f, 1e-40f, 0.5f / 255.0f, 254.5f / 255.0f, 1.0f, 1.5f, 1e30f,
    std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN()
  };

  BLImage img = make_random_image(w, h, BL_FORMAT_PRGB128F, seed);
  BLRandom rnd(seed);
  for (int y = 0; y < h; y++) {
    for (int x = 0; x < w; x++) {
      Pixel p = pixel_at(img, x, y);
      float* components[] = { &p.r, &p.g, &p.b, &p.a };
      *components[rnd.next_uint32() % 4u] = special[rnd.next_uint32() % (sizeof(special) / sizeof(special[0]))];
      set_pixel(img, x, y, p);
    }
  }
  return img;
}

static void test_8bit_target_src_copy() {
  printf("Testing floating point images copied into 8-bit targets\n");

  constexpr int kW = 150;
  constexpr int kH = 40;
  BLImage src = make_special_image(kW, kH, 123);

  for (BLFormat format : target_formats) {
    BLImage expected = converted(src, format);
    for (uint32_t flags : jit_flags) {
      for (uint32_t thread_count = 0; thread_count <= 2; thread_count += 2) {
        for (int mode = 0; mode < 5; mode++) {
          BLContextCreateInfo create_info {};
          create_info.flags = flags;
          create_info.thread_count = thread_count;

          BLImage img = make_image(kW, kH, format);
          BLContext ctx(img, create_info);
          CHECK_RESULT(ctx.fill_all(BLRgba32(0xFF80C0FFu)), BL_SUCCESS);
          CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_COPY), BL_SUCCESS);

          switch (mode) {
            case 0: CHECK_RESULT(ctx.blit_image(BLPointI(0, 0), src), BL_SUCCESS); break;
            case 1: CHECK_RESULT(ctx.blit_image(BLPoint(0.0, 0.0), src), BL_SUCCESS); break;
            case 2: CHECK_RESULT(ctx.blit_image(BLRect(0.0, 0.0, kW, kH), src), BL_SUCCESS); break;
            case 3: CHECK_RESULT(ctx.fill_all(BLPattern(src)), BL_SUCCESS); break;
            default:
              CHECK_RESULT(ctx.set_fill_style(BLPattern(src)), BL_SUCCESS);
              CHECK_RESULT(ctx.fill_triangle(-100.0, -100.0, 900.0, -100.0, -100.0, 900.0), BL_SUCCESS);
              break;
          }
          CHECK_RESULT(ctx.end(), BL_SUCCESS);

          size_t mismatches = count_mismatches(img, expected);
          CHECK(mismatches == 0, "format=%d flags=%u threads=%u mode=%d - %zu pixels are wrong", int(format), flags, thread_count, mode, mismatches);
        }
      }
    }
  }
}

static void test_8bit_target_operators() {
  printf("Testing floating point images drawn into 8-bit targets by all operators against double precision\n");

  constexpr int kSize = 200;
  double worst = 0.0;

  for (BLFormat format : target_formats) {
    for (int hdr = 0; hdr < 2; hdr++) {
      // Colors that are outside of [0, 1] are only well defined by operators that don't blend.
      BLImage dst = converted(make_operator_image(kSize, kSize, 11), format);
      BLImage src = hdr ? make_random_image(kSize, kSize, BL_FORMAT_PRGB128F, 22) : make_operator_image(kSize, kSize, 22);
      BLImage mask = make_a8_mask(kSize, kSize, 33);
      uint32_t op_count = hdr ? uint32_t(BL_COMP_OP_MULTIPLY) : kCompOpCount;

      for (uint32_t op = 0; op < op_count; op++) {
        for (int mode = 0; mode < 6; mode++) {
          BLImage img;
          CHECK_RESULT(img.assign_deep(dst), BL_SUCCESS);

          // 8-bit targets round alpha to 8 bits, so use one that is representable.
          double alpha = mode & 1 ? 0.6 : 1.0;
          BLContext ctx(img);
          CHECK_RESULT(ctx.set_comp_op(BLCompOp(op)), BL_SUCCESS);
          CHECK_RESULT(ctx.set_global_alpha(alpha), BL_SUCCESS);
          CHECK_RESULT(ctx.set_fill_style(BLPattern(src)), BL_SUCCESS);

          if (mode < 2)
            CHECK_RESULT(ctx.blit_image(BLPointI(0, 0), src), BL_SUCCESS);
          else if (mode < 4)
            CHECK_RESULT(ctx.fill_mask(BLPointI(0, 0), mask), BL_SUCCESS);
          else
            CHECK_RESULT(ctx.fill_triangle(-100.0, -100.0, 900.0, -100.0, -100.0, 900.0), BL_SUCCESS);
          CHECK_RESULT(ctx.end(), BL_SUCCESS);

          double max_error = 0.0;
          for (int y = 0; y < kSize; y++) {
            for (int x = 0; x < kSize; x++) {
              double m = alpha;
              if (mode == 2 || mode == 3)
                m *= double(source_pixel_at(mask, x, y).a);

              double e[4];
              expected_composition(e, BLCompOp(op), source_pixel_at(dst, x, y), pixel_at(src, x, y), m);
              for (double& v : e)
                v = std::min(std::max(v, 0.0), 1.0) * 255.0;

              Pixel p = source_pixel_at(img, x, y);
              double v[4] = { p.r * 255.0, p.g * 255.0, p.b * 255.0, p.a * 255.0 };

              // XRGB32 has no alpha and A8 has no color.
              if (format != BL_FORMAT_XRGB32)
                max_error = std::max(max_error, std::abs(v[3] - e[3]));
              if (format != BL_FORMAT_A8)
                for (int i = 0; i < 3; i++)
                  max_error = std::max(max_error, std::abs(v[i] - (format == BL_FORMAT_PRGB32 ? std::min(e[i], e[3]) : e[i])));
            }
          }
          worst = std::max(worst, max_error);

          // It must be the nearest value, CLEAR doesn't use floating point pipelines.
          double limit = op == BL_COMP_OP_CLEAR ? 1.001 : 0.501;
          CHECK(max_error <= limit, "format=%d op=%u mode=%d hdr=%d error=%g", int(format), op, mode, hdr, max_error);
        }
      }
    }
  }
  printf("  max error: %g of 255\n", worst);
}

static void test_8bit_target_transform() {
  printf("Testing transformed floating point images drawn into 8-bit targets\n");

  constexpr int kW = 130;
  constexpr int kH = 60;
  BLRandom rnd(0x5432);

  // The same pixels must be fetched as if the target was floating point.
  for (int n = 0; n < 432; n++) {
    BLFormat format = target_formats[n % 3];
    int w = 1 + int(rnd.next_uint32() % 60u);
    int h = 1 + int(rnd.next_uint32() % 60u);
    BLImage src = make_random_image(w, h, BL_FORMAT_PRGB128F, uint64_t(n));
    BLMatrix2D m = random_pattern_transform(rnd, n / 18);
    BLPattern pattern(src, BLRectI(0, 0, w, h), extend_modes[n % 9].mode, m);
    double tx = rnd.next_double() * -5.0;
    double ty = rnd.next_double() * -5.0;

    BLImage out[2] = { make_image(kW, kH), make_image(kW, kH, format) };
    for (BLImage& img : out) {
      BLContext ctx(img);
      CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_COPY), BL_SUCCESS);
      CHECK_RESULT(ctx.set_pattern_quality(n & 1 ? BL_PATTERN_QUALITY_NEAREST : BL_PATTERN_QUALITY_BILINEAR), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_all(pattern), BL_SUCCESS);

      // Edges of these images are outside of the clip box, so the result doesn't depend on antialiasing.
      CHECK_RESULT(ctx.clip_to_rect(BLRectI(0, 0, kW / 2, kH / 2)), BL_SUCCESS);
      if (n % 4 == 0)
        CHECK_RESULT(ctx.blit_image(BLRect(tx, ty, kW + 10.0, kH + 10.0), src), BL_SUCCESS);
      else if (n % 4 == 1)
        CHECK_RESULT(ctx.blit_image(BLRectI(-3, -4, kW, kH), src), BL_SUCCESS);

      CHECK_RESULT(ctx.end(), BL_SUCCESS);
    }

    size_t mismatches = count_mismatches(out[1], converted(out[0], format));
    CHECK(mismatches == 0, "n=%d format=%d - %zu pixels are wrong", n, int(format), mismatches);
  }

  // Images that are only translated must not be positioned in 1/256 of a pixel.
  BLImage src = make_random_image(100, 50, BL_FORMAT_PRGB128F, 9);
  for (double offset : { 0.001, 0.25, 0.4983, 0.9999 }) {
    BLImage out[2] = { make_image(80, 30), make_image(80, 30, BL_FORMAT_XRGB32) };
    for (BLImage& img : out) {
      BLContext ctx(img);
      CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_COPY), BL_SUCCESS);
      CHECK_RESULT(ctx.blit_image(BLPoint(-3.0 + offset, -4.0 + offset), src), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);
    }
    size_t mismatches = count_mismatches(out[1], converted(out[0], BL_FORMAT_XRGB32));
    CHECK(mismatches == 0, "offset=%g - %zu pixels are wrong", offset, mismatches);
  }
}

static void test_8bit_target_coverage() {
  printf("Testing coverage of floating point images drawn into 8-bit targets\n");

  constexpr int kSize = 100;
  BLImage white = make_image(kSize, kSize);
  for (int y = 0; y < kSize; y++)
    for (int x = 0; x < kSize; x++)
      set_pixel(white, x, y, Pixel{1.0f, 1.0f, 1.0f, 1.0f});

  BLPath star;
  star.move_to(50.0, 2.0);
  star.line_to(80.0, 95.0);
  star.line_to(3.0, 38.0);
  star.line_to(97.0, 38.0);
  star.line_to(20.0, 95.0);

  for (BLFormat format : target_formats) {
    for (uint32_t flags : jit_flags) {
      for (int mode = 0; mode < 7; mode++) {
        for (double alpha : { 1.0, 0.6 }) {
          // A white image must cover the same pixels as a white color, which is drawn by 8-bit pipelines.
          BLImage out[2] = { make_image(kSize, kSize, format), make_image(kSize, kSize, format) };
          for (int i = 0; i < 2; i++) {
            BLContextCreateInfo create_info {};
            create_info.flags = flags;

            BLContext ctx(out[i], create_info);
            if (i) {
              CHECK_RESULT(ctx.set_fill_style(BLPattern(white)), BL_SUCCESS);
              CHECK_RESULT(ctx.set_stroke_style(BLPattern(white)), BL_SUCCESS);
            }
            else {
              CHECK_RESULT(ctx.set_fill_style(BLRgba32(0xFFFFFFFFu)), BL_SUCCESS);
              CHECK_RESULT(ctx.set_stroke_style(BLRgba32(0xFFFFFFFFu)), BL_SUCCESS);
            }
            CHECK_RESULT(ctx.set_global_alpha(alpha), BL_SUCCESS);

            switch (mode) {
              case 0: CHECK_RESULT(ctx.fill_rect(BLRect(5.3, 5.6, 80.7, 80.1)), BL_SUCCESS); break;
              case 1: CHECK_RESULT(ctx.fill_rect(BLRect(5.3, 5.6, 0.5, 80.1)), BL_SUCCESS); break;
              case 2: CHECK_RESULT(ctx.fill_rect(BLRect(5.3, 5.6, 7.2, 0.3)), BL_SUCCESS); break;
              case 3: CHECK_RESULT(ctx.fill_circle(50.0, 50.0, 47.3), BL_SUCCESS); break;
              case 4: CHECK_RESULT(ctx.stroke_circle(50.0, 50.0, 47.3), BL_SUCCESS); break;
              default:
                CHECK_RESULT(ctx.set_fill_rule(mode == 5 ? BL_FILL_RULE_NON_ZERO : BL_FILL_RULE_EVEN_ODD), BL_SUCCESS);
                CHECK_RESULT(ctx.fill_path(star), BL_SUCCESS);
                break;
            }
            CHECK_RESULT(ctx.end(), BL_SUCCESS);
          }

          double max_diff = 0.0;
          for (int y = 0; y < kSize; y++)
            for (int x = 0; x < kSize; x++)
              max_diff = std::max(max_diff, std::abs(source_pixel_at(out[0], x, y).g - source_pixel_at(out[1], x, y).g) * 255.0);
          CHECK(max_diff <= 2.001, "format=%d flags=%u mode=%d alpha=%g differs by %g", int(format), flags, mode, alpha, max_diff);
        }
      }
    }
  }
}

static void test_8bit_target_special_pixels() {
  printf("Testing special pixels of floating point images drawn into 8-bit targets\n");

  // Glow has a color, but no alpha. Overexposed pixels must not be clamped before opacity is applied.
  struct Case { Pixel src; double alpha; uint32_t expected; };
  float inf = std::numeric_limits<float>::infinity();
  float nan = std::numeric_limits<float>::quiet_NaN();
  static const Case cases[] = {
    { Pixel{0.5f, 0.25f, 0.0f, 0.0f}, 1.0      , 0xFFC08040u },
    { Pixel{4.0f, 1.0f, 0.0f, 1.0f} , 64.0/255., 0xFFFF7030u },
    { Pixel{inf, -inf, nan, 1.0f}   , 1.0      , 0xFFFF0000u }
  };

  for (const Case& c : cases) {
    BLImage src = make_image(1, 1);
    set_pixel(src, 0, 0, c.src);
    for (BLFormat format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32 }) {
      BLImage img = make_image(4, 4, format);
      BLContext ctx(img);
      CHECK_RESULT(ctx.fill_all(BLRgba32(0xFF404040u)), BL_SUCCESS);
      CHECK_RESULT(ctx.set_global_alpha(c.alpha), BL_SUCCESS);
      CHECK_RESULT(ctx.blit_image(BLPointI(1, 1), src), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);
      CHECK(pixel32_at(img, 1, 1) == c.expected, "format=%d pixel=%08X expected=%08X", int(format), pixel32_at(img, 1, 1), c.expected);
      CHECK(pixel32_at(img, 2, 1) == 0xFF404040u, "format=%d pixel outside of the image was changed", int(format));
    }
  }

  // Pixels that are not covered must not change, not even if the source is not finite or if the target is not valid
  // (premultiplied color greater than alpha, random unused byte of XRGB32).
  constexpr int kSize = 60;
  BLImage src = make_image(kSize, kSize);
  for (int y = 0; y < kSize; y++)
    for (int x = 0; x < kSize; x++)
      set_pixel(src, x, y, Pixel{inf, nan, -inf, 0.5f});

  for (BLFormat format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32 }) {
    for (uint32_t op = 0; op < kCompOpCount; op++) {
      if (op == BL_COMP_OP_CLEAR)
        continue;

      BLImage img = make_random_image(kSize, kSize, BL_FORMAT_XRGB32, 5);
      BLImageData data;
      CHECK_RESULT(img.make_mutable(&data), BL_SUCCESS);

      BLImage target;
      CHECK_RESULT(target.create_from_data(kSize, kSize, format, data.pixel_data, data.stride), BL_SUCCESS);
      BLImage original;
      CHECK_RESULT(original.assign_deep(target), BL_SUCCESS);

      BLContext ctx(target);
      CHECK_RESULT(ctx.set_comp_op(BLCompOp(op)), BL_SUCCESS);
      CHECK_RESULT(ctx.set_fill_style(BLPattern(src)), BL_SUCCESS);
      CHECK_RESULT(ctx.fill_triangle(30.0, 5.0, 55.0, 50.0, 5.0, 50.0), BL_SUCCESS);
      CHECK_RESULT(ctx.end(), BL_SUCCESS);

      size_t changed = 0;
      for (int y = 0; y < kSize; y++) {
        // The triangle is wider at the bottom, one more pixel is allowed at each side.
        double half = y >= 4 && y < 51 ? (y + 1 - 5.0) * 25.0 / 45.0 + 1.0 : -1.0;
        for (int x = 0; x < kSize; x++)
          if (x + 1 < 30.0 - half || x > 30.0 + half)
            changed += pixel32_at(target, x, y) != pixel32_at(original, x, y);
      }
      CHECK(changed == 0, "format=%d op=%u - %zu pixels that are not covered were changed", int(format), op, changed);
    }
  }
}

static void test_8bit_target_threads() {
  printf("Testing floating point images drawn into 8-bit targets by multiple threads\n");

  constexpr int kW = 300;
  constexpr int kH = 260;
  BLImage mask = make_a8_mask(64, 64, 3);

  for (BLFormat format : target_formats) {
    for (uint32_t flags : jit_flags) {
      BLImage reference;
      for (uint32_t thread_count : thread_counts) {
        BLContextCreateInfo create_info {};
        create_info.flags = flags;
        create_info.thread_count = thread_count;

        BLImage img = make_image(kW, kH, format);
        BLContext ctx(img, create_info);
        BLRandom rnd(77);
        auto rand = [&](double lo, double hi) { return lo + rnd.next_double() * (hi - lo); };

        for (int n = 0; n < 400; n++) {
          // The image is released before it's used by worker threads. 8-bit images and colors are mixed with it.
          BLFormat src_format = n % 5 == 0 ? BL_FORMAT_PRGB32 : BL_FORMAT_PRGB128F;
          BLImage src = make_random_image(1 + int(rnd.next_uint32() % 50u), 1 + int(rnd.next_uint32() % 50u), src_format, uint64_t(n));
          double x = rand(-20.0, kW);
          double y = rand(-20.0, kH);

          // Only SRC_OVER and SRC_COPY are implemented by 8-bit pipelines if JIT is disabled.
          BLCompOp op = src_format == BL_FORMAT_PRGB32 ? BL_COMP_OP_SRC_OVER : BLCompOp(rnd.next_uint32() % kCompOpCount);
          CHECK_RESULT(ctx.set_comp_op(op), BL_SUCCESS);
          CHECK_RESULT(ctx.set_global_alpha(n & 1 ? rnd.next_double() : 1.0), BL_SUCCESS);

          switch (n % 7) {
            case 0: CHECK_RESULT(ctx.blit_image(BLPointI(int(x), int(y)), src), BL_SUCCESS); break;
            case 1: CHECK_RESULT(ctx.blit_image(BLPoint(x, y), src), BL_SUCCESS); break;
            case 2: CHECK_RESULT(ctx.blit_image(BLRect(x, y, rand(1.0, 200.0), rand(1.0, 200.0)), src), BL_SUCCESS); break;
            case 3: CHECK_RESULT(ctx.fill_circle(x, y, rand(1.0, 80.0), BLPattern(src)), BL_SUCCESS); break;
            case 4: CHECK_RESULT(ctx.fill_mask(BLPointI(int(x), int(y)), mask, BLPattern(src)), BL_SUCCESS); break;
            case 5: {
              CHECK_RESULT(ctx.set_stroke_style(BLPattern(src)), BL_SUCCESS);
              CHECK_RESULT(ctx.set_stroke_width(rand(0.5, 20.0)), BL_SUCCESS);
              CHECK_RESULT(ctx.stroke_line(x, y, rand(0.0, kW), rand(0.0, kH)), BL_SUCCESS);
              break;
            }
            default: {
              CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_OVER), BL_SUCCESS);
              CHECK_RESULT(ctx.fill_rect(BLRect(x, y, rand(1.0, 90.0), rand(1.0, 90.0)), BLRgba32(rnd.next_uint32())), BL_SUCCESS);
              break;
            }
          }
        }
        CHECK_RESULT(ctx.end(), BL_SUCCESS);

        if (thread_count == 0) {
          reference = img;
        }
        else {
          size_t mismatches = count_mismatches(img, reference);
          CHECK(mismatches == 0, "format=%d flags=%u threads=%u - %zu pixels are different", int(format), flags, thread_count, mismatches);
        }
      }
    }
  }
}

// Float Tests - Refusals
// ======================

static void test_refusals() {
  printf("Testing features that are not implemented\n");

  BLImage img = make_image(32, 32);

  // JIT options must be ignored.
  static const uint32_t flags[] = { 0, BL_CONTEXT_CREATE_FLAG_DISABLE_JIT, BL_CONTEXT_CREATE_FLAG_ISOLATED_JIT_RUNTIME };
  for (uint32_t f : flags) {
    for (uint32_t thread_count = 0; thread_count < 4; thread_count++) {
      BLContextCreateInfo create_info {};
      create_info.flags = f;
      create_info.thread_count = thread_count;

      BLContext ctx;
      CHECK_RESULT(ctx.begin(img, create_info), BL_SUCCESS);
    }
  }

  for (uint32_t thread_count = 0; thread_count <= 2; thread_count += 2) {
    BLContextCreateInfo create_info {};
    create_info.thread_count = thread_count;

    BLContext ctx(img, create_info);
    CHECK_RESULT(ctx.fill_all(BLRgba(0.25f, 0.5f, 0.75f, 1.0f)), BL_SUCCESS);
    BLImage reference;
    CHECK_RESULT(ctx.flush(BL_CONTEXT_FLUSH_SYNC), BL_SUCCESS);
    CHECK_RESULT(reference.assign_deep(img), BL_SUCCESS);

    BLImage images[] = { make_image(8, 8, BL_FORMAT_PRGB32), make_image(8, 8, BL_FORMAT_A8), make_image(8, 8) };
    BLRgba white(1.0f, 1.0f, 1.0f, 1.0f);

    // The second pass uses a non-integral transformation.
    for (int pass = 0; pass < 2; pass++) {
      for (const BLImage& src : images) {
        // Only aligned A8 masks are implemented.
        CHECK_RESULT(ctx.fill_mask(BLPoint(1.5, 1.5), src), BL_ERROR_NOT_IMPLEMENTED);
        if (src.format() != BL_FORMAT_A8 || pass) {
          CHECK_RESULT(ctx.fill_mask(BLPointI(1, 1), src), BL_ERROR_NOT_IMPLEMENTED);
          CHECK_RESULT(ctx.fill_mask(BLPoint(1.0, 1.0), src, white), BL_ERROR_NOT_IMPLEMENTED);
        }
      }

      CHECK_RESULT(ctx.flush(BL_CONTEXT_FLUSH_SYNC), BL_SUCCESS);
      CHECK(img.equals(reference), "pass=%d - the target was modified", pass);
      CHECK_RESULT(ctx.rotate(0.3), BL_SUCCESS);
    }

    // The context must stay usable after an error.
    CHECK_RESULT(ctx.reset_transform(), BL_SUCCESS);
    CHECK_RESULT(ctx.fill_triangle(-100.0, -100.0, 200.0, -100.0, -100.0, 200.0, white), BL_SUCCESS);
    CHECK_RESULT(ctx.flush(BL_CONTEXT_FLUSH_SYNC), BL_SUCCESS);
    CHECK_PIXEL(img, 20, 20, 1.0, 1.0, 1.0, 1.0, 0.0);
  }
}

static int run() {
  test_layering();
  test_color_range();
  test_operators();
  test_exact_coverage();
  test_fractional_rects();
  test_image_blit();
  test_image_transform();
  test_image_subpixel_translation();
  test_image_geometry();
  test_image_coverage();
  test_gradient_ramp();
  test_gradient_transform(false);
  test_gradient_transform(true);
  test_gradient_geometry();
  test_gradient_special_cases();
  test_gradient_float_stops();
  test_gradient_coverage();
  test_all_operators();
  test_operator_styles();
  test_operator_edge_cases();
  test_src_copy_over_infinity();
  test_operators_vs_jit();
  test_masks();
  test_threads();
  test_triangle_coverage();
  test_polygon_coverage();
  test_winding_number();
  test_large_targets();
  test_curve_coverage();
  test_approximation_options();
  test_cross_check();
  test_external_target();
  test_8bit_target_src_copy();
  test_8bit_target_operators();
  test_8bit_target_transform();
  test_8bit_target_coverage();
  test_8bit_target_special_pixels();
  test_8bit_target_threads();
  test_refusals();

  printf("%d checks, %d failures\n", check_count, failure_count);
  fflush(stdout);
  return failure_count ? 1 : 0;
}

} // {FloatTests}

int main() {
  BLRuntimeScope rt_scope;
  return FloatTests::run();
}
