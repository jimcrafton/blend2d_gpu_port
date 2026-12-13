// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/core/context.h>
#include <blend2d/core/image.h>
#include <blend2d/d3d12/d3d12raster_p.h>

#include <math.h>
#include <string.h>

namespace bl {
namespace Tests {

using Microsoft::WRL::ComPtr;

static constexpr uint32_t kMaxSegments = 1u << 16;
static constexpr uint32_t kMaxEntries = 1u << 18;

// Both rasterizers flatten curves with this tolerance (pixels), so the comparison measures the rasterizer and not the
// flattening: an edge that is off by 0.05 pixel already shows as a difference of about 12 coverage levels.
static constexpr float kFlattenTolerance = 0.005f;

// bl::Tests - D3D12 Raster - Harness
// ==================================

struct RasterHarness {
  BLD3D12Device device;
  BLD3D12TransientMemory mem;
  BLD3D12FlattenPipeline flatten;
  BLD3D12BinningPipeline binning;
  BLD3D12RasterPipeline raster;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;

  bool init() noexcept {
    if (bl_d3d12_transient_init(&mem, &device, 16u * 1024u * 1024u, 32u * 1024u * 1024u) != BL_SUCCESS)
      return false;
    if (bl_d3d12_flatten_pipeline_init(&flatten, &device) != BL_SUCCESS)
      return false;
    if (bl_d3d12_binning_pipeline_init(&binning, &device) != BL_SUCCESS)
      return false;
    if (bl_d3d12_raster_pipeline_init(&raster, &device) != BL_SUCCESS)
      return false;
    if (FAILED(device.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
      return false;
    if (FAILED(device.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))))
      return false;
    return SUCCEEDED(list->Close());
  }

  // Fills `path` into `target` with the whole GPU pipeline and waits for it.
  BLResult draw(BLD3D12RenderTarget& target, const BLPath& path, BLFillRule fill_rule, uint32_t comp_op, uint32_t color) noexcept {
    if (FAILED(allocator->Reset()) || FAILED(list->Reset(allocator.Get(), nullptr)))
      return bl_make_error(BL_ERROR_INVALID_STATE);

    const BLPathView view = path.view();
    BLD3D12FlattenOutput flat {};
    BLD3D12BinningOutput bins {};
    BLD3D12RasterParams params { uint32_t(fill_rule), comp_op, color };

    BLResult result = bl_d3d12_flatten_path(&flatten, &mem, list.Get(), &view, kFlattenTolerance, kMaxSegments, &flat);
    if (result == BL_SUCCESS)
      result = bl_d3d12_bin_segments(&binning, &mem, list.Get(), &flat, target.width, target.height, kMaxEntries, &bins);
    if (result == BL_SUCCESS)
      result = bl_d3d12_raster_tiles(&raster, &mem, list.Get(), &flat, &bins, &target, &params);

    if (FAILED(list->Close()))
      return bl_make_error(BL_ERROR_INVALID_STATE);
    if (result != BL_SUCCESS)
      return result;

    ID3D12CommandList* lists[] = { list.Get() };
    device.command_queue->ExecuteCommandLists(1, lists);
    BL_PROPAGATE(bl_d3d12_transient_end_frame(&mem, nullptr));
    return bl_d3d12_device_wait_idle(&device);
  }
};

// bl::Tests - D3D12 Raster - Utilities
// ====================================

struct RasterRng {
  uint32_t state;
  uint32_t next() noexcept { state = state * 1664525u + 1013904223u; return state >> 8; }
  double range(double lo, double hi) noexcept { return lo + double(next() & 0xFFFFu) * ((hi - lo) / 65536.0); }
};

static void make_polygon(BLPath& path, uint32_t vertices, uint32_t seed, double x0, double y0, double x1, double y1) noexcept {
  RasterRng rng { seed };
  path.move_to(rng.range(x0, x1), rng.range(y0, y1));
  for (uint32_t i = 1; i < vertices; i++)
    path.line_to(rng.range(x0, x1), rng.range(y0, y1));
  path.close();
}

static void make_star(BLPath& path, double cx, double cy, double r, uint32_t points) noexcept {
  // Pentagram-like star: connect every second vertex, self intersecting.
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

static uint32_t div255(uint32_t x) noexcept {
  return ((x + 128u) * 257u) >> 16;
}

// Straight 8 bit channels to premultiplied 0xAARRGGBB.
static uint32_t premultiply(uint32_t a, uint32_t r, uint32_t g, uint32_t b) noexcept {
  return (a << 24) | (div255(r * a) << 16) | (div255(g * a) << 8) | div255(b * a);
}

// Renders the same fill with the CPU rasterizer into `image` (created here, starts transparent).
struct CpuReference {
  BLImage image;
  BLContext ctx;

  bool begin(uint32_t w, uint32_t h, BLFormat format) noexcept {
    if (image.create(int(w), int(h), format) != BL_SUCCESS)
      return false;
    if (ctx.begin(image) != BL_SUCCESS)
      return false;
    ctx.set_flatten_tolerance(double(kFlattenTolerance));
    ctx.set_comp_op(BL_COMP_OP_SRC_COPY);
    ctx.fill_all(BLRgba32(0u, 0u, 0u, 0u));
    ctx.set_comp_op(BL_COMP_OP_SRC_OVER);
    return true;
  }

  void fill(const BLPath& path, BLFillRule rule, BLCompOp op, uint32_t a, uint32_t r, uint32_t g, uint32_t b) noexcept {
    ctx.set_fill_rule(rule);
    ctx.set_comp_op(op);
    ctx.fill_path(path, BLRgba32(r, g, b, a));
  }

  void finish() noexcept { ctx.end(); }
};

struct Diff {
  uint32_t max_diff;
  uint32_t bad_pixels;     // Pixels with a channel difference above the tolerance.
  uint32_t first_x, first_y;
  uint32_t first_a, first_b;  // Pixel values of the first mismatch.
};

// Compares two images of the same size and format, per channel.
static Diff compare_images(const BLImageCore* a, const BLImageCore* b, uint32_t tolerance) noexcept {
  Diff d {};
  BLImageData da, db;
  if (bl_image_get_data(a, &da) != BL_SUCCESS || bl_image_get_data(b, &db) != BL_SUCCESS || da.size.w != db.size.w || da.size.h != db.size.h) {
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

// Draws `path` on both rasterizers and compares. Reports the maximum difference.
static bool compare_fill(RasterHarness& h, const BLPath& path, uint32_t w, uint32_t hgt, BLFillRule rule, uint32_t tolerance, const char* what) noexcept {
  CpuReference cpu;
  if (!cpu.begin(w, hgt, BL_FORMAT_PRGB32))
    return false;
  cpu.fill(path, rule, BL_COMP_OP_SRC_OVER, 255, 255, 255, 255);
  cpu.finish();

  BLD3D12RenderTarget target;
  BLImage gpu;
  if (bl_d3d12_render_target_init(&target, &h.device, w, hgt, BL_FORMAT_PRGB32) != BL_SUCCESS)
    return false;
  if (gpu.create(int(w), int(hgt), BL_FORMAT_PRGB32) != BL_SUCCESS)
    return false;
  if (h.draw(target, path, rule, BL_COMP_OP_SRC_OVER, 0xFFFFFFFFu) != BL_SUCCESS)
    return false;
  if (bl_d3d12_render_target_read_back(&target, &gpu) != BL_SUCCESS)
    return false;

  const Diff d = compare_images(&gpu, &cpu.image, tolerance);
  if (d.bad_pixels)
    INFO("%s (%ux%u): max diff %u, %u pixels above %u, first at (%u,%u)", what, w, hgt, d.max_diff, d.bad_pixels, tolerance, d.first_x, d.first_y);
  return d.bad_pixels == 0;
}

// bl::Tests - D3D12 Raster - Unit
// ===============================

UNIT(d3d12_raster, BL_TEST_GROUP_RENDERING_CONTEXT) {
  RasterHarness h;
  BLResult dr = bl_d3d12_device_create(&h.device);
  if (dr != BL_SUCCESS) {
    INFO("Skipped, no usable D3D12 hardware adapter (error 0x%08X)", unsigned(dr));
    return;
  }
  EXPECT_TRUE(h.init());

  // Maximum per channel difference to the CPU rasterizer that is accepted. Both compute exact area coverage, the CPU
  // snaps coordinates to 1/256 pixel and quantizes the coverage to 8 bits.
  const uint32_t kTol = 3;

  INFO("Axis aligned rectangles with fractional edges match the analytic coverage");
  {
    struct Rect { double x0, y0, x1, y1; };
    static const Rect rects[] = {
      { 3.0, 2.0, 21.0, 11.0 },        // Pixel aligned.
      { 3.25, 2.5, 20.75, 10.125 },    // Fractional on all sides.
      { 0.5, 0.5, 39.5, 29.5 },        // Almost the whole target.
      { 15.5, 15.5, 16.5, 16.5 },      // Straddles a tile corner.
      { 10.0, 4.0, 10.4, 25.0 },       // Thin vertical bar.
      { -5.0, -5.0, 12.5, 7.75 },      // Clipped by the top left corner.
      { 30.0, 20.0, 60.0, 50.0 }       // Clipped by the bottom right corner.
    };

    for (const Rect& r : rects) {
      BLPath path;
      path.add_box(BLBox(r.x0, r.y0, r.x1, r.y1));

      BLD3D12RenderTarget target;
      BLImage gpu;
      EXPECT_SUCCESS(bl_d3d12_render_target_init(&target, &h.device, 40, 30, BL_FORMAT_PRGB32));
      EXPECT_SUCCESS(gpu.create(40, 30, BL_FORMAT_PRGB32));
      EXPECT_SUCCESS(h.draw(target, path, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_OVER, 0xFFFFFFFFu));
      EXPECT_SUCCESS(bl_d3d12_render_target_read_back(&target, &gpu));

      BLImageData data;
      EXPECT_SUCCESS(gpu.get_data(&data));
      uint32_t worst = 0;
      int worst_x = 0, worst_y = 0;
      double worst_expected = 0.0, worst_got = 0.0;
      for (int y = 0; y < 30; y++) {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
        for (int x = 0; x < 40; x++) {
          const double ox = fmax(0.0, fmin(double(x + 1), r.x1) - fmax(double(x), r.x0));
          const double oy = fmax(0.0, fmin(double(y + 1), r.y1) - fmax(double(y), r.y0));
          const double expected = ox * oy * 255.0;
          const double got = double(row[x] >> 24);
          const uint32_t diff = uint32_t(fabs(got - expected) + 0.5);
          if (diff > worst) {
            worst = diff;
            worst_x = x;
            worst_y = y;
            worst_expected = expected;
            worst_got = got;
          }
        }
      }
      if (worst > 2u)
        INFO("Rect (%g,%g)-(%g,%g): worst diff %u at (%d,%d), expected alpha %.1f, got %.0f", r.x0, r.y0, r.x1, r.y1, worst, worst_x, worst_y, worst_expected, worst_got);
      EXPECT_LE(worst, 2u);
    }
  }

  INFO("Tile aligned geometry is exact");
  {
    BLPath path;
    path.add_box(BLBox(16, 16, 48, 32));

    BLD3D12RenderTarget target;
    BLImage gpu;
    EXPECT_SUCCESS(bl_d3d12_render_target_init(&target, &h.device, 64, 48, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(gpu.create(64, 48, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(h.draw(target, path, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_OVER, 0xFFFFFFFFu));
    EXPECT_SUCCESS(bl_d3d12_render_target_read_back(&target, &gpu));

    BLImageData data;
    EXPECT_SUCCESS(gpu.get_data(&data));
    uint32_t wrong = 0;
    for (int y = 0; y < 48; y++) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
      for (int x = 0; x < 64; x++) {
        const bool inside = x >= 16 && x < 48 && y >= 16 && y < 32;
        if (row[x] != (inside ? 0xFFFFFFFFu : 0u))
          wrong++;
      }
    }
    EXPECT_EQ(wrong, 0u);
  }

  INFO("Shapes through tile corners and along tile borders match the CPU rasterizer");
  {
    BLPath diagonal;
    diagonal.move_to(0, 0);
    diagonal.line_to(64, 64);
    diagonal.line_to(0, 64);
    diagonal.close();
    EXPECT_TRUE(compare_fill(h, diagonal, 64, 64, BL_FILL_RULE_NON_ZERO, kTol, "diagonal through tile corners"));

    BLPath anti;
    anti.move_to(64, 0);
    anti.line_to(0, 64);
    anti.line_to(64, 64);
    anti.close();
    EXPECT_TRUE(compare_fill(h, anti, 64, 64, BL_FILL_RULE_NON_ZERO, kTol, "anti diagonal through tile corners"));

    BLPath grid;
    grid.move_to(16, 16);
    grid.line_to(48, 16);
    grid.line_to(48, 48);
    grid.line_to(16, 48);
    grid.close();
    grid.move_to(32, 0);
    grid.line_to(64, 32);
    grid.line_to(32, 64);
    grid.line_to(0, 32);
    grid.close();
    EXPECT_TRUE(compare_fill(h, grid, 64, 64, BL_FILL_RULE_NON_ZERO, kTol, "diamond and square on tile borders, non-zero"));
    EXPECT_TRUE(compare_fill(h, grid, 64, 64, BL_FILL_RULE_EVEN_ODD, kTol, "diamond and square on tile borders, even-odd"));

    // Diagonals through many corners with a slope that is not 1.
    BLPath slopes;
    slopes.move_to(0, 0);
    slopes.line_to(96, 48);
    slopes.line_to(48, 96);
    slopes.line_to(0, 96);
    slopes.close();
    EXPECT_TRUE(compare_fill(h, slopes, 96, 96, BL_FILL_RULE_NON_ZERO, kTol, "slope 1/2 and 2 through tile corners"));
  }

  INFO("Self intersecting star, both fill rules");
  {
    BLPath star;
    make_star(star, 50, 50, 44, 5);
    EXPECT_TRUE(compare_fill(h, star, 100, 100, BL_FILL_RULE_NON_ZERO, kTol, "star non-zero"));
    EXPECT_TRUE(compare_fill(h, star, 100, 100, BL_FILL_RULE_EVEN_ODD, kTol, "star even-odd"));

    BLPath star7;
    make_star(star7, 170, 90, 80, 7);
    EXPECT_TRUE(compare_fill(h, star7, 333, 180, BL_FILL_RULE_NON_ZERO, kTol, "7 point star non-zero"));
    EXPECT_TRUE(compare_fill(h, star7, 333, 180, BL_FILL_RULE_EVEN_ODD, kTol, "7 point star even-odd"));
  }

  INFO("Circles (flattened curves) with and without a hole");
  {
    BLPath ring;
    ring.add_circle(BLCircle(64, 64, 50));
    ring.add_circle(BLCircle(64, 64, 22));
    EXPECT_TRUE(compare_fill(h, ring, 128, 128, BL_FILL_RULE_EVEN_ODD, kTol, "ring even-odd"));
    EXPECT_TRUE(compare_fill(h, ring, 128, 128, BL_FILL_RULE_NON_ZERO, kTol, "ring non-zero (same winding)"));
  }

  INFO("Random polygons on several target sizes, parts off screen on every side");
  {
    // 1100 and 2000 pixels are 69 and 125 tiles wide, so the backdrop scan needs more than one chunk of 64 tiles.
    static const uint32_t sizes[][2] = { {16, 16}, {17, 5}, {100, 100}, {333, 77}, {700, 500}, {1100, 200}, {2000, 100} };
    uint32_t seed = 11;
    for (const auto& size : sizes) {
      const double w = size[0], hgt = size[1];
      for (uint32_t i = 0; i < 3; i++) {
        BLPath path;
        make_polygon(path, 12, seed++, -0.3 * w, -0.3 * hgt, 1.3 * w, 1.3 * hgt);
        EXPECT_TRUE(compare_fill(h, path, size[0], size[1], BL_FILL_RULE_NON_ZERO, kTol, "random polygon non-zero"));
        EXPECT_TRUE(compare_fill(h, path, size[0], size[1], BL_FILL_RULE_EVEN_ODD, kTol, "random polygon even-odd"));
      }
    }
  }

  INFO("Integer coordinate polygons (many segments exactly through tile corners)");
  {
    RasterRng rng { 99 };
    for (uint32_t i = 0; i < 6; i++) {
      BLPath path;
      path.move_to(double(rng.next() % 9) * 16, double(rng.next() % 9) * 16);
      for (uint32_t v = 0; v < 8; v++)
        path.line_to(double(rng.next() % 9) * 16, double(rng.next() % 9) * 16);
      path.close();
      EXPECT_TRUE(compare_fill(h, path, 128, 128, BL_FILL_RULE_NON_ZERO, kTol, "tile corner polygon non-zero"));
      EXPECT_TRUE(compare_fill(h, path, 128, 128, BL_FILL_RULE_EVEN_ODD, kTol, "tile corner polygon even-odd"));
    }
  }

  INFO("Porter-Duff operators on a partially transparent, partially covered destination");
  {
    static const BLCompOp ops[] = {
      BL_COMP_OP_SRC_OVER, BL_COMP_OP_SRC_COPY, BL_COMP_OP_SRC_IN, BL_COMP_OP_SRC_OUT, BL_COMP_OP_SRC_ATOP,
      BL_COMP_OP_DST_OVER, BL_COMP_OP_DST_COPY, BL_COMP_OP_DST_IN, BL_COMP_OP_DST_OUT, BL_COMP_OP_DST_ATOP,
      BL_COMP_OP_XOR, BL_COMP_OP_CLEAR, BL_COMP_OP_PLUS
    };

    BLPath background, background2, shape;
    background.add_box(BLBox(4, 4, 76, 52));
    make_star(background2, 40, 28, 30, 5);
    make_star(shape, 44, 30, 34, 7);

    for (BLCompOp op : ops) {
      CpuReference cpu;
      EXPECT_TRUE(cpu.begin(80, 56, BL_FORMAT_PRGB32));
      cpu.fill(background, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_COPY, 160, 220, 60, 40);
      cpu.fill(background2, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_OVER, 200, 30, 90, 230);
      if (op == BL_COMP_OP_CLEAR) {
        // Blend2D's CPU CLEAR on a solid color path fill composites the style color (it behaves like SRC_COPY) instead
        // of its documented Dca' = Dca.(1 - m). SRC_COPY of transparent black is that documented formula.
        cpu.fill(shape, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_COPY, 0, 0, 0, 0);
      }
      else {
        cpu.fill(shape, BL_FILL_RULE_NON_ZERO, op, 150, 250, 200, 20);
      }
      cpu.finish();

      BLD3D12RenderTarget target;
      BLImage gpu;
      EXPECT_SUCCESS(bl_d3d12_render_target_init(&target, &h.device, 80, 56, BL_FORMAT_PRGB32));
      EXPECT_SUCCESS(gpu.create(80, 56, BL_FORMAT_PRGB32));
      EXPECT_SUCCESS(h.draw(target, background, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_COPY, premultiply(160, 220, 60, 40)));
      EXPECT_SUCCESS(h.draw(target, background2, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_OVER, premultiply(200, 30, 90, 230)));
      EXPECT_SUCCESS(h.draw(target, shape, BL_FILL_RULE_NON_ZERO, op, premultiply(150, 250, 200, 20)));
      EXPECT_SUCCESS(bl_d3d12_render_target_read_back(&target, &gpu));

      const Diff d = compare_images(&gpu, &cpu.image, 4);
      if (d.bad_pixels)
        INFO("comp op %u: max diff %u, %u pixels above 4, first at (%u,%u): gpu %08X, cpu %08X", unsigned(op), d.max_diff, d.bad_pixels, d.first_x, d.first_y, d.first_a, d.first_b);
      EXPECT_EQ(d.bad_pixels, 0u);
    }
  }

  INFO("XRGB32 targets keep their alpha opaque");
  {
    BLPath path;
    make_star(path, 30, 30, 26, 5);

    BLD3D12RenderTarget target;
    BLImage gpu;
    EXPECT_SUCCESS(bl_d3d12_render_target_init(&target, &h.device, 60, 60, BL_FORMAT_XRGB32));
    EXPECT_SUCCESS(gpu.create(60, 60, BL_FORMAT_XRGB32));
    EXPECT_SUCCESS(h.draw(target, path, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_COPY, 0xFF204080u));
    // Touches every pixel the star only partially covers with SRC_COPY, which would lower the alpha on a PRGB32 target.
    EXPECT_SUCCESS(bl_d3d12_render_target_read_back(&target, &gpu));

    BLImageData data;
    EXPECT_SUCCESS(gpu.get_data(&data));
    uint32_t translucent = 0;
    for (int y = 0; y < 60; y++) {
      const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
      for (int x = 0; x < 60; x++) {
        if (row[x] != 0 && (row[x] >> 24) != 0xFFu)
          translucent++;
      }
    }
    EXPECT_EQ(translucent, 0u);
  }

  INFO("Empty paths and invalid arguments");
  {
    BLD3D12RenderTarget target;
    EXPECT_SUCCESS(bl_d3d12_render_target_init(&target, &h.device, 32, 32, BL_FORMAT_PRGB32));

    BLPath empty;
    EXPECT_SUCCESS(h.draw(target, empty, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_OVER, 0xFFFFFFFFu));

    BLPath path;
    path.add_box(BLBox(2, 2, 20, 20));
    EXPECT_EQ(h.draw(target, path, BL_FILL_RULE_NON_ZERO, BL_COMP_OP_MULTIPLY, 0xFFFFFFFFu), bl_make_error(BL_ERROR_NOT_IMPLEMENTED));
    EXPECT_EQ(h.draw(target, path, BL_FILL_RULE_NON_ZERO, 9999u, 0xFFFFFFFFu), bl_make_error(BL_ERROR_NOT_IMPLEMENTED));
    EXPECT_EQ(h.draw(target, path, BLFillRule(7), BL_COMP_OP_SRC_OVER, 0xFFFFFFFFu), bl_make_error(BL_ERROR_INVALID_VALUE));

    // Binning output whose tile box doesn't fit into the target (a 32x32 grid on a 16x16 target). Since Task 6.9a a
    // box INSIDE a larger target is valid (it is how a draw limits its passes to its own tiles).
    BLD3D12RenderTarget other;
    EXPECT_SUCCESS(bl_d3d12_render_target_init(&other, &h.device, 16, 16, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(h.allocator->Reset());
    EXPECT_SUCCESS(h.list->Reset(h.allocator.Get(), nullptr));
    const BLPathView view = path.view();
    BLD3D12FlattenOutput flat {};
    BLD3D12BinningOutput bins {};
    BLD3D12RasterParams params { BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_OVER, 0xFFFFFFFFu };
    EXPECT_SUCCESS(bl_d3d12_flatten_path(&h.flatten, &h.mem, h.list.Get(), &view, kFlattenTolerance, kMaxSegments, &flat));
    EXPECT_SUCCESS(bl_d3d12_bin_segments(&h.binning, &h.mem, h.list.Get(), &flat, 32, 32, kMaxEntries, &bins));
    EXPECT_EQ(bl_d3d12_raster_tiles(&h.raster, &h.mem, h.list.Get(), &flat, &bins, &other, &params), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(bl_d3d12_raster_tiles(nullptr, &h.mem, h.list.Get(), &flat, &bins, &target, &params), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_TRUE(SUCCEEDED(h.list->Close()));

    // The recorded flatten and binning passes were never submitted, retire their frame so the rings stay consistent.
    ID3D12CommandList* lists[] = { h.list.Get() };
    h.device.command_queue->ExecuteCommandLists(1, lists);
    EXPECT_SUCCESS(bl_d3d12_transient_end_frame(&h.mem, nullptr));
    EXPECT_SUCCESS(bl_d3d12_device_wait_idle(&h.device));
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
