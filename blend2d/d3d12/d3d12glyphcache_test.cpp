// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/core/context.h>
#include <blend2d/core/font.h>
#include <blend2d/core/glyphbuffer.h>
#include <blend2d/core/image.h>
#include <blend2d/d3d12/d3d12surface_p.h>
#include <blend2d-testing/resources/abeezee_regular_ttf.h>

namespace bl {
namespace Tests {

// bl::Tests - D3D12 Glyph Cache - Utilities
// =========================================

// The CPU context is the reference of the scenes, both flatten with the smallest tolerance (as the surface test).
static constexpr double kGlyphTolerance = 0.01;
static constexpr uint32_t kGlyphMaxDiff = 5;

static BLResult glyph_read_surface(BLD3D12SurfaceCore& surface, BLImage& out) noexcept {
  BLD3D12SurfaceImpl* impl = static_cast<BLD3D12SurfaceImpl*>(surface.impl);
  if (!impl)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  BL_PROPAGATE(bl_d3d12_surface_drain_batches(impl));
  BL_PROPAGATE(out.create(int(impl->target.width), int(impl->target.height), BL_FORMAT_PRGB32));

  BLImageData data;
  BL_PROPAGATE(out.make_mutable(&data));
  return bl_d3d12_render_target_read_back_raw(&impl->target, data.pixel_data, data.stride);
}

// Largest difference of any channel and number of pixels that differ at all.
static void glyph_image_diff(const BLImage& a, const BLImage& b, uint32_t* max_diff, uint32_t* pixels) noexcept {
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
        worst = diff > worst ? diff : worst;
      }
    }
  }
  *max_diff = worst;
  *pixels = n;
}

struct GlyphFonts {
  BLFontData data;
  BLFontFace face;
  BLFont font11;
  BLFont font15;
  BLFont font16;
  BLFont font40;

  BLResult init() noexcept {
    BL_PROPAGATE(data.create_from_data(resource_abeezee_regular_ttf, sizeof(resource_abeezee_regular_ttf)));
    BL_PROPAGATE(face.create_from_data(data, 0));
    BL_PROPAGATE(font11.create_from_face(face, 11.0f));
    BL_PROPAGATE(font15.create_from_face(face, 15.0f));
    BL_PROPAGATE(font16.create_from_face(face, 16.0f));
    return font40.create_from_face(face, 40.0f);
  }
};

static BLResult make_glyph_surface(BLD3D12Surface& surface, uint32_t w, uint32_t h) noexcept {
  BLD3D12SurfaceCreateInfo info {};
  info.width = w;
  info.height = h;
  BL_PROPAGATE(surface.create(info));
  return bl_d3d12_surface_set_profiling(&surface, true);
}

static BLResult glyph_profile(BLD3D12Surface& surface, BLD3D12SurfaceProfile* p) noexcept {
  *p = BLD3D12SurfaceProfile{};
  return bl_d3d12_surface_get_profile(&surface, p, true);
}

// Text at fractional positions, several sizes, rotated and scaled, repeated glyphs, an explicit glyph run.
static BLResult draw_text_scene(BLContext& ctx, const GlyphFonts& f) noexcept {
  BLResult r = ctx.set_flatten_tolerance(kGlyphTolerance);
  if (r == BL_SUCCESS) r = ctx.fill_all(BLRgba32(0xFFFFFFFFu));
  for (uint32_t i = 0; i < 24 && r == BL_SUCCESS; i++) {
    const BLFont& font = (i & 1) ? f.font15 : f.font11;
    r = ctx.fill_utf8_text(BLPoint(3.37 * i + 5.123, 14.0 + i * 11.71), font, "The quick brown fox 0123 jumps", SIZE_MAX, BLRgba32(0xFF000000u | (i * 0x0A1B2Cu)));
  }
  if (r == BL_SUCCESS) r = ctx.save();
  if (r == BL_SUCCESS) r = ctx.rotate(0.3, 220.0, 150.0);
  if (r == BL_SUCCESS) r = ctx.fill_utf8_text(BLPoint(150.25, 150.5), f.font16, "Rotated glyphs, same font", SIZE_MAX, BLRgba32(0xC0802040u));
  if (r == BL_SUCCESS) r = ctx.restore();
  if (r == BL_SUCCESS) r = ctx.save();
  if (r == BL_SUCCESS) r = ctx.scale(1.7, 1.3);
  if (r == BL_SUCCESS) r = ctx.fill_utf8_text(BLPoint(120.4, 40.6), f.font11, "Scaled 11px", SIZE_MAX, BLRgba32(0xFF2040C0u));
  if (r == BL_SUCCESS) r = ctx.restore();
  if (r == BL_SUCCESS) r = ctx.fill_utf8_text(BLPoint(10.5, 290.25), f.font40, "llllWWWWgg@@", SIZE_MAX, BLRgba32(0x80206020u));
  return r;
}

// Draws the scene on `surface` (record and entry limits of its glyph cache, 0 = all) and on the CPU context.
static bool render_text_scene(const char* what, const GlyphFonts& f, uint32_t record_limit, uint32_t entry_limit, BLImage& gpu, BLD3D12SurfaceProfile* p) noexcept {
  const uint32_t w = 400, h = 300;
  BLD3D12Surface surface;
  if (make_glyph_surface(surface, w, h) != BL_SUCCESS || bl_d3d12_surface_set_glyph_cache_limit(&surface, record_limit, entry_limit) != BL_SUCCESS) {
    INFO("  %s: surface creation failed", what);
    return false;
  }

  // Twice: the second frame is drawn from the cache (when it holds the glyphs).
  BLResult r = BL_SUCCESS;
  for (uint32_t frame = 0; frame < 2 && r == BL_SUCCESS; frame++) {
    BLContext ctx;
    r = ctx.begin(surface);
    if (r == BL_SUCCESS) r = draw_text_scene(ctx, f);
    BLResult e = ctx.end();
    if (r == BL_SUCCESS) r = e;
  }
  if (r == BL_SUCCESS) r = glyph_read_surface(surface, gpu);
  if (r == BL_SUCCESS) r = glyph_profile(surface, p);
  if (r != BL_SUCCESS) {
    INFO("  %s: drawing failed (0x%08X)", what, unsigned(r));
    return false;
  }

  BLImage cpu;
  if (cpu.create(int(w), int(h), BL_FORMAT_PRGB32) != BL_SUCCESS)
    return false;
  {
    BLContext ctx(cpu);
    draw_text_scene(ctx, f);
    ctx.end();
  }

  uint32_t diff, pixels;
  glyph_image_diff(gpu, cpu, &diff, &pixels);
  INFO("  %s: hits %llu, misses %llu, clears %llu, uncached runs %llu; vs CPU max diff %u (%u px)", what,
    (unsigned long long)p->glyph_hits, (unsigned long long)p->glyph_misses, (unsigned long long)p->glyph_cache_clears,
    (unsigned long long)p->glyph_uncached_runs, diff, pixels);
  return diff <= kGlyphMaxDiff;
}

// Number of glyphs of `text` shaped with `font` and of distinct glyph ids among them.
static void count_glyphs(const BLFont& font, const char* text, uint32_t* total, uint32_t* distinct) noexcept {
  BLGlyphBuffer gb;
  gb.set_utf8_text(text);
  font.shape(gb);
  const BLGlyphRun& run = gb.glyph_run();
  const uint32_t* ids = static_cast<const uint32_t*>(run.glyph_data);

  *total = uint32_t(run.size);
  *distinct = 0;
  for (size_t i = 0; i < run.size; i++) {
    bool seen = false;
    for (size_t j = 0; j < i; j++)
      seen |= ids[j] == ids[i];
    *distinct += !seen;
  }
}

// Draws `text` with each font of `fonts` at `origin`, under `scale` and `tolerance`, in one context.
static BLResult draw_texts(BLD3D12Surface& surface, const BLFont* const* fonts, uint32_t count, const char* text, double tolerance = kGlyphTolerance, double scale = 1.0, BLPoint origin = BLPoint(10.25, 30.5)) noexcept {
  BLContext ctx;
  BLResult r = ctx.begin(surface);
  if (r == BL_SUCCESS) r = ctx.set_flatten_tolerance(tolerance);
  if (r == BL_SUCCESS) r = ctx.scale(scale);
  for (uint32_t i = 0; i < count && r == BL_SUCCESS; i++)
    r = ctx.fill_utf8_text(origin, *fonts[i], text, SIZE_MAX, BLRgba32(0xFF000000u));
  BLResult e = ctx.end();
  return r != BL_SUCCESS ? r : e;
}

// bl::Tests - D3D12 Glyph Cache
// =============================

UNIT(d3d12_glyph_cache, BL_TEST_GROUP_RENDERING_CONTEXT) {
  GlyphFonts f;
  EXPECT_SUCCESS(f.init());

  INFO("Glyphs are decoded once and found afterwards, also by the next context on the surface");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_glyph_surface(surface, 200, 60));

    uint32_t total, distinct;
    count_glyphs(f.font15, "Hello, cached glyphs", &total, &distinct);
    EXPECT_LT(distinct, total);

    const BLFont* fonts[] = { &f.font15 };
    BLD3D12SurfaceProfile p;
    EXPECT_SUCCESS(draw_texts(surface, fonts, 1, "Hello, cached glyphs"));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_EQ(p.glyph_misses, uint64_t(distinct));
    EXPECT_EQ(p.glyph_hits, uint64_t(total - distinct));
    EXPECT_EQ(p.glyph_uncached_runs, uint64_t(0));

    EXPECT_SUCCESS(draw_texts(surface, fonts, 1, "Hello, cached glyphs"));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_EQ(p.glyph_misses, uint64_t(0));
    EXPECT_EQ(p.glyph_hits, uint64_t(total));
    EXPECT_EQ(p.glyph_cache_clears, uint64_t(0));
  }

  INFO("A new size, 2x2 transform, tolerance or font face decodes again; a new position doesn't");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_glyph_surface(surface, 200, 60));

    uint32_t total, distinct;
    count_glyphs(f.font15, "Keys", &total, &distinct);

    const BLFont* f15[] = { &f.font15 };
    const BLFont* f16[] = { &f.font16 };
    BLD3D12SurfaceProfile p;
    EXPECT_SUCCESS(draw_texts(surface, f15, 1, "Keys"));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_EQ(p.glyph_misses, uint64_t(distinct));

    EXPECT_SUCCESS(draw_texts(surface, f15, 1, "Keys", kGlyphTolerance, 1.0, BLPoint(77.125, 41.75)));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_EQ(p.glyph_misses, uint64_t(0));

    EXPECT_SUCCESS(draw_texts(surface, f16, 1, "Keys"));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_EQ(p.glyph_misses, uint64_t(distinct));

    EXPECT_SUCCESS(draw_texts(surface, f15, 1, "Keys", kGlyphTolerance, 1.25));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_EQ(p.glyph_misses, uint64_t(distinct));

    EXPECT_SUCCESS(draw_texts(surface, f15, 1, "Keys", 0.2));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_EQ(p.glyph_misses, uint64_t(distinct));

    // Another face of the same data has another unique id.
    BLFontFace face2;
    BLFont font2;
    EXPECT_SUCCESS(face2.create_from_data(f.data, 0));
    EXPECT_SUCCESS(font2.create_from_face(face2, 15.0f));
    const BLFont* f2[] = { &font2 };
    EXPECT_SUCCESS(draw_texts(surface, f2, 1, "Keys"));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_EQ(p.glyph_misses, uint64_t(distinct));
  }

  INFO("Cached text matches the uncached path and the CPU context");
  {
    BLImage cached, uncached;
    BLD3D12SurfaceProfile pc, pu;
    EXPECT_TRUE(render_text_scene("cached", f, 0, 0, cached, &pc));
    // A record limit of 1 lets no glyph into the cache: every run takes the outline path (the reference).
    EXPECT_TRUE(render_text_scene("uncached", f, 1, 0, uncached, &pu));

    EXPECT_GT(pc.glyph_hits, uint64_t(0));
    EXPECT_EQ(pc.glyph_uncached_runs, uint64_t(0));
    EXPECT_EQ(pu.glyph_hits + pu.glyph_misses, uint64_t(0));
    EXPECT_GT(pu.glyph_uncached_runs, uint64_t(0));

    // The cached vertices differ from the uncached ones by float rounding (~1e-4 px): a level on a few pixels at most.
    uint32_t diff, pixels;
    glyph_image_diff(cached, uncached, &diff, &pixels);
    INFO("  cached vs uncached: max diff %u (%u px of 120000)", diff, pixels);
    EXPECT_LE(diff, 1u);
    EXPECT_LE(pixels, 200u);
  }

  INFO("A full cache clears itself and goes on; a run larger than the whole cache is drawn uncached");
  {
    // 8 entries: the scene has many more distinct glyphs per frame, but every run has fewer than 8.
    BLImage small_cache;
    BLD3D12SurfaceProfile p;
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_glyph_surface(surface, 200, 60));
    EXPECT_SUCCESS(bl_d3d12_surface_set_glyph_cache_limit(&surface, 0, 8));

    const BLFont* fonts[] = { &f.font15 };
    const char* texts[] = { "abcd", "efgh", "ijkl", "mnop", "qrst", "abcd" };
    for (const char* text : texts)
      EXPECT_SUCCESS(draw_texts(surface, fonts, 1, text));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_GT(p.glyph_cache_clears, uint64_t(0));
    EXPECT_EQ(p.glyph_uncached_runs, uint64_t(0));

    // 12 distinct glyphs in one run, 8 entries: prepared twice (the second time on an empty cache), then uncached.
    EXPECT_SUCCESS(draw_texts(surface, fonts, 1, "ABCDEFGHIJKL"));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_EQ(p.glyph_uncached_runs, uint64_t(1));

    // The scene with a small record pool (its glyphs need ~1600 records: it clears every frame) still matches the CPU
    // context.
    EXPECT_TRUE(render_text_scene("small record pool", f, 800, 0, small_cache, &p));
    EXPECT_GT(p.glyph_cache_clears, uint64_t(0));
  }

  INFO("Runs with vertices beyond +-32768 px are drawn uncached");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_glyph_surface(surface, 200, 60));
    const BLFont* fonts[] = { &f.font15 };
    BLD3D12SurfaceProfile p;
    EXPECT_SUCCESS(draw_texts(surface, fonts, 1, "far", kGlyphTolerance, 1.0, BLPoint(40000.0, 30.0)));
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_EQ(p.glyph_uncached_runs, uint64_t(1));
  }

  // The cached segment bound is computed once in glyph-local coordinates; the GPU counts the segments of the
  // translated float points. A bound below the count would overflow the group's capacity, which `end()` -> flush
  // reports as BL_ERROR_OUT_OF_MEMORY. Every glyph is drawn at many fractional positions up to x = 16000 (where the
  // float ulp is largest within the target) and every tolerance.
  INFO("The cached bounds hold at any position and tolerance");
  {
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_glyph_surface(surface, 16384, 48));

    static const double tolerances[] = { 0.001, 0.01, 0.05, 0.2, 1.0, 10.0 };
    for (double tolerance : tolerances) {
      BLContext ctx;
      EXPECT_SUCCESS(ctx.begin(surface));
      EXPECT_SUCCESS(ctx.set_flatten_tolerance(tolerance));
      for (uint32_t i = 0; i < 160; i++) {
        const double x = double(i) * 99.73 + double(i % 7) * 0.1371;
        const BLFont& font = (i & 1) ? f.font40 : f.font11;
        EXPECT_SUCCESS(ctx.fill_utf8_text(BLPoint(x, 36.0 + (i % 5) * 0.21), font, "aeg@WS%&8", SIZE_MAX, BLRgba32(0xFF000000u)));
      }
      EXPECT_SUCCESS(ctx.flush(BL_CONTEXT_FLUSH_SYNC));
      EXPECT_SUCCESS(ctx.end());
    }

    BLD3D12SurfaceProfile p;
    EXPECT_SUCCESS(glyph_profile(surface, &p));
    EXPECT_LE(p.segments_used, p.segments_reserved);
    EXPECT_EQ(p.glyph_uncached_runs, uint64_t(0));
    INFO("  segments used %llu of %llu reserved", (unsigned long long)p.segments_used, (unsigned long long)p.segments_reserved);
  }

  INFO("Invalid arguments");
  {
    EXPECT_EQ(bl_d3d12_surface_set_glyph_cache_limit(nullptr, 0, 0), BL_ERROR_INVALID_VALUE);
    BLD3D12Surface surface;
    EXPECT_SUCCESS(make_glyph_surface(surface, 16, 16));
    BLContext ctx;
    EXPECT_SUCCESS(ctx.begin(surface));
    EXPECT_EQ(bl_d3d12_surface_set_glyph_cache_limit(&surface, 0, 0), BL_ERROR_INVALID_STATE);
    EXPECT_SUCCESS(ctx.end());
    EXPECT_SUCCESS(bl_d3d12_surface_set_glyph_cache_limit(&surface, 0, 0));
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
