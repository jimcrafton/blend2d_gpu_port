// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

// Tests rendering into floating point (BL_FORMAT_PRGB128F) targets.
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

// Calculates exact coverage of an arbitrary polygon by accumulating signed areas in double precision. The winding number
// must be -1, 0, or 1 everywhere.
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

  std::vector<double> finish() const {
    std::vector<double> out;
    for (int y = 0; y < _h; y++) {
      double cover = 0.0;
      for (int x = 0; x < _w; x++) {
        cover += _cells[size_t(y) * size_t(_w + 1) + size_t(x)];
        out.push_back(std::min(std::abs(cover), 1.0));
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
  CHECK(stats.mean() <= 0.0020, "mean error is %.6f", stats.mean());
  CHECK(stats.max <= 0.0100, "max error is %.6f", stats.max);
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
    { "fill   default"         , 0,  1.0, 0.0   , 0.0200 },
    { "fill   tolerance=0.0005", 0,  1.0, 0.0005, 0.0100 },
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

  // All coordinates are multiplies of 1/256, so the rasterizer doesn't round anything.
  static const double widths[] = { 1.0 / 256.0, 2.0 / 256.0, 0.25, 0.5, 255.0 / 256.0 };
  const BLFillRule rules[] = { BL_FILL_RULE_NON_ZERO, BL_FILL_RULE_EVEN_ODD };

  for (BLFillRule rule : rules) {
    for (double cw : widths) {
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
          CHECK_PIXEL(img, x, y, e, e, e, e, 0.0);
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
  static const double alphas[] = { 1.0, 0.7, 1.0 / 512.0 };

  BLRandom rnd(0x4321);
  const BLRgba color(4.0f, 0.5f, -0.25f, 1.0f);

  for (int n = 0; n < 1500; n++) {
    // Small rectangles are important, because edges can share the same pixel. Coordinates are multiplies of 1/256.
    int max_w = n % 3 == 0 ? 512 : kW * 256;
    int max_h = n % 5 <= 1 ? 512 : kH * 256;
    int x0 = int(rnd.next_uint32() % unsigned(kW * 256 - 1));
    int y0 = int(rnd.next_uint32() % unsigned(kH * 256 - 1));
    int x1 = std::min(x0 + 1 + int(rnd.next_uint32() % unsigned(max_w)), kW * 256);
    int y1 = std::min(y0 + 1 + int(rnd.next_uint32() % unsigned(max_h)), kH * 256);

    // Only some edges are fractional.
    if (n & 0x10) x0 &= ~0xFF;
    if (n & 0x20) x1 = (x1 + 0xFF) & ~0xFF;
    if (n & 0x40) y0 &= ~0xFF;
    if (n & 0x80) y1 = (y1 + 0xFF) & ~0xFF;

    BLRect rect(x0 / 256.0, y0 / 256.0, (x1 - x0) / 256.0, (y1 - y0) / 256.0);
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
      double cy = std::max(std::min(y + 1.0, y1 / 256.0) - std::max(double(y), y0 / 256.0), 0.0);
      for (int x = 0; x < kW; x++) {
        double cx = std::max(std::min(x + 1.0, x1 / 256.0) - std::max(double(x), x0 / 256.0), 0.0);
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
static BLImage render_mixed_scene(uint32_t thread_count, uint64_t seed, BLFontFace& face, const BLImage& mask) {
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

    switch (rnd.next_uint32() % 16u) {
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
      case 10: result = ctx.set_comp_op(rnd.next_uint32() % 4u ? BL_COMP_OP_SRC_OVER : BL_COMP_OP_SRC_COPY); break;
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

  for (uint32_t seed = 0; seed < 150; seed++) {
    BLImage reference = render_mixed_scene(0, seed, face, mask);
    for (uint32_t thread_count : thread_counts) {
      BLImage img = render_mixed_scene(thread_count, seed, face, mask);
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
      path.move_to(x(), y());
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

  // NOTE: The 8-bit context truncates coverage twice (when it's calculated and when it's multiplied by alpha) and rounds
  // colors multiple times. In very rare cases these errors add up to more than 2.5 levels - for example the component that
  // differs by 3 (seed=2144) should be 90.56, but it's 88 in the 8-bit context. So a difference of 3 is only tolerated if
  // it's exceptional. If there are more of them, verify which context is wrong first.
  constexpr size_t kMaxExceptionalCount = 4;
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
    CHECK(scene_diff <= 3, "seed=%u size=%dx%d differs by %d", seed, w, h, scene_diff);
  }

  CHECK(histogram[3] <= kMaxExceptionalCount, "%zu components differ by 3", histogram[3]);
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

    bool padding_ok = true;
    for (int y = 0; y < kH; y++)
      for (int x = kW * 16; x < kStride; x++)
        padding_ok &= buffer[size_t(4 + y * kStride + x)] == 0xAB;
    for (int i = 0; i < 4; i++)
      padding_ok &= buffer[size_t(i)] == 0xAB;
    CHECK(padding_ok, "bottom_up=%d", bottom_up);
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
    BLGradient gradient(BLLinearGradientValues(0.0, 0.0, 32.0, 32.0));
    gradient.add_stop(0.0, BLRgba32(0xFF000000u));
    gradient.add_stop(1.0, BLRgba32(0xFFFFFFFFu));

    // The second pass uses a non-integral transformation.
    for (int pass = 0; pass < 2; pass++) {
      // Styles.
      CHECK_RESULT(ctx.set_fill_style(gradient), BL_ERROR_NOT_IMPLEMENTED);
      CHECK_RESULT(ctx.set_stroke_style(gradient), BL_ERROR_NOT_IMPLEMENTED);
      CHECK_RESULT(ctx.fill_all(gradient), BL_ERROR_NOT_IMPLEMENTED);
      CHECK_RESULT(ctx.stroke_line(1.0, 1.0, 30.0, 20.0, gradient), BL_ERROR_NOT_IMPLEMENTED);

      for (const BLImage& src : images) {
        BLPattern pattern(src);
        CHECK_RESULT(ctx.set_fill_style(pattern), BL_ERROR_NOT_IMPLEMENTED);
        CHECK_RESULT(ctx.fill_all(pattern), BL_ERROR_NOT_IMPLEMENTED);
        CHECK_RESULT(ctx.blit_image(BLPointI(1, 1), src), BL_ERROR_NOT_IMPLEMENTED);
        CHECK_RESULT(ctx.blit_image(BLPoint(1.5, 1.5), src), BL_ERROR_NOT_IMPLEMENTED);
        CHECK_RESULT(ctx.blit_image(BLRectI(1, 1, 20, 20), src), BL_ERROR_NOT_IMPLEMENTED);

        // Only aligned A8 masks are implemented.
        CHECK_RESULT(ctx.fill_mask(BLPoint(1.5, 1.5), src), BL_ERROR_NOT_IMPLEMENTED);
        if (src.format() != BL_FORMAT_A8 || pass) {
          CHECK_RESULT(ctx.fill_mask(BLPointI(1, 1), src), BL_ERROR_NOT_IMPLEMENTED);
          CHECK_RESULT(ctx.fill_mask(BLPoint(1.0, 1.0), src, white), BL_ERROR_NOT_IMPLEMENTED);
        }
      }

      // Operators - all except those that are simplified or implemented.
      for (uint32_t op = 0; op <= BL_COMP_OP_MAX_VALUE; op++) {
        bool ok = op == BL_COMP_OP_SRC_OVER || op == BL_COMP_OP_SRC_COPY || op == BL_COMP_OP_CLEAR || op == BL_COMP_OP_DST_COPY;
        if (ok)
          continue;

        CHECK_RESULT(ctx.set_comp_op(BLCompOp(op)), BL_SUCCESS);
        CHECK_RESULT(ctx.fill_all(white), BL_ERROR_NOT_IMPLEMENTED);
        CHECK_RESULT(ctx.fill_triangle(1.0, 1.0, 30.0, 1.0, 1.0, 30.0, white), BL_ERROR_NOT_IMPLEMENTED);
      }
      CHECK_RESULT(ctx.set_comp_op(BL_COMP_OP_SRC_OVER), BL_SUCCESS);

      CHECK_RESULT(ctx.flush(BL_CONTEXT_FLUSH_SYNC), BL_SUCCESS);
      CHECK(img.equals(reference), "pass=%d - the target was modified", pass);
      CHECK_RESULT(ctx.rotate(0.3), BL_SUCCESS);
    }

    // The context must stay usable after an error (refused paths have to be removed from the edge storage).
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
  test_masks();
  test_threads();
  test_triangle_coverage();
  test_curve_coverage();
  test_approximation_options();
  test_cross_check();
  test_external_target();
  test_refusals();

  printf("%d checks, %d failures\n", check_count, failure_count);
  return failure_count ? 1 : 0;
}

} // {FloatTests}

int main() {
  BLRuntimeScope rt_scope;
  return FloatTests::run();
}
