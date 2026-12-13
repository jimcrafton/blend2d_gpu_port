// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/core/context.h>
#include <blend2d/core/font.h>
#include <blend2d/core/gradient.h>
#include <blend2d/core/image.h>
#include <blend2d/core/path.h>
#include <blend2d/core/pattern.h>
#include <blend2d/d3d12/d3d12contextimpl_p.h>
#include <blend2d/d3d12/d3d12device_p.h>
#include <blend2d/d3d12/d3d12surface_p.h>
#include <blend2d-testing/resources/abeezee_regular_ttf.h>

#include <math.h>

namespace bl {
namespace Tests {

// bl::Tests - D3D12 Surface - Utilities
// =====================================

// Same idea as in the context test: the CPU context is the reference, both flatten with the smallest tolerance.
static constexpr double kSurfaceTolerance = 0.01;
static constexpr uint32_t kSurfaceMaxDiff = 5;

// Copies the pixels of the surface into `out`. Waits for the GPU. Test code only: a surface has no read-back API, the
// UI that uses it presents the texture instead.
static BLResult read_surface(BLD3D12SurfaceCore& surface, BLImage& out) noexcept {
  BLD3D12SurfaceImpl* impl = static_cast<BLD3D12SurfaceImpl*>(surface.impl);
  if (!impl)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  BLResult r = bl_d3d12_surface_drain_batches(impl);
  if (r != BL_SUCCESS)
    return r;

  r = out.create(int(impl->target.width), int(impl->target.height), BL_FORMAT_PRGB32);
  if (r != BL_SUCCESS)
    return r;

  BLImageData data;
  r = out.make_mutable(&data);
  if (r != BL_SUCCESS)
    return r;
  return bl_d3d12_render_target_read_back_raw(&impl->target, data.pixel_data, data.stride);
}

static uint32_t max_image_diff(const BLImage& a, const BLImage& b) noexcept {
  BLImageData da, db;
  if (a.get_data(&da) != BL_SUCCESS || b.get_data(&db) != BL_SUCCESS || da.size.w != db.size.w || da.size.h != db.size.h)
    return 255;

  uint32_t worst = 0;
  for (int y = 0; y < da.size.h; y++) {
    const uint32_t* ra = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(da.pixel_data) + intptr_t(y) * da.stride);
    const uint32_t* rb = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(db.pixel_data) + intptr_t(y) * db.stride);
    for (int x = 0; x < da.size.w; x++) {
      for (uint32_t shift = 0; shift < 32; shift += 8) {
        const int ca = int((ra[x] >> shift) & 255u);
        const int cb = int((rb[x] >> shift) & 255u);
        const uint32_t diff = uint32_t(ca > cb ? ca - cb : cb - ca);
        if (diff > worst)
          worst = diff;
      }
    }
  }
  return worst;
}

// Number of pixels in which `a` and `b` differ at all.
static uint32_t count_different_pixels(const BLImage& a, const BLImage& b) noexcept {
  BLImageData da, db;
  if (a.get_data(&da) != BL_SUCCESS || b.get_data(&db) != BL_SUCCESS || da.size.w != db.size.w || da.size.h != db.size.h)
    return 0xFFFFFFFFu;

  uint32_t n = 0;
  for (int y = 0; y < da.size.h; y++) {
    const uint32_t* ra = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(da.pixel_data) + intptr_t(y) * da.stride);
    const uint32_t* rb = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(db.pixel_data) + intptr_t(y) * db.stride);
    for (int x = 0; x < da.size.w; x++)
      n += ra[x] != rb[x];
  }
  return n;
}

// Draws `draw(ctx, surface)` once on a surface with `merge_a` and once on one with `merge_b` (by default: merged draws,
// Task 6.9b, against the per-draw passes) and requires byte identical targets, or at most `allowed_pixels` pixels that
// differ by at most `allowed_diff`. Every draw call must succeed on both. When `profile` is given, the first surface is
// profiled and its counters are returned there (to check which path the scene took).
template<typename Draw>
static bool compare_merged_scene(const char* what, uint32_t w, uint32_t h, Draw draw, uint32_t allowed_diff = 0, uint32_t allowed_pixels = 0,
                                 bool merge_a = true, bool merge_b = false, BLD3D12SurfaceProfile* profile = nullptr) noexcept {
  BLD3D12SurfaceCreateInfo info {};
  info.width = w;
  info.height = h;

  BLD3D12Surface merged, per_draw;
  if (merged.create(info) != BL_SUCCESS || per_draw.create(info) != BL_SUCCESS ||
      bl_d3d12_surface_set_merge_draws(&merged, merge_a) != BL_SUCCESS ||
      bl_d3d12_surface_set_merge_draws(&per_draw, merge_b) != BL_SUCCESS ||
      (profile && bl_d3d12_surface_set_profiling(&merged, true) != BL_SUCCESS)) {
    INFO("  %s: surface creation failed", what);
    return false;
  }

  BLResult results[2] {};
  BLImage images[2];
  BLD3D12Surface* surfaces[2] = { &merged, &per_draw };
  for (uint32_t i = 0; i < 2; i++) {
    BLContext ctx;
    BLResult r = ctx.begin(*surfaces[i]);
    if (r == BL_SUCCESS)
      r = ctx.set_flatten_tolerance(kSurfaceTolerance);
    if (r == BL_SUCCESS)
      r = draw(ctx, *surfaces[i]);
    BLResult end_result = ctx.end();
    results[i] = r != BL_SUCCESS ? r : end_result;
    if (results[i] == BL_SUCCESS && i == 0 && profile)
      results[i] = bl_d3d12_surface_get_profile(surfaces[i], profile, false);
    if (results[i] == BL_SUCCESS)
      results[i] = read_surface(*surfaces[i], images[i]);
  }

  if (results[0] != BL_SUCCESS || results[1] != BL_SUCCESS) {
    INFO("  %s: merged result 0x%08X, per-draw result 0x%08X", what, unsigned(results[0]), unsigned(results[1]));
    return false;
  }

  const uint32_t pixels = count_different_pixels(images[0], images[1]);
  const uint32_t diff = max_image_diff(images[0], images[1]);
  INFO("  %s: %u different pixels (max difference %u)", what, pixels, diff);
  return pixels == 0 || (pixels <= allowed_pixels && diff <= allowed_diff);
}

// Deterministic pseudo random numbers for the scenes.
struct SceneRandom {
  uint32_t state;
  uint32_t next() noexcept { state = state * 1664525u + 1013904223u; return state >> 8; }
  double next_double(double lo, double hi) noexcept { return lo + (hi - lo) * double(next() & 0xFFFFu) / 65535.0; }
};

static void make_surface_star(BLPath& path, double cx, double cy, double r, uint32_t points) noexcept {
  path.clear();
  for (uint32_t i = 0; i < points * 2u; i++) {
    const double a = 3.14159265358979 * double(i) / double(points);
    const double rr = (i & 1u) ? r * 0.4 : r;
    if (i == 0)
      path.move_to(cx + rr * sin(a), cy - rr * cos(a));
    else
      path.line_to(cx + rr * sin(a), cy - rr * cos(a));
  }
  path.close();
}

// Opaque background, like the first paint of a UI.
static BLResult paint_background(BLContext& ctx) noexcept {
  BLResult r = ctx.set_comp_op(BL_COMP_OP_SRC_COPY);
  if (r == BL_SUCCESS)
    r = ctx.fill_all(BLRgba32(0xFF203040u));
  if (r == BL_SUCCESS)
    r = ctx.set_comp_op(BL_COMP_OP_SRC_OVER);
  return r;
}

// One "paint" of the persistence test: a translucent circle and a stroked rectangle, depending on `i`.
static BLResult paint_step(BLContext& ctx, int i) noexcept {
  ctx.set_flatten_tolerance(kSurfaceTolerance);
  BLResult r = ctx.clip_to_rect(BLRectI(0, (i % 3) * 20, 200, 50));
  if (r == BL_SUCCESS)
    r = ctx.fill_circle(10.0 + 9.0 * i, 45.0, 14.0, BLRgba32(0x90000000u | (uint32_t(i) * 0x0B1735u & 0x00FFFFFFu)));
  if (r == BL_SUCCESS)
    r = ctx.stroke_rect(BLRect(6.0 + 5.0 * i, 20.0, 40.0, 30.0), BLRgba32(0xC0FFC040u));
  return r;
}

// Source image of the upload tests: opaque bands and a translucent block.
static BLResult make_source(BLImage& image, int w, int h) noexcept {
  BL_PROPAGATE(image.create(w, h, BL_FORMAT_PRGB32));
  BLContext ctx;
  BL_PROPAGATE(ctx.begin(image));
  ctx.set_comp_op(BL_COMP_OP_SRC_COPY);
  ctx.fill_rect(BLRectI(0, 0, w, h / 2), BLRgba32(0xFFE04020u));
  ctx.fill_rect(BLRectI(0, h / 2, w, h - h / 2), BLRgba32(0xFF2080E0u));
  ctx.fill_rect(BLRectI(w / 3, h / 3, w / 3, h / 3), BLRgba32(0x8040FF40u));
  return ctx.end();
}

// bl::Tests - D3D12 Surface - Unit
// ================================

UNIT(d3d12_surface, BL_TEST_GROUP_RENDERING_CONTEXT) {
  {
    BLD3D12Device probe;
    BLResult dr = bl_d3d12_device_create(&probe);
    if (dr != BL_SUCCESS) {
      INFO("Skipped, no usable D3D12 hardware adapter (error 0x%08X)", unsigned(dr));
      return;
    }
  }

  INFO("Creation, validation and destruction");
  {
    BLD3D12Surface surface;
    EXPECT_FALSE(surface.is_valid());
    EXPECT_SUCCESS(surface.destroy()); // Nothing to destroy is not an error.

    BLD3D12SurfaceCreateInfo info {};
    info.width = 0;
    info.height = 16;
    EXPECT_EQ(surface.create(info), BL_ERROR_INVALID_VALUE);

    info.width = 64;
    info.height = 48;
    info.flags = 1;
    EXPECT_EQ(surface.create(info), BL_ERROR_INVALID_VALUE);

    info.flags = 0;
    info.command_queue = reinterpret_cast<void*>(uintptr_t(1)); // A queue without its device.
    EXPECT_EQ(surface.create(info), BL_ERROR_INVALID_VALUE);

    info.command_queue = nullptr;
    EXPECT_SUCCESS(surface.create(info));
    EXPECT_TRUE(surface.is_valid());
    EXPECT_EQ(surface.create(info), BL_ERROR_INVALID_STATE);

    void* resource = nullptr;
    EXPECT_SUCCESS(surface.get_resource(&resource));
    EXPECT_TRUE(resource != nullptr);

    EXPECT_SUCCESS(surface.destroy());
    EXPECT_FALSE(surface.is_valid());
    EXPECT_SUCCESS(surface.destroy());
  }

  INFO("A context on a surface that was not created fails");
  {
    BLD3D12Surface surface;
    BLContext ctx;
    EXPECT_EQ(ctx.begin(surface), BL_ERROR_INVALID_STATE);
  }

  INFO("Many per-paint contexts on one surface match many per-paint contexts on a CPU image");
  {
    const int w = 200, h = 100;
    BLD3D12Surface surface;
    BLD3D12SurfaceCreateInfo info {};
    info.width = uint32_t(w);
    info.height = uint32_t(h);
    EXPECT_SUCCESS(surface.create(info));

    BLImage cpu_image;
    EXPECT_SUCCESS(cpu_image.create(w, h, BL_FORMAT_PRGB32));

    {
      BLContext cpu, gpu;
      EXPECT_SUCCESS(cpu.begin(cpu_image));
      EXPECT_SUCCESS(gpu.begin(surface));
      EXPECT_EQ(gpu.context_type(), BL_CONTEXT_TYPE_D3D12);
      EXPECT_EQ(gpu.target_width(), w);
      EXPECT_EQ(gpu.target_height(), h);
      EXPECT_SUCCESS(paint_background(cpu));
      EXPECT_SUCCESS(paint_background(gpu));
      EXPECT_SUCCESS(cpu.end());
      EXPECT_SUCCESS(gpu.end());
    }

    for (int i = 0; i < 20; i++) {
      BLContext cpu, gpu;
      EXPECT_SUCCESS(cpu.begin(cpu_image));
      EXPECT_SUCCESS(gpu.begin(surface));
      EXPECT_SUCCESS(paint_step(cpu, i));
      EXPECT_SUCCESS(paint_step(gpu, i));
      EXPECT_SUCCESS(cpu.end());
      EXPECT_SUCCESS(gpu.end());
    }

    BLImage gpu_image;
    EXPECT_SUCCESS(read_surface(surface, gpu_image));
    const uint32_t diff = max_image_diff(gpu_image, cpu_image);
    INFO("Max difference %u", diff);
    EXPECT_TRUE(diff <= kSurfaceMaxDiff);
  }

  INFO("Only one context at a time, no resize or destroy while one is active");
  {
    BLD3D12Surface surface;
    BLD3D12SurfaceCreateInfo info {};
    info.width = 64;
    info.height = 64;
    EXPECT_SUCCESS(surface.create(info));

    BLContext first;
    EXPECT_SUCCESS(first.begin(surface));

    BLContext second;
    EXPECT_EQ(second.begin(surface), BL_ERROR_INVALID_STATE);
    EXPECT_EQ(surface.resize(32, 32), BL_ERROR_INVALID_STATE);
    EXPECT_EQ(surface.destroy(), BL_ERROR_INVALID_STATE);
    EXPECT_TRUE(surface.is_valid());

    EXPECT_SUCCESS(first.end());
    EXPECT_SUCCESS(second.begin(surface));
    EXPECT_SUCCESS(second.end());
    EXPECT_SUCCESS(surface.resize(32, 32));
  }

  INFO("Resize changes the target the next context sees");
  {
    BLD3D12Surface surface;
    BLD3D12SurfaceCreateInfo info {};
    info.width = 64;
    info.height = 48;
    EXPECT_SUCCESS(surface.create(info));
    EXPECT_SUCCESS(surface.resize(64, 48)); // Same size is a no-op.
    EXPECT_EQ(surface.resize(0, 10), BL_ERROR_INVALID_VALUE);
    EXPECT_SUCCESS(surface.resize(80, 60));

    BLContext ctx;
    EXPECT_SUCCESS(ctx.begin(surface));
    EXPECT_EQ(ctx.target_width(), 80);
    EXPECT_EQ(ctx.target_height(), 60);
    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
    EXPECT_SUCCESS(ctx.fill_all(BLRgba32(0xFFFF0000u)));
    EXPECT_SUCCESS(ctx.end());

    BLImage out;
    EXPECT_SUCCESS(read_surface(surface, out));
    BLImageData data;
    EXPECT_SUCCESS(out.get_data(&data));
    EXPECT_EQ(data.size.w, 80);
    EXPECT_EQ(data.size.h, 60);
    EXPECT_EQ(static_cast<const uint32_t*>(data.pixel_data)[0], 0xFFFF0000u);
  }

  INFO("upload_rect between contexts and inside a context matches blitting on the CPU");
  {
    const int w = 120, h = 80;
    BLImage source;
    EXPECT_SUCCESS(make_source(source, 40, 30));

    BLD3D12Surface surface;
    BLD3D12SurfaceCreateInfo info {};
    info.width = uint32_t(w);
    info.height = uint32_t(h);
    EXPECT_SUCCESS(surface.create(info));

    BLImage cpu_image;
    EXPECT_SUCCESS(cpu_image.create(w, h, BL_FORMAT_PRGB32));

    // Background in one context, upload with no context, then a context that uploads in the middle of its drawing.
    {
      BLContext cpu, gpu;
      EXPECT_SUCCESS(cpu.begin(cpu_image));
      EXPECT_SUCCESS(gpu.begin(surface));
      EXPECT_SUCCESS(paint_background(cpu));
      EXPECT_SUCCESS(paint_background(gpu));
      EXPECT_SUCCESS(cpu.end());
      EXPECT_SUCCESS(gpu.end());
    }

    EXPECT_SUCCESS(surface.upload_rect(BLRectI(7, 5, 40, 30), source));
    {
      BLContext cpu;
      EXPECT_SUCCESS(cpu.begin(cpu_image));
      EXPECT_SUCCESS(cpu.set_comp_op(BL_COMP_OP_SRC_COPY));
      EXPECT_SUCCESS(cpu.blit_image(BLPointI(7, 5), source));
      EXPECT_SUCCESS(cpu.end());
    }

    {
      BLContext cpu, gpu;
      EXPECT_SUCCESS(cpu.begin(cpu_image));
      EXPECT_SUCCESS(gpu.begin(surface));
      EXPECT_SUCCESS(cpu.set_flatten_tolerance(kSurfaceTolerance));
      EXPECT_SUCCESS(gpu.set_flatten_tolerance(kSurfaceTolerance));

      // Draw over the uploaded pixels, upload a part of the source on top, draw over that again.
      EXPECT_SUCCESS(cpu.fill_circle(30, 20, 18, BLRgba32(0xA0FFFF00u)));
      EXPECT_SUCCESS(gpu.fill_circle(30, 20, 18, BLRgba32(0xA0FFFF00u)));

      BLRectI part(60, 30, 25, 20);
      EXPECT_SUCCESS(surface.upload_rect(part, source));
      EXPECT_SUCCESS(cpu.set_comp_op(BL_COMP_OP_SRC_COPY));
      EXPECT_SUCCESS(cpu.blit_image(BLPointI(60, 30), source, BLRectI(0, 0, 25, 20)));
      EXPECT_SUCCESS(cpu.set_comp_op(BL_COMP_OP_SRC_OVER));

      EXPECT_SUCCESS(cpu.fill_rect(BLRect(50.0, 25.0, 40.0, 30.0), BLRgba32(0x80FF0080u)));
      EXPECT_SUCCESS(gpu.fill_rect(BLRect(50.0, 25.0, 40.0, 30.0), BLRgba32(0x80FF0080u)));
      EXPECT_SUCCESS(cpu.end());
      EXPECT_SUCCESS(gpu.end());
    }

    BLImage gpu_image;
    EXPECT_SUCCESS(read_surface(surface, gpu_image));
    const uint32_t diff = max_image_diff(gpu_image, cpu_image);
    INFO("Max difference %u", diff);
    EXPECT_TRUE(diff <= kSurfaceMaxDiff);

    // Invalid arguments.
    EXPECT_EQ(surface.upload_rect(BLRectI(100, 70, 40, 30), source), BL_ERROR_INVALID_VALUE); // Outside of the surface.
    EXPECT_EQ(surface.upload_rect(BLRectI(0, 0, 41, 30), source), BL_ERROR_INVALID_VALUE);    // Larger than the image.
    EXPECT_EQ(surface.upload_rect(BLRectI(0, 0, 0, 10), source), BL_ERROR_INVALID_VALUE);     // Empty.

    BLImage a8;
    EXPECT_SUCCESS(a8.create(40, 30, BL_FORMAT_A8));
    EXPECT_EQ(surface.upload_rect(BLRectI(0, 0, 40, 30), a8), BL_ERROR_INVALID_VALUE);        // Wrong format.
  }

  INFO("Profiling (debug interface, Task 6.9): counters, timestamps, no effect on the pixels");
  {
    const int w = 160, h = 120;
    BLD3D12SurfaceCreateInfo info {};
    info.width = uint32_t(w);
    info.height = uint32_t(h);

    BLD3D12Surface profiled, plain;
    EXPECT_SUCCESS(profiled.create(info));
    EXPECT_SUCCESS(plain.create(info));

    BLD3D12SurfaceProfile p {};
    EXPECT_EQ(bl_d3d12_surface_get_profile(&profiled, &p, false), BL_ERROR_INVALID_STATE); // Not enabled.
    EXPECT_EQ(bl_d3d12_surface_set_profiling(nullptr, true), BL_ERROR_INVALID_VALUE);
    {
      BLContext ctx;
      EXPECT_SUCCESS(ctx.begin(profiled));
      EXPECT_EQ(bl_d3d12_surface_set_profiling(&profiled, true), BL_ERROR_INVALID_STATE); // Context active.
      EXPECT_SUCCESS(ctx.end());
    }
    EXPECT_SUCCESS(bl_d3d12_surface_set_profiling(&profiled, true));

    // 300 draws need two batches (256 per batch), then an upload without a context opens a third one.
    const uint32_t kDraws = 300;
    BLImage source;
    EXPECT_SUCCESS(make_source(source, 20, 10));
    for (BLD3D12Surface* s : { &profiled, &plain }) {
      BLContext ctx;
      EXPECT_SUCCESS(ctx.begin(*s));
      EXPECT_SUCCESS(ctx.set_flatten_tolerance(kSurfaceTolerance));
      for (uint32_t i = 0; i < kDraws; i++)
        EXPECT_SUCCESS(ctx.fill_circle(double(i % 20) * 8.0 + 4.0, double(i / 20) * 8.0 + 4.0, 3.5, BLRgba32(0xFF000000u | (i * 2654435761u & 0xFFFFFFu))));
      EXPECT_SUCCESS(ctx.end());
      EXPECT_SUCCESS(s->upload_rect(BLRectI(130, 100, 20, 10), source));
    }

    EXPECT_SUCCESS(bl_d3d12_surface_get_profile(&profiled, &p, true));
    INFO("batches %llu, draws %llu, uploads %llu, GPU batch %.3f ms = flatten %.3f + bin %.3f + raster %.3f + other",
         (unsigned long long)p.batches, (unsigned long long)p.draws, (unsigned long long)p.uploads,
         p.gpu_batch_ms, p.gpu_flatten_ms, p.gpu_bin_ms, p.gpu_raster_ms);
    EXPECT_EQ(p.draws, uint64_t(kDraws));
    EXPECT_EQ(p.batches, uint64_t(3));
    EXPECT_EQ(p.uploads, uint64_t(1));
    EXPECT_EQ(p.out_of_memory_submits, uint64_t(0));
    EXPECT_GT(p.upload_bytes, uint64_t(0));
    EXPECT_GT(p.scratch_bytes, uint64_t(0));
    EXPECT_GT(p.segments_used, uint64_t(0));
    EXPECT_TRUE(p.segments_used <= p.segments_reserved);
    EXPECT_GT(p.entries_used, uint64_t(0));
    EXPECT_TRUE(p.entries_used <= p.entries_reserved);
    EXPECT_GT(p.gpu_batch_ms, 0.0);
    EXPECT_GT(p.gpu_raster_ms, 0.0);
    // The pass intervals lie inside their batches.
    EXPECT_TRUE(p.gpu_flatten_ms + p.gpu_bin_ms + p.gpu_raster_ms <= p.gpu_batch_ms * 1.001 + 1e-6);

    // Reset: nothing collected since.
    EXPECT_SUCCESS(bl_d3d12_surface_get_profile(&profiled, &p, false));
    EXPECT_EQ(p.batches, uint64_t(0));
    EXPECT_EQ(p.draws, uint64_t(0));
    EXPECT_EQ(p.gpu_batch_ms, 0.0);

    // Timestamps don't change the result.
    BLImage a, b;
    EXPECT_SUCCESS(read_surface(profiled, a));
    EXPECT_SUCCESS(read_surface(plain, b));
    EXPECT_EQ(max_image_diff(a, b), 0u);

    EXPECT_SUCCESS(bl_d3d12_surface_set_profiling(&profiled, false));
    EXPECT_EQ(bl_d3d12_surface_get_profile(&profiled, &p, false), BL_ERROR_INVALID_STATE);
  }

  INFO("Merged draws (Task 6.9b) are byte identical to the per-draw passes");
  {
    BLImage icon, big;
    EXPECT_SUCCESS(make_source(icon, 24, 18));
    EXPECT_SUCCESS(make_source(big, 1024, 1024));

    BLFontData font_data;
    BLFontFace face;
    BLFont font;
    EXPECT_SUCCESS(font_data.create_from_data(resource_abeezee_regular_ttf, sizeof(resource_abeezee_regular_ttf)));
    EXPECT_SUCCESS(face.create_from_data(font_data, 0));
    EXPECT_SUCCESS(font.create_from_face(face, 15.0f));

    // Every composition operator overlapping in the same tiles, on a translucent background.
    EXPECT_TRUE(compare_merged_scene("comp ops overlapping in one tile", 120, 100, [&](BLContext& ctx, BLD3D12Surface&) {
      BLResult r = ctx.fill_all(BLRgba32(0x80406080u));
      for (uint32_t op = 0; op <= BL_COMP_OP_PLUS && r == BL_SUCCESS; op++) {
        r = ctx.set_comp_op(BLCompOp(op));
        if (r == BL_SUCCESS)
          r = ctx.fill_circle(30.0 + op * 4.5, 30.0 + op * 3.0, 22.0, BLRgba32((0x40u + op * 13u) << 24 | (op * 0x1F3A5Bu & 0xFFFFFFu)));
        if (r == BL_SUCCESS)
          r = ctx.fill_rect(BLRect(10.5 + op * 6.0, 55.25, 9.0, 30.0), BLRgba32(0xC0000000u | (op * 0x2B1D07u & 0xFFFFFFu)));
      }
      return r;
    }));

    // Both fill rules, alternating, overlapping.
    EXPECT_TRUE(compare_merged_scene("fill rules", 160, 120, [&](BLContext& ctx, BLD3D12Surface&) {
      BLPath star;
      BLResult r = BL_SUCCESS;
      for (uint32_t i = 0; i < 6 && r == BL_SUCCESS; i++) {
        make_surface_star(star, 40.0 + i * 16.0, 50.0 + (i & 1) * 20.0, 38.0, 5 + i);
        r = ctx.set_fill_rule((i & 1) ? BL_FILL_RULE_EVEN_ODD : BL_FILL_RULE_NON_ZERO);
        if (r == BL_SUCCESS)
          r = ctx.fill_path(star, BLRgba32(0x9020A0F0u ^ (i * 0x00351711u)));
      }
      return r;
    }));

    // Gradients, patterns, blits, style and global alpha.
    EXPECT_TRUE(compare_merged_scene("styles", 200, 150, [&](BLContext& ctx, BLD3D12Surface&) {
      BLGradient linear(BLLinearGradientValues(0, 0, 200, 150));
      linear.add_stop(0.0, BLRgba32(0xFFFF0000u));
      linear.add_stop(1.0, BLRgba32(0x800000FFu));
      BLGradient radial(BLRadialGradientValues(100, 75, 90, 60, 80));
      radial.add_stop(0.0, BLRgba32(0xFF00FF00u));
      radial.add_stop(1.0, BLRgba32(0x00FFFFFFu));
      BLGradient conic(BLConicGradientValues(60, 60, 0.5));
      conic.add_stop(0.0, BLRgba32(0xFF2040E0u));
      conic.add_stop(0.5, BLRgba32(0xFFE0E020u));
      conic.add_stop(1.0, BLRgba32(0xFF2040E0u));
      BLPattern pattern(icon, BL_EXTEND_MODE_REPEAT);

      BLResult r = ctx.fill_rect(BLRect(0, 0, 200, 150), linear);
      if (r == BL_SUCCESS) r = ctx.fill_circle(100, 75, 60, radial);
      if (r == BL_SUCCESS) r = ctx.fill_circle(60, 60, 40, conic);
      if (r == BL_SUCCESS) r = ctx.fill_round_rect(BLRoundRect(110, 20, 80, 50, 10), pattern);
      if (r == BL_SUCCESS) r = ctx.set_global_alpha(0.6);
      if (r == BL_SUCCESS) r = ctx.blit_image(BLPoint(20.5, 100.25), icon);
      if (r == BL_SUCCESS) r = ctx.blit_image(BLRect(60, 90, 70, 50), icon);
      if (r == BL_SUCCESS) r = ctx.set_global_alpha(1.0);
      if (r == BL_SUCCESS) r = ctx.set_fill_alpha(0.5);
      if (r == BL_SUCCESS) r = ctx.fill_rect(BLRect(140, 80, 50, 60), BLRgba32(0xFF804020u));
      return r;
    }));

    // Clips and state changing between draws.
    EXPECT_TRUE(compare_merged_scene("clips, save/restore, alpha", 180, 140, [&](BLContext& ctx, BLD3D12Surface&) {
      BLResult r = ctx.fill_all(BLRgba32(0xFF101010u));
      for (int i = 0; i < 8 && r == BL_SUCCESS; i++) {
        r = ctx.save();
        if (r == BL_SUCCESS) r = ctx.clip_to_rect(BLRectI(i * 20, i * 15, 60, 50));
        if (r == BL_SUCCESS) r = ctx.set_global_alpha(0.3 + 0.08 * i);
        if (r == BL_SUCCESS) r = ctx.fill_circle(90, 70, 70 - i * 6, BLRgba32(0xFF000000u | (uint32_t(i) * 0x204060u)));
        if (r == BL_SUCCESS) r = ctx.clip_to_rect(BLRectI(i * 20 + 10, i * 15 + 10, 20, 20));
        if (r == BL_SUCCESS) r = ctx.fill_all(BLRgba32(0x80FFFFFFu));
        if (r == BL_SUCCESS) r = ctx.restore();
      }
      return r;
    }));

    // Text and strokes.
    EXPECT_TRUE(compare_merged_scene("text and strokes", 240, 120, [&](BLContext& ctx, BLD3D12Surface&) {
      BLResult r = ctx.fill_utf8_text(BLPoint(8, 24), font, "Merged draws: Hamburgefonstiv 0123");
      if (r == BL_SUCCESS) r = ctx.set_stroke_width(1.5);
      if (r == BL_SUCCESS) r = ctx.stroke_utf8_text(BLPoint(8, 50), font, "Stroked text, overlapping", SIZE_MAX, BLRgba32(0xFF40C080u));
      if (r == BL_SUCCESS) r = ctx.set_stroke_width(3.0);
      BLPath curve;
      for (int i = 0; i < 5 && r == BL_SUCCESS; i++) {
        curve.clear();
        curve.move_to(10, 110);
        curve.cubic_to(60 + i * 20, 40, 120, 120 - i * 10, 230, 70);
        r = ctx.stroke_path(curve, BLRgba32(0xA0F04020u + uint32_t(i) * 0x30u));
      }
      return r;
    }));

    // Enough draws for four batches, random overlap and operators, some outside the target or the clip.
    BLD3D12SurfaceProfile p {};
    EXPECT_TRUE(compare_merged_scene("1000 draws across batches", 320, 200, [&](BLContext& ctx, BLD3D12Surface&) {
      SceneRandom rnd { 12345u };
      static const BLCompOp ops[] = { BL_COMP_OP_SRC_OVER, BL_COMP_OP_PLUS, BL_COMP_OP_XOR, BL_COMP_OP_SRC_ATOP, BL_COMP_OP_SRC_OVER };
      BLResult r = BL_SUCCESS;
      for (uint32_t i = 0; i < 1000 && r == BL_SUCCESS; i++) {
        r = ctx.set_comp_op(ops[i % 5u]);
        const double x = rnd.next_double(-20, 330);
        const double y = rnd.next_double(-20, 210);
        const uint32_t color = 0x30000000u | (rnd.next() & 0xFFFFFFu) | ((rnd.next() & 0x7Fu) << 24);
        if (r == BL_SUCCESS)
          r = (i & 1) ? ctx.fill_circle(x, y, rnd.next_double(2, 14), BLRgba32(color))
                      : ctx.fill_rect(BLRect(x, y, rnd.next_double(1, 30), rnd.next_double(1, 20)), BLRgba32(color));
        if (r == BL_SUCCESS && i == 500)
          r = ctx.clip_to_rect(BLRectI(40, 30, 200, 120));
      }
      return r;
    }, 0, 0, true, false, &p));
    // One group per batch, nothing took the per-draw passes.
    EXPECT_EQ(p.merged_groups, p.batches);
    EXPECT_EQ(p.per_draw_draws, uint64_t(0));

    // Texture uploads between draws (the open group is drawn first) and inside the same batch.
    EXPECT_TRUE(compare_merged_scene("upload_rect between draws", 160, 120, [&](BLContext& ctx, BLD3D12Surface& s) {
      BLResult r = ctx.fill_circle(60, 60, 50, BLRgba32(0xC0FF8040u));
      if (r == BL_SUCCESS) r = s.upload_rect(BLRectI(40, 40, 24, 18), icon);
      if (r == BL_SUCCESS) r = ctx.fill_circle(70, 55, 30, BLRgba32(0x8020A0FFu));
      if (r == BL_SUCCESS) r = s.upload_rect(BLRectI(60, 50, 24, 18), icon);
      if (r == BL_SUCCESS) r = ctx.fill_rect(BLRect(50, 45, 40, 30), BLRgba32(0x6000FF00u));
      return r;
    }, 0, 0, true, false, &p));
    // Each upload closes the open group: three groups in one batch.
    EXPECT_EQ(p.merged_groups, uint64_t(3));
    EXPECT_EQ(p.batches, uint64_t(1));

    // A draw too large for a group on its own (more than BL_D3D12_MERGE_MAX_RECORDS path commands, almost all of them
    // empty subpaths) takes the per-draw passes between merged draws.
    EXPECT_TRUE(compare_merged_scene("per-draw fallback between merged draws", 160, 120, [&](BLContext& ctx, BLD3D12Surface&) {
      BLPath huge;
      huge.reserve(BL_D3D12_MERGE_MAX_RECORDS + 16u);
      for (uint32_t i = 0; i < BL_D3D12_MERGE_MAX_RECORDS + 4u; i++)
        huge.move_to(80.0, 60.0);
      huge.add_circle(BLCircle(80, 60, 40));

      BLResult r = ctx.fill_circle(60, 60, 45, BLRgba32(0xC0FF4040u));
      if (r == BL_SUCCESS) r = ctx.set_comp_op(BL_COMP_OP_XOR);
      if (r == BL_SUCCESS) r = ctx.fill_path(huge, BLRgba32(0xA040FF40u));
      if (r == BL_SUCCESS) r = ctx.fill_circle(100, 60, 45, BLRgba32(0xC04040FFu));
      return r;
    }, 0, 0, true, false, &p));
    EXPECT_EQ(p.per_draw_draws, uint64_t(1));
    EXPECT_EQ(p.merged_groups, uint64_t(2));

    // Upload ring exhaustion (each blit uploads 4 MB): groups are closed and batches submitted while recording.
    EXPECT_TRUE(compare_merged_scene("upload ring exhaustion", 200, 160, [&](BLContext& ctx, BLD3D12Surface&) {
      BLResult r = BL_SUCCESS;
      for (int i = 0; i < 48 && r == BL_SUCCESS; i++) {
        r = ctx.set_global_alpha(0.25 + 0.015 * i);
        if (r == BL_SUCCESS)
          r = ctx.blit_image(BLRect(i * 3.0, i * 2.5, 60, 50), big);
      }
      return r;
    }, 0, 0, true, false, &p));
    EXPECT_GT(p.out_of_memory_submits, uint64_t(0));

    // Large paths: the scratch budget of a group closes it after a few draws.
    //
    // Not exact, and not because of merging: with thousands of segments per tile, the float sum of a tile's segments
    // depends on the order of its bin entries, which is the arrival order of atomics (in the per-draw passes as well).
    // Measured 2026-12-12: per-draw vs per-draw 3-5 pixels and merged vs merged 4-5 pixels differ by 1 between runs, and
    // merged vs per-draw 4-7 pixels by 1. The case below reports the per-draw variation of this run for comparison and
    // allows the same kind of difference (1 level, a few pixels of 786432) between merged and per-draw.
    auto stars = [&](BLContext& ctx, BLD3D12Surface&) {
      BLPath star;
      BLResult r = BL_SUCCESS;
      for (uint32_t i = 0; i < 24 && r == BL_SUCCESS; i++) {
        make_surface_star(star, 512.0 + i * 3.0, 384.0 - i * 2.0, 520.0, 1500);
        r = ctx.fill_path(star, BLRgba32(0x30000000u | (i * 0x0A1B2Cu & 0xFFFFFFu)));
      }
      return r;
    };
    compare_merged_scene("group scratch budget, per-draw vs per-draw (for reference)", 1024, 768, stars, 255, 0xFFFFFFFFu, false, false);
    EXPECT_TRUE(compare_merged_scene("group scratch budget", 1024, 768, stars, 1, 32, true, false, &p));
    // The budget closed groups inside a batch.
    EXPECT_GT(p.merged_groups, p.batches);
    INFO("  group scratch budget: %llu groups in %llu batches", (unsigned long long)p.merged_groups, (unsigned long long)p.batches);

    // XRGB32 target (image based begin, the context's private surface).
    {
      BLImage images[2];
      for (uint32_t i = 0; i < 2; i++) {
        EXPECT_SUCCESS(images[i].create(100, 80, BL_FORMAT_XRGB32));
        BLContextCreateInfo cci {};
        cci.flags = BL_CONTEXT_CREATE_FLAG_GPU_D3D12;
        BLContext ctx;
        EXPECT_SUCCESS(ctx.begin(images[i], cci));
        static_cast<BLD3D12ContextImpl*>(ctx._d.impl)->surface->merge_draws = i == 0;
        EXPECT_SUCCESS(ctx.fill_all(BLRgba32(0xFF305070u)));
        EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_ATOP));
        for (int k = 0; k < 6; k++)
          EXPECT_SUCCESS(ctx.fill_circle(20.0 + k * 12.0, 40.0, 18.0, BLRgba32(0x80FF8000u + uint32_t(k) * 0x2010u)));
        EXPECT_SUCCESS(ctx.end());
      }
      const uint32_t pixels = count_different_pixels(images[0], images[1]);
      INFO("  XRGB32 target: %u different pixels", pixels);
      EXPECT_EQ(pixels, 0u);
    }
  }

  INFO("The image based begin keeps working and is independent of surfaces");
  {
    BLImage image;
    EXPECT_SUCCESS(image.create(40, 40, BL_FORMAT_PRGB32));
    BLContextCreateInfo cci {};
    cci.flags = BL_CONTEXT_CREATE_FLAG_GPU_D3D12;
    BLContext ctx;
    EXPECT_SUCCESS(ctx.begin(image, cci));
    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
    EXPECT_SUCCESS(ctx.fill_all(BLRgba32(0xFF00FF00u)));
    EXPECT_SUCCESS(ctx.end());

    BLImageData data;
    EXPECT_SUCCESS(image.get_data(&data));
    EXPECT_EQ(static_cast<const uint32_t*>(data.pixel_data)[0], 0xFF00FF00u);
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
