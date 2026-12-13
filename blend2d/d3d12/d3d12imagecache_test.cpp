// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/core/context.h>
#include <blend2d/core/image.h>
#include <blend2d/core/pattern.h>
#include <blend2d/d3d12/d3d12surface_p.h>

#include <string.h>

namespace bl {
namespace Tests {

// bl::Tests - D3D12 Image Cache - Utilities
// =========================================

// Blits at whole pixels are exact; bilinear sampling differs from the CPU by up to 3 levels (Task 6.8b).
static constexpr uint32_t kImageMaxDiff = 3;
// Both contexts flatten curves with the smallest tolerance, as in the other D3D12 tests (the flatteners differ).
static constexpr double kImageTolerance = 0.01;

static BLResult image_read_surface(BLD3D12SurfaceCore& surface, BLImage& out) noexcept {
  BLD3D12SurfaceImpl* impl = static_cast<BLD3D12SurfaceImpl*>(surface.impl);
  if (!impl)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  BL_PROPAGATE(bl_d3d12_surface_drain_batches(impl));
  BL_PROPAGATE(out.create(int(impl->target.width), int(impl->target.height), BL_FORMAT_PRGB32));

  BLImageData data;
  BL_PROPAGATE(out.make_mutable(&data));
  return bl_d3d12_render_target_read_back_raw(&impl->target, data.pixel_data, data.stride);
}

// Where `image_diff()` found its largest difference (for the reports).
static int g_worst_x = 0;
static int g_worst_y = 0;

// Largest difference of any channel and number of pixels that differ at all.
static void image_diff(const BLImage& a, const BLImage& b, uint32_t* max_diff, uint32_t* pixels) noexcept {
  *max_diff = 255;
  *pixels = 0xFFFFFFFFu;

  BLImageData da, db;
  if (a.get_data(&da) != BL_SUCCESS || b.get_data(&db) != BL_SUCCESS || da.size.w != db.size.w || da.size.h != db.size.h)
    return;

  uint32_t worst = 0;
  uint32_t n = 0;
  for (int y = 0; y < da.size.h; y++) {
    const uint32_t* ra = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(da.pixel_data) + intptr_t(y) * da.stride);
    const uint32_t* rb = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(db.pixel_data) + intptr_t(y) * db.stride);
    for (int x = 0; x < da.size.w; x++) {
      n += ra[x] != rb[x];
      for (uint32_t shift = 0; shift < 32; shift += 8) {
        const int ca = int((ra[x] >> shift) & 255u);
        const int cb = int((rb[x] >> shift) & 255u);
        const uint32_t diff = uint32_t(ca > cb ? ca - cb : cb - ca);
        if (diff > worst) {
          worst = diff;
          g_worst_x = x;
          g_worst_y = y;
        }
      }
    }
  }
  *max_diff = worst;
  *pixels = n;
}

static BLResult make_image_surface(BLD3D12Surface& surface, uint32_t w, uint32_t h) noexcept {
  BLD3D12SurfaceCreateInfo info {};
  info.width = w;
  info.height = h;
  BL_PROPAGATE(surface.create(info));
  return bl_d3d12_surface_set_profiling(&surface, true);
}

static BLResult image_profile(BLD3D12Surface& surface, BLD3D12SurfaceProfile* p) noexcept {
  *p = BLD3D12SurfaceProfile{};
  return bl_d3d12_surface_get_profile(&surface, p, true);
}

// Premultiplied pixels that depend on the position and `seed`, with transparent and opaque parts (XRGB32: opaque, its
// unused byte must be 0xFF).
static BLResult fill_test_image(BLImage& image, uint32_t seed) noexcept {
  BLImageData data;
  BL_PROPAGATE(image.make_mutable(&data));
  const bool opaque = data.format == BL_FORMAT_XRGB32;
  for (int y = 0; y < data.size.h; y++) {
    uint32_t* row = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
    for (int x = 0; x < data.size.w; x++) {
      const uint32_t v = (uint32_t(x) * 2654435761u) ^ (uint32_t(y) * 40503u) ^ (seed * 0x9E3779B9u);
      const uint32_t a = opaque || (x + y + seed) % 3u == 0u ? 0xFFu : (v >> 24) & 0xFFu;
      const uint32_t r = ((v >> 0) & 0xFFu) * a / 255u;
      const uint32_t g = ((v >> 8) & 0xFFu) * a / 255u;
      const uint32_t b = ((v >> 16) & 0xFFu) * a / 255u;
      row[x] = (a << 24) | (r << 16) | (g << 8) | b;
    }
  }
  return BL_SUCCESS;
}

// Draws `draw(ctx)` on `surface` and on the CPU context and returns the largest difference.
template<typename Draw>
static uint32_t compare_with_cpu(BLD3D12Surface& surface, uint32_t w, uint32_t h, Draw draw, BLImage* gpu_out = nullptr) noexcept {
  BLContext ctx;
  BLResult r = ctx.begin(surface);
  if (r == BL_SUCCESS) r = ctx.set_flatten_tolerance(kImageTolerance);
  if (r == BL_SUCCESS) r = ctx.clear_all();
  if (r == BL_SUCCESS) r = draw(ctx);
  BLResult e = ctx.end();
  if (r == BL_SUCCESS) r = e;

  BLImage gpu;
  if (r == BL_SUCCESS) r = image_read_surface(surface, gpu);
  if (r != BL_SUCCESS) {
    INFO("  drawing failed (0x%08X)", unsigned(r));
    return 255;
  }

  BLImage cpu;
  if (cpu.create(int(w), int(h), BL_FORMAT_PRGB32) != BL_SUCCESS)
    return 255;
  {
    BLContext c(cpu);
    c.set_flatten_tolerance(kImageTolerance);
    c.clear_all();
    draw(c);
    c.end();
  }

  uint32_t diff, pixels;
  image_diff(gpu, cpu, &diff, &pixels);
  if (gpu_out)
    *gpu_out = gpu;
  return diff;
}

// bl::Tests - D3D12 Image Cache
// =============================

UNIT(d3d12_image_cache, BL_TEST_GROUP_RENDERING_CONTEXT) {
  INFO("The hash depends on the pixels only, not on the stride");
  {
    uint32_t a[8 * 5] {};
    uint32_t b[12 * 5] {};
    for (uint32_t y = 0; y < 5; y++)
      for (uint32_t x = 0; x < 8; x++)
        a[y * 8 + x] = b[y * 12 + x] = 0xFF000000u | (y * 8 + x) * 0x010203u;

    BLD3D12ImageSource sa {};
    sa.pixels = a; sa.stride = 8 * 4; sa.width = 8; sa.height = 5; sa.format = BL_FORMAT_PRGB32;
    BLD3D12ImageSource sb = sa;
    sb.pixels = b; sb.stride = 12 * 4;

    uint64_t a0, a1, b0, b1;
    bl_d3d12_image_hash(&sa, &a0, &a1);
    bl_d3d12_image_hash(&sb, &b0, &b1);
    EXPECT_EQ(a0, b0);
    EXPECT_EQ(a1, b1);

    // One bit of one pixel, anywhere (also in the tail of a row, past the last 32-byte block).
    for (uint32_t i = 0; i < 40; i += 7) {
      a[i] ^= 0x100u;
      bl_d3d12_image_hash(&sa, &b0, &b1);
      EXPECT_NE(a0, b0);
      EXPECT_NE(a1, b1);
      a[i] ^= 0x100u;
    }

    // Same bytes, other shape.
    sb = sa;
    sb.width = 5; sb.height = 8; sb.stride = 5 * 4;
    bl_d3d12_image_hash(&sb, &b0, &b1);
    EXPECT_NE(a0, b0);
  }

  INFO("An image is inserted on its second draw and found from the third, also by the next context");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_image_surface(surface, 128, 64));
    BLImage icon;
    EXPECT_SUCCESS(icon.create(32, 32, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(fill_test_image(icon, 1));

    BLD3D12SurfaceProfile p;
    const uint32_t diff = compare_with_cpu(surface, 128, 64, [&](BLContext& ctx) {
      BLResult r = BL_SUCCESS;
      for (int i = 0; i < 3 && r == BL_SUCCESS; i++)
        r = ctx.blit_image(BLPointI(4 + i * 40, 4), icon);
      return r;
    });
    EXPECT_EQ(diff, 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_misses, uint64_t(2));
    EXPECT_EQ(p.image_inserts, uint64_t(1));
    EXPECT_EQ(p.image_hits, uint64_t(1));

    const uint32_t diff2 = compare_with_cpu(surface, 128, 64, [&](BLContext& ctx) {
      return ctx.blit_image(BLPointI(20, 20), icon);
    });
    EXPECT_EQ(diff2, 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_hits, uint64_t(1));
    EXPECT_EQ(p.image_misses, uint64_t(0));
  }

  INFO("Images changed between draws are never served stale (redrawn in place, external pixels written directly)");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_image_surface(surface, 160, 48));

    BLImage owned;
    EXPECT_SUCCESS(owned.create(24, 24, BL_FORMAT_PRGB32));
    uint32_t external_pixels[24 * 24];
    BLImage external;
    EXPECT_SUCCESS(external.create_from_data(24, 24, BL_FORMAT_PRGB32, external_pixels, 24 * 4));

    for (uint32_t frame = 0; frame < 6; frame++) {
      // In place: a context on the image (only this handle refers to it, so no copy is made).
      {
        BLContext c(owned);
        c.fill_all(BLRgba32(0xFF000000u | (frame * 0x203040u)));
        c.fill_circle(12.0, 12.0, 4.0 + frame, BLRgba32(0x80FF8000u));
        c.end();
      }
      for (uint32_t i = 0; i < 24 * 24; i++)
        external_pixels[i] = 0xFF000000u | ((i * 7u + frame * 0x1F1F1Fu) & 0xFFFFFFu);

      // The same content drawn three times per frame, so that it's cached before it changes.
      const uint32_t diff = compare_with_cpu(surface, 160, 48, [&](BLContext& ctx) {
        BLResult r = BL_SUCCESS;
        for (int i = 0; i < 3 && r == BL_SUCCESS; i++) {
          r = ctx.blit_image(BLPointI(2 + i * 26, 2), owned);
          if (r == BL_SUCCESS)
            r = ctx.blit_image(BLPointI(2 + i * 26, 24), external);
        }
        return r;
      });
      EXPECT_EQ(diff, 0u);
    }

    BLD3D12SurfaceProfile p;
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_GT(p.image_hits, uint64_t(0));
    INFO("  hits %llu, misses %llu, inserts %llu", (unsigned long long)p.image_hits, (unsigned long long)p.image_misses,
      (unsigned long long)p.image_inserts);
  }

  INFO("Equal pixels in other images share an entry; the same bytes in another format or shape don't");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_image_surface(surface, 160, 48));

    BLImage a, b, c, xrgb;
    EXPECT_SUCCESS(a.create(16, 16, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(b.create(16, 16, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(c.create(32, 8, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(xrgb.create(16, 16, BL_FORMAT_XRGB32));
    EXPECT_SUCCESS(fill_test_image(a, 5));
    EXPECT_SUCCESS(fill_test_image(b, 5));

    BLImageData da, dc, dx;
    EXPECT_SUCCESS(a.get_data(&da));
    EXPECT_SUCCESS(c.make_mutable(&dc));
    EXPECT_SUCCESS(xrgb.make_mutable(&dx));
    for (int y = 0; y < 16; y++) {
      memcpy(static_cast<uint8_t*>(dx.pixel_data) + intptr_t(y) * dx.stride, static_cast<const uint8_t*>(da.pixel_data) + intptr_t(y) * da.stride, 64);
      // The 16x16 pixels as 32x8 (two rows of a per row of c).
      memcpy(static_cast<uint8_t*>(dc.pixel_data) + intptr_t(y / 2) * dc.stride + (y & 1) * 64, static_cast<const uint8_t*>(da.pixel_data) + intptr_t(y) * da.stride, 64);
    }

    BLD3D12SurfaceProfile p;
    EXPECT_EQ(compare_with_cpu(surface, 160, 48, [&](BLContext& ctx) {
      BLResult r = ctx.blit_image(BLPointI(0, 0), a);
      if (r == BL_SUCCESS) r = ctx.blit_image(BLPointI(20, 0), a);
      return r;
    }), 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_inserts, uint64_t(1));

    EXPECT_EQ(compare_with_cpu(surface, 160, 48, [&](BLContext& ctx) {
      return ctx.blit_image(BLPointI(40, 0), b);
    }), 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_hits, uint64_t(1));

    EXPECT_EQ(compare_with_cpu(surface, 160, 48, [&](BLContext& ctx) {
      BLResult r = ctx.blit_image(BLPointI(60, 0), xrgb);
      if (r == BL_SUCCESS) r = ctx.blit_image(BLPointI(80, 0), c);
      return r;
    }), 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_hits, uint64_t(0));
    EXPECT_EQ(p.image_misses, uint64_t(2));
  }

  INFO("Areas of an image are keyed by their own pixels");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_image_surface(surface, 200, 80));
    BLImage sheet;
    EXPECT_SUCCESS(sheet.create(64, 32, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(fill_test_image(sheet, 9));

    BLD3D12SurfaceProfile p;
    for (uint32_t frame = 0; frame < 2; frame++) {
      EXPECT_EQ(compare_with_cpu(surface, 200, 80, [&](BLContext& ctx) {
        BLResult r = BL_SUCCESS;
        for (int i = 0; i < 4 && r == BL_SUCCESS; i++) {
          r = ctx.blit_image(BLPointI(i * 40, 0), sheet, BLRectI(0, 0, 32, 32));
          if (r == BL_SUCCESS)
            r = ctx.blit_image(BLPointI(i * 40, 36), sheet, BLRectI(32, 0, 32, 32));
        }
        // A pattern with an area, repeated.
        BLPattern pattern(sheet, BLRectI(8, 4, 16, 16), BL_EXTEND_MODE_REPEAT);
        if (r == BL_SUCCESS) r = ctx.fill_rect(BLRect(160, 0, 40, 40), pattern);
        if (r == BL_SUCCESS) r = ctx.fill_rect(BLRect(160, 40, 40, 40), pattern);
        return r;
      }), 0u);
    }
    EXPECT_SUCCESS(image_profile(surface, &p));
    // Three areas, each inserted on its second draw of the first frame.
    EXPECT_EQ(p.image_inserts, uint64_t(3));
  }

  INFO("Cached and uncached pictures are byte-identical (blits, bilinear, patterns, XRGB32)");
  {
    BLImage icon, photo, opaque;
    EXPECT_SUCCESS(icon.create(32, 32, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(photo.create(97, 61, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(opaque.create(40, 40, BL_FORMAT_XRGB32));
    EXPECT_SUCCESS(fill_test_image(icon, 2));
    EXPECT_SUCCESS(fill_test_image(photo, 3));
    EXPECT_SUCCESS(fill_test_image(opaque, 4));

    auto scene = [&](BLContext& ctx) {
      BLResult r = BL_SUCCESS;
      for (int i = 0; i < 12 && r == BL_SUCCESS; i++) {
        r = ctx.blit_image(BLPointI(4 + (i % 6) * 40, 4 + (i / 6) * 40), icon);
        if (r == BL_SUCCESS) r = ctx.blit_image(BLRect(250.5 + (i % 3) * 30, 3.25 + (i / 3) * 30, 24, 24), icon);
        if (r == BL_SUCCESS) r = ctx.blit_image(BLPoint(10.5 + i * 3.25, 90.75), opaque);
      }
      BLPattern pattern(photo, BL_EXTEND_MODE_REFLECT);
      pattern.rotate(0.3);
      for (int i = 0; i < 3 && r == BL_SUCCESS; i++)
        r = ctx.fill_circle(60.0 + i * 100.0, 180.0, 45.0, pattern);
      return r;
    };

    BLImage cached, uncached;
    BLD3D12SurfaceProfile pc, pu;
    {
      BLD3D12Surface surface;
      EXPECT_SUCCESS(make_image_surface(surface, 360, 240));
      for (uint32_t frame = 0; frame < 2; frame++) {
        const uint32_t diff = compare_with_cpu(surface, 360, 240, scene, &cached);
        INFO("  cached frame %u: max diff vs CPU %u at (%d, %d)", frame, diff, g_worst_x, g_worst_y);
        EXPECT_LE(diff, kImageMaxDiff);
      }
      EXPECT_SUCCESS(image_profile(surface, &pc));
    }
    {
      BLD3D12Surface surface;
      EXPECT_SUCCESS(make_image_surface(surface, 360, 240));
      EXPECT_SUCCESS(bl_d3d12_surface_set_image_cache_limit(&surface, 1, 0));
      for (uint32_t frame = 0; frame < 2; frame++) {
        const uint32_t diff = compare_with_cpu(surface, 360, 240, scene, &uncached);
        INFO("  uncached frame %u: max diff vs CPU %u at (%d, %d)", frame, diff, g_worst_x, g_worst_y);
        EXPECT_LE(diff, kImageMaxDiff);
      }
      EXPECT_SUCCESS(image_profile(surface, &pu));
    }

    EXPECT_GT(pc.image_hits, uint64_t(0));
    EXPECT_EQ(pu.image_hits + pu.image_misses + pu.image_inserts, uint64_t(0));

    uint32_t diff, pixels;
    image_diff(cached, uncached, &diff, &pixels);
    INFO("  cached: hits %llu, inserts %llu; cached vs uncached: %u different pixels", (unsigned long long)pc.image_hits,
      (unsigned long long)pc.image_inserts, pixels);
    EXPECT_EQ(pixels, 0u);
  }

  INFO("A8 images and masks (Task 6.15): one byte per pixel, cached like the others, the same pixels");
  {
    // The hash of A8 rows: the stride doesn't matter, every byte does (13 bytes: a row tail shorter than a pixel word).
    uint8_t a[13 * 5] {};
    uint8_t b[20 * 5] {};
    for (uint32_t y = 0; y < 5; y++)
      for (uint32_t x = 0; x < 13; x++)
        a[y * 13 + x] = b[y * 20 + x] = uint8_t(y * 13 + x + 1);

    BLD3D12ImageSource sa {};
    sa.pixels = a; sa.stride = 13; sa.width = 13; sa.height = 5; sa.format = BL_FORMAT_A8;
    BLD3D12ImageSource sb = sa;
    sb.pixels = b; sb.stride = 20;

    uint64_t a0, a1, b0, b1;
    bl_d3d12_image_hash(&sa, &a0, &a1);
    bl_d3d12_image_hash(&sb, &b0, &b1);
    EXPECT_EQ(a0, b0);
    EXPECT_EQ(a1, b1);
    for (uint32_t i = 0; i < 65; i += 6) {
      a[i] ^= 0x01u;
      bl_d3d12_image_hash(&sa, &b0, &b1);
      EXPECT_NE(a0, b0);
      EXPECT_NE(a1, b1);
      a[i] ^= 0x01u;
    }

    // Drawn three times per frame: inserted on the second draw, found from the third, by blits and by masks.
    BLImage icon, mask;
    EXPECT_SUCCESS(icon.create(23, 17, BL_FORMAT_A8));
    EXPECT_SUCCESS(mask.create(29, 21, BL_FORMAT_A8));
    for (uint32_t k = 0; k < 2; k++) {
      BLImageData d;
      EXPECT_SUCCESS((k ? mask : icon).make_mutable(&d));
      for (int y = 0; y < d.size.h; y++)
        for (int x = 0; x < d.size.w; x++)
          static_cast<uint8_t*>(d.pixel_data)[intptr_t(y) * d.stride + x] = uint8_t((x + y * 3 + int(k)) % 4 == 0 ? 255 : (x * 37 + y * 11 + int(k) * 5) & 255);
    }

    auto scene = [&](BLContext& ctx) {
      BLResult r = BL_SUCCESS;
      for (int i = 0; i < 3 && r == BL_SUCCESS; i++) {
        r = ctx.blit_image(BLPointI(4 + i * 30, 4), icon);
        if (r == BL_SUCCESS) r = ctx.fill_mask(BLPointI(4 + i * 34, 30), mask, BLRgba32(0xFF40C0F0u));
      }
      return r;
    };

    BLImage cached, uncached;
    BLD3D12SurfaceProfile pc, pu;
    {
      BLD3D12Surface surface;
      EXPECT_SUCCESS(make_image_surface(surface, 128, 64));
      for (uint32_t frame = 0; frame < 2; frame++) {
        const uint32_t diff = compare_with_cpu(surface, 128, 64, scene, &cached);
        INFO("  cached frame %u: max diff vs CPU %u", frame, diff);
        EXPECT_EQ(diff, 0u);
        EXPECT_SUCCESS(image_profile(surface, &pc));
        if (frame == 0) {
          EXPECT_EQ(pc.image_inserts, uint64_t(2));
          EXPECT_EQ(pc.image_hits, uint64_t(2));
        }
        else {
          EXPECT_EQ(pc.image_hits, uint64_t(6));
          EXPECT_EQ(pc.image_misses, uint64_t(0));
        }
      }
    }
    {
      BLD3D12Surface surface;
      EXPECT_SUCCESS(make_image_surface(surface, 128, 64));
      EXPECT_SUCCESS(bl_d3d12_surface_set_image_cache_limit(&surface, 1, 0));
      EXPECT_EQ(compare_with_cpu(surface, 128, 64, scene, &uncached), 0u);
      EXPECT_SUCCESS(image_profile(surface, &pu));
      EXPECT_EQ(pu.image_hits, uint64_t(0));
    }

    uint32_t diff, pixels;
    image_diff(cached, uncached, &diff, &pixels);
    EXPECT_EQ(pixels, 0u);
  }

  INFO("A full cache clears itself once the GPU is done with it, the pictures stay right");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_image_surface(surface, 320, 160));
    // 128 KB: images up to 16 KB (64x64) can be cached, about 8 of them fit.
    EXPECT_SUCCESS(bl_d3d12_surface_set_image_cache_limit(&surface, 128u * 1024u, 0));

    BLImage images[24];
    for (uint32_t i = 0; i < 24; i++) {
      EXPECT_SUCCESS(images[i].create(48, 48, BL_FORMAT_PRGB32));
      EXPECT_SUCCESS(fill_test_image(images[i], 100 + i));
    }

    for (uint32_t frame = 0; frame < 6; frame++) {
      const uint32_t diff = compare_with_cpu(surface, 320, 160, [&](BLContext& ctx) {
        BLResult r = BL_SUCCESS;
        for (uint32_t i = 0; i < 24 && r == BL_SUCCESS; i++) {
          const uint32_t k = (i + frame * 5u) % 24u;
          // Three draws: seen, inserted, found.
          r = ctx.blit_image(BLPointI(int(i % 6) * 52, int(i / 6) * 38), images[k]);
          if (r == BL_SUCCESS) r = ctx.blit_image(BLPointI(int(i % 6) * 52 + 4, int(i / 6) * 38 + 2), images[k]);
          if (r == BL_SUCCESS) r = ctx.blit_image(BLPointI(int(i % 6) * 52 + 2, int(i / 6) * 38 + 5), images[k]);
        }
        return r;
      });
      EXPECT_EQ(diff, 0u);
    }

    BLD3D12SurfaceProfile p;
    EXPECT_SUCCESS(image_profile(surface, &p));
    INFO("  hits %llu, misses %llu, inserts %llu, clears %llu", (unsigned long long)p.image_hits,
      (unsigned long long)p.image_misses, (unsigned long long)p.image_inserts, (unsigned long long)p.image_cache_clears);
    EXPECT_GT(p.image_cache_clears, uint64_t(0));
    EXPECT_GT(p.image_hits, uint64_t(0));

    // One frame of 720 draws, several batches (256 draws each): the cache fills up and is cleared while batches that
    // read it are recorded or in flight.
    const uint32_t diff = compare_with_cpu(surface, 320, 160, [&](BLContext& ctx) {
      BLResult r = BL_SUCCESS;
      for (uint32_t round = 0; round < 10 && r == BL_SUCCESS; round++) {
        for (uint32_t i = 0; i < 24 && r == BL_SUCCESS; i++) {
          const uint32_t k = (i * 7u + round * 3u) % 24u;
          for (uint32_t j = 0; j < 3 && r == BL_SUCCESS; j++)
            r = ctx.blit_image(BLPointI(int(i % 6) * 52 + int(j) * 3, int(i / 6) * 38 + int(round)), images[k]);
        }
      }
      return r;
    });
    EXPECT_EQ(diff, 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    INFO("  720 draws in one frame: hits %llu, misses %llu, inserts %llu, clears %llu, batches %llu",
      (unsigned long long)p.image_hits, (unsigned long long)p.image_misses, (unsigned long long)p.image_inserts,
      (unsigned long long)p.image_cache_clears, (unsigned long long)p.batches);
    EXPECT_GT(p.batches, uint64_t(1));
    EXPECT_GT(p.image_hits, uint64_t(0));

    // The entry limit fills the cache the same way.
    EXPECT_SUCCESS(bl_d3d12_surface_set_image_cache_limit(&surface, 0, 2));
    for (uint32_t frame = 0; frame < 4; frame++) {
      EXPECT_EQ(compare_with_cpu(surface, 320, 160, [&](BLContext& ctx) {
        BLResult r = BL_SUCCESS;
        for (uint32_t i = 0; i < 6 && r == BL_SUCCESS; i++) {
          r = ctx.blit_image(BLPointI(int(i) * 52, 0), images[i]);
          if (r == BL_SUCCESS) r = ctx.blit_image(BLPointI(int(i) * 52, 60), images[i]);
        }
        return r;
      }), 0u);
    }
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_GT(p.image_cache_clears, uint64_t(0));
  }

  INFO("Verify (default): a hash hit whose pixels differ from the stored copy is a miss (a collision is never drawn)");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_image_surface(surface, 128, 48));
    BLImage icon;
    EXPECT_SUCCESS(icon.create(32, 32, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(fill_test_image(icon, 21));

    auto three_blits = [&](BLContext& ctx) {
      BLResult r = BL_SUCCESS;
      for (int i = 0; i < 3 && r == BL_SUCCESS; i++)
        r = ctx.blit_image(BLPointI(4 + i * 40, 4), icon);
      return r;
    };

    BLD3D12SurfaceProfile p;
    EXPECT_EQ(compare_with_cpu(surface, 128, 48, three_blits), 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_inserts, uint64_t(1));
    EXPECT_EQ(p.image_hits, uint64_t(1));
    EXPECT_EQ(p.image_verify_failures, uint64_t(0));

    // The first entry's copy is at offset 0: changing it makes the stored pixels differ while the hash still matches,
    // which is what a collision looks like.
    BLD3D12SurfaceImpl* impl = static_cast<BLD3D12SurfaceImpl*>(surface.impl);
    impl->image_cache.mirror[5] ^= 0x01u;
    EXPECT_EQ(compare_with_cpu(surface, 128, 48, three_blits), 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_hits, uint64_t(0));
    EXPECT_EQ(p.image_verify_failures, uint64_t(3));

    // Hash only (the measured alternative, clears the cache): no copy is kept or compared, every repeat is a hit.
    EXPECT_SUCCESS(bl_d3d12_surface_set_image_cache_match(&surface, 0));
    EXPECT_EQ(compare_with_cpu(surface, 128, 48, three_blits), 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_hits, uint64_t(1));
    EXPECT_EQ(compare_with_cpu(surface, 128, 48, three_blits), 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_hits, uint64_t(3));
    EXPECT_EQ(p.image_verify_failures, uint64_t(0));
  }

  INFO("Tracked images: keyed by address and version, inserted on the first draw, changes reported");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_image_surface(surface, 160, 48));

    BLImage owned;
    EXPECT_SUCCESS(owned.create(24, 24, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(fill_test_image(owned, 31));
    EXPECT_SUCCESS(surface.track_image(owned));

    auto blits = [&](BLContext& ctx) {
      BLResult r = ctx.blit_image(BLPointI(2, 2), owned);
      if (r == BL_SUCCESS) r = ctx.blit_image(BLPointI(30, 2), owned);
      // An area of the image: its own key (another address).
      if (r == BL_SUCCESS) r = ctx.blit_image(BLPointI(60, 2), owned, BLRectI(4, 4, 12, 12));
      return r;
    };

    BLD3D12SurfaceProfile p;
    EXPECT_EQ(compare_with_cpu(surface, 160, 48, blits), 0u);
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_inserts, uint64_t(2));
    EXPECT_EQ(p.image_hits, uint64_t(1));

    // Changed in place and reported: the new pixels are drawn.
    for (uint32_t frame = 0; frame < 3; frame++) {
      {
        BLContext c(owned);
        c.fill_all(BLRgba32(0xFF000000u | (frame * 0x304050u)));
        c.fill_circle(12.0, 12.0, 3.0 + frame, BLRgba32(0x8000FF80u));
        c.end();
      }
      EXPECT_SUCCESS(surface.image_changed(owned));
      EXPECT_EQ(compare_with_cpu(surface, 160, 48, blits), 0u);
    }
    EXPECT_SUCCESS(image_profile(surface, &p));
    EXPECT_EQ(p.image_verify_failures, uint64_t(0));

    // Changed and NOT reported: the contract is broken and the old pixels are drawn (what the prototype trades).
    {
      BLContext c(owned);
      c.fill_all(BLRgba32(0xFFFF0000u));
      c.end();
    }
    EXPECT_GT(compare_with_cpu(surface, 160, 48, blits), 0u);

    // Untracked: hashed again, right pixels. Tracked again: a new version, right pixels.
    EXPECT_SUCCESS(surface.track_image(owned, false));
    EXPECT_EQ(compare_with_cpu(surface, 160, 48, blits), 0u);
    EXPECT_EQ(surface.image_changed(owned), BL_ERROR_INVALID_VALUE);
    {
      BLContext c(owned);
      c.fill_all(BLRgba32(0xFF0000FFu));
      c.end();
    }
    EXPECT_SUCCESS(surface.track_image(owned));
    EXPECT_EQ(compare_with_cpu(surface, 160, 48, blits), 0u);
    EXPECT_SUCCESS(surface.track_image(owned, false));

    // Many images tracked and untracked: removed slots are reused, the table never fills up.
    BLImage many[8];
    for (uint32_t round = 0; round < 200; round++) {
      for (uint32_t i = 0; i < 8; i++) {
        EXPECT_SUCCESS(many[i].create(4 + int(round % 3), 4, BL_FORMAT_PRGB32));
        EXPECT_SUCCESS(surface.track_image(many[i]));
      }
      for (uint32_t i = 0; i < 8; i++)
        EXPECT_SUCCESS(surface.track_image(many[i], false));
    }

    // The limit: 768 tracked images, then BL_ERROR_OUT_OF_MEMORY; untracking makes room again.
    BLImage limit_images[769];
    uint32_t tracked_count = 0;
    BLResult last = BL_SUCCESS;
    for (uint32_t i = 0; i < 769 && last == BL_SUCCESS; i++) {
      EXPECT_SUCCESS(limit_images[i].create(2, 2, BL_FORMAT_PRGB32));
      last = surface.track_image(limit_images[i]);
      tracked_count += last == BL_SUCCESS;
    }
    EXPECT_EQ(tracked_count, 768u);
    EXPECT_EQ(last, BL_ERROR_OUT_OF_MEMORY);
    EXPECT_SUCCESS(surface.track_image(limit_images[0], false));
    EXPECT_SUCCESS(surface.track_image(limit_images[768]));
    for (uint32_t i = 0; i < 769; i++) {
      surface.track_image(limit_images[i], false);
      limit_images[i].reset();
    }
  }

  INFO("Invalid arguments");
  {
    EXPECT_EQ(bl_d3d12_surface_set_image_cache_match(nullptr, 0), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(bl_d3d12_surface_track_image(nullptr, nullptr, true), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(bl_d3d12_surface_image_changed(nullptr, nullptr), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(bl_d3d12_surface_set_image_cache_limit(nullptr, 0, 0), BL_ERROR_INVALID_VALUE);
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_image_surface(surface, 16, 16));
    BLContext ctx;
    EXPECT_SUCCESS(ctx.begin(surface));
    EXPECT_EQ(bl_d3d12_surface_set_image_cache_limit(&surface, 0, 0), BL_ERROR_INVALID_STATE);
    EXPECT_EQ(bl_d3d12_surface_set_image_cache_match(&surface, 1), BL_ERROR_INVALID_STATE);
    EXPECT_SUCCESS(ctx.end());
    EXPECT_EQ(bl_d3d12_surface_set_image_cache_match(&surface, 2), BL_ERROR_INVALID_VALUE);
    EXPECT_SUCCESS(bl_d3d12_surface_set_image_cache_limit(&surface, 0, 0));
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
