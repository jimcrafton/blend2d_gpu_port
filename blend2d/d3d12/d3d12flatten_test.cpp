// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12merge_test_p.h>

#include <algorithm>
#include <math.h>
#include <string.h>

namespace bl {
namespace Tests {

struct Segment {
  float a[2];
  float b[2];
};

struct RefSegment {
  double a[2];
  double b[2];
};

static constexpr uint32_t kMaxCapacity = 1u << 17;
static constexpr double kTolerance = 0.25;
static constexpr uint32_t kReferenceSamples = 512;

// Static storage, the tests are single threaded.
static Segment g_segments[kMaxCapacity];
static RefSegment g_reference[kMaxCapacity];
static uint64_t g_keys_a[kMaxCapacity];
static uint64_t g_keys_b[kMaxCapacity];

// bl::Tests - D3D12 Flatten - Harness
// ===================================

// What the flatten step was given: the path's record count, the segment capacity, and the host's segment bound of the
// records (Task 6.9c, `BLD3D12FlattenBounds`).
struct FlattenResult {
  uint32_t record_count;
  uint32_t capacity;
  uint64_t segment_bound;
};

// The flatten step of the merged passes (Task 6.9b-3, the only path): one draw per group, its segments read back.
struct FlattenHarness {
  // Every test path lies inside the target, so its box covers all of them.
  static constexpr uint32_t kTargetSize = 512;
  // Bin entries reserved per draw, never exceeded by the test paths.
  static constexpr uint32_t kEntryBound = 1u << 22;

  MergeTestHarness m;

  BLResult init() noexcept { return m.init(kTargetSize, kTargetSize); }

  // Flattens `view` with `capacity` segments, waits for the GPU and reads back `g_segments`. `stored` receives
  // min(counter, capacity). Returns `BL_ERROR_OUT_OF_MEMORY` (and the data) when the capacity overflowed.
  BLResult run(const BLPathView& view, float tolerance, uint32_t capacity, FlattenResult* out, uint32_t* counter, uint32_t* stored) noexcept {
    *out = FlattenResult{};
    *counter = 0;
    *stored = 0;

    const BLD3D12RasterParams params { BL_FILL_RULE_NON_ZERO, BL_COMP_OP_SRC_OVER, 0xFFFFFFFFu };
    const MergeTestDraw draw { &view, tolerance, capacity, kEntryBound, m.full_box(), &params };
    const BLResult result = m.run(draw);
    if (!m.mapped)
      return result;

    out->record_count = m.out.record_count;
    out->capacity = m.out.segment_capacity;
    out->segment_bound = m.bounds.segments;
    *counter = m.segment_counter();
    *stored = m.stored_segments();
    for (uint32_t i = 0; i < *stored; i++)
      m.segment(i, &g_segments[i]);
    return result;
  }
};

// bl::Tests - D3D12 Flatten - Reference
// =====================================

struct Lcg {
  uint32_t state;
  uint32_t next() noexcept { state = state * 1664525u + 1013904223u; return state >> 8; }
  // [0, range)
  double uniform(double range) noexcept { return double(next() & 0xFFFFu) * (range / 65536.0); }
};

// Random closed and open shapes: triangles, quads and cubics. Every other shape omits `close()` so that the implicit
// closing of the pass is exercised.
static void build_random_path(BLPath& path, uint32_t shapes, uint32_t seed) noexcept {
  Lcg rng { seed };
  for (uint32_t i = 0; i < shapes; i++) {
    path.move_to(rng.uniform(200), rng.uniform(200));
    switch (rng.next() % 3u) {
      case 0:
        path.line_to(rng.uniform(200), rng.uniform(200));
        path.line_to(rng.uniform(200), rng.uniform(200));
        break;
      case 1:
        path.quad_to(rng.uniform(200), rng.uniform(200), rng.uniform(200), rng.uniform(200));
        break;
      default:
        path.cubic_to(rng.uniform(200), rng.uniform(200), rng.uniform(200), rng.uniform(200), rng.uniform(200), rng.uniform(200));
        break;
    }
    if (i & 1u)
      path.close();
  }
}

// Densely samples the path (double precision, independent of the shader) with all subpaths closed.
static uint32_t build_reference(const BLPathView& v) noexcept {
  uint32_t count = 0;
  double cur[2] = {}, start[2] = {};
  bool open = false;

  auto add = [&](const double (&a)[2], const double (&b)[2]) noexcept {
    if (count < kMaxCapacity) {
      g_reference[count].a[0] = a[0]; g_reference[count].a[1] = a[1];
      g_reference[count].b[0] = b[0]; g_reference[count].b[1] = b[1];
      count++;
    }
  };
  auto close = [&]() noexcept {
    if (open && (cur[0] != start[0] || cur[1] != start[1]))
      add(cur, start);
    open = false;
    cur[0] = start[0]; cur[1] = start[1];
  };

  for (size_t i = 0; i < v.size; i++) {
    const BLPoint* p = v.vertex_data + i;
    switch (v.command_data[i]) {
      case BL_PATH_CMD_MOVE:
        close();
        start[0] = cur[0] = p->x; start[1] = cur[1] = p->y;
        break;
      case BL_PATH_CMD_ON: {
        double to[2] = { p->x, p->y };
        add(cur, to);
        cur[0] = to[0]; cur[1] = to[1];
        open = true;
        break;
      }
      case BL_PATH_CMD_QUAD:
      case BL_PATH_CMD_CUBIC: {
        const bool quad = v.command_data[i] == BL_PATH_CMD_QUAD;
        double q[4][2] = {{cur[0], cur[1]}};
        uint32_t np = quad ? 2 : 3;
        for (uint32_t k = 0; k < np; k++) {
          q[k + 1][0] = p[k].x;
          q[k + 1][1] = p[k].y;
        }
        double prev[2] = { cur[0], cur[1] };
        for (uint32_t s = 1; s <= kReferenceSamples; s++) {
          double t = double(s) / kReferenceSamples, u = 1.0 - t, pt[2];
          for (int c = 0; c < 2; c++) {
            pt[c] = quad ? u * u * q[0][c] + 2 * u * t * q[1][c] + t * t * q[2][c]
                         : u * u * u * q[0][c] + 3 * u * u * t * q[1][c] + 3 * u * t * t * q[2][c] + t * t * t * q[3][c];
          }
          add(prev, pt);
          prev[0] = pt[0]; prev[1] = pt[1];
        }
        cur[0] = q[np][0]; cur[1] = q[np][1];
        open = true;
        i += np - 1;
        break;
      }
      default:
        close();
        break;
    }
  }
  close();
  return count;
}

static double distance_to_segment(const double (&p)[2], const double (&a)[2], const double (&b)[2]) noexcept {
  double dx = b[0] - a[0], dy = b[1] - a[1];
  double len2 = dx * dx + dy * dy;
  double t = len2 > 0 ? ((p[0] - a[0]) * dx + (p[1] - a[1]) * dy) / len2 : 0.0;
  t = t < 0 ? 0 : (t > 1 ? 1 : t);
  double ex = a[0] + dx * t - p[0], ey = a[1] + dy * t - p[1];
  return sqrt(ex * ex + ey * ey);
}

// Every produced segment must be a chord of the true path (midpoint within tolerance of the dense reference).
static bool segments_follow_reference(uint32_t stored, uint32_t ref_count) noexcept {
  const double limit = kTolerance + 0.02;
  for (uint32_t i = 0; i < stored; i++) {
    const Segment& s = g_segments[i];
    double a[2] = { s.a[0], s.a[1] }, b[2] = { s.b[0], s.b[1] };
    double mid[2] = { (a[0] + b[0]) * 0.5, (a[1] + b[1]) * 0.5 };
    double dm = 1e30, da = 1e30, db = 1e30;
    for (uint32_t r = 0; r < ref_count; r++) {
      dm = std::min(dm, distance_to_segment(mid, g_reference[r].a, g_reference[r].b));
      da = std::min(da, distance_to_segment(a, g_reference[r].a, g_reference[r].b));
      db = std::min(db, distance_to_segment(b, g_reference[r].a, g_reference[r].b));
    }
    if (dm > limit || da > 0.01 || db > 0.01)
      return false;
  }
  return true;
}

// Every point of the true path must be close to some produced segment.
static bool reference_covered(uint32_t stored, uint32_t ref_count) noexcept {
  const double limit = kTolerance + 0.02;
  for (uint32_t r = 0; r < ref_count; r += 16) {
    double best = 1e30;
    for (uint32_t i = 0; i < stored; i++) {
      double a[2] = { g_segments[i].a[0], g_segments[i].a[1] }, b[2] = { g_segments[i].b[0], g_segments[i].b[1] };
      best = std::min(best, distance_to_segment(g_reference[r].a, a, b));
    }
    if (best > limit)
      return false;
  }
  return true;
}

static uint64_t point_key(const float (&p)[2]) noexcept {
  uint32_t x, y;
  memcpy(&x, &p[0], 4);
  memcpy(&y, &p[1], 4);
  return (uint64_t(x) << 32) | y;
}

// All subpaths are closed, so the multiset of segment start points equals the multiset of end points, bit for bit.
static bool is_connected(uint32_t stored) noexcept {
  for (uint32_t i = 0; i < stored; i++) {
    g_keys_a[i] = point_key(g_segments[i].a);
    g_keys_b[i] = point_key(g_segments[i].b);
  }
  std::sort(g_keys_a, g_keys_a + stored);
  std::sort(g_keys_b, g_keys_b + stored);
  return memcmp(g_keys_a, g_keys_b, size_t(stored) * sizeof(uint64_t)) == 0;
}

// Order independent signature of the current `g_segments`: sorted segments hashed (FNV-1a).
static uint64_t segments_signature(uint32_t stored) noexcept {
  std::sort(g_segments, g_segments + stored, [](const Segment& l, const Segment& r) noexcept {
    return memcmp(&l, &r, sizeof(Segment)) < 0;
  });
  uint64_t h = 1469598103934665603ull;
  const uint8_t* bytes = reinterpret_cast<const uint8_t*>(g_segments);
  for (size_t i = 0; i < size_t(stored) * sizeof(Segment); i++)
    h = (h ^ bytes[i]) * 1099511628211ull;
  return h;
}

// bl::Tests - D3D12 Flatten - Unit
// ================================

UNIT(d3d12_flatten, BL_TEST_GROUP_RENDERING_CONTEXT) {
  FlattenHarness h;
  BLResult dr = h.init();
  if (dr != BL_SUCCESS) {
    INFO("Skipped, no usable D3D12 hardware adapter (error 0x%08X)", unsigned(dr));
    return;
  }

  const float tol = float(kTolerance);
  FlattenResult out;
  uint32_t counter, stored;

  INFO("Lines are emitted one to one, open subpaths are closed, degenerate lines are dropped");
  {
    BLPath path;
    path.move_to(0, 0);
    path.line_to(10, 0);
    path.line_to(10, 10);
    path.line_to(10, 10); // Degenerate.
    path.line_to(0, 10);
    path.close();         // 4 segments.
    path.move_to(20, 20);
    path.line_to(30, 20);
    path.line_to(25, 30); // Open, implicitly closed: 3 segments.

    EXPECT_SUCCESS(h.run(path.view(), tol, 1024, &out, &counter, &stored));
    EXPECT_EQ(out.record_count, 7u);
    EXPECT_EQ(counter, 7u);
    EXPECT_EQ(stored, 7u);
    EXPECT_TRUE(is_connected(stored));
  }

  INFO("Curves stay within tolerance of the true curve (circle, ellipse, random quads and cubics)");
  {
    BLPath path;
    path.add_circle(BLCircle(100, 100, 80));
    path.add_ellipse(BLEllipse(300, 100, 60, 30));
    BLPath random;
    build_random_path(random, 40, 12345);
    path.add_path(random);

    uint32_t ref_count = build_reference(path.view());
    EXPECT_SUCCESS(h.run(path.view(), tol, kMaxCapacity, &out, &counter, &stored));
    EXPECT_GT(counter, 100u);
    EXPECT_EQ(counter, stored);
    EXPECT_TRUE(is_connected(stored));
    EXPECT_TRUE(segments_follow_reference(stored, ref_count));
    EXPECT_TRUE(reference_covered(stored, ref_count));

    INFO("A tighter tolerance produces more segments");
    uint32_t coarse = counter;
    EXPECT_SUCCESS(h.run(path.view(), tol * 0.25f, kMaxCapacity, &out, &counter, &stored));
    EXPECT_GT(counter, coarse);
    EXPECT_TRUE(is_connected(stored));
  }

  INFO("Record counts around wave and group boundaries");
  {
    static const uint32_t shapes[] = { 1, 2, 31, 32, 33, 63, 64, 65, 127, 128, 129, 300 };
    for (uint32_t n : shapes) {
      BLPath path;
      build_random_path(path, n, 777u + n);
      EXPECT_SUCCESS(h.run(path.view(), tol, kMaxCapacity, &out, &counter, &stored));
      EXPECT_EQ(counter, stored);
      EXPECT_GT(counter, 0u);
      EXPECT_TRUE(is_connected(stored));
    }
  }

  INFO("Many curves across many thread groups are deterministic as a set");
  {
    BLPath path;
    build_random_path(path, 3000, 99);
    EXPECT_SUCCESS(h.run(path.view(), tol, kMaxCapacity, &out, &counter, &stored));
    EXPECT_GT(out.record_count, 3000u);
    EXPECT_EQ(counter, stored);
    EXPECT_TRUE(is_connected(stored));
    uint32_t first_count = counter;
    uint64_t first = segments_signature(stored);

    for (int run = 0; run < 3; run++) {
      EXPECT_SUCCESS(h.run(path.view(), tol, kMaxCapacity, &out, &counter, &stored));
      EXPECT_EQ(counter, first_count);
      EXPECT_TRUE(segments_signature(stored) == first);
    }
  }

  // The context reserves exactly the bound as the segment capacity, so it must never be below what the GPU emits. It
  // is Wang's count of the shader plus one per curve, so it is also at most the real count plus two per record.
  INFO("The host segment bound (Task 6.9c) is never below the GPU's count and stays tight, at many tolerances");
  {
    static const float tolerances[] = { 0.001f, 0.005f, 0.01f, 0.05f, 0.1f, 0.25f, 0.5f, 1.0f, 3.0f, 10.0f };
    uint32_t seed = 31;
    for (float t : tolerances) {
      for (uint32_t k = 0; k < 4; k++) {
        BLPath path;
        build_random_path(path, 200, seed++);
        path.add_circle(BLCircle(100 + k * 30, 100, 3 + k * 40));
        EXPECT_SUCCESS(h.run(path.view(), t, kMaxCapacity, &out, &counter, &stored));
        if (!(uint64_t(counter) <= out.segment_bound) || !(out.segment_bound <= uint64_t(counter) + 2u * out.record_count))
          INFO("tolerance %g, path %u: %u segments, bound %llu, %u records", double(t), k, counter, (unsigned long long)out.segment_bound, out.record_count);
        EXPECT_LE(uint64_t(counter), out.segment_bound);
        EXPECT_LE(out.segment_bound, uint64_t(counter) + 2u * out.record_count);
      }
    }
  }

  INFO("Overflow keeps counting but never stores past the capacity, the batch reports it");
  {
    BLPath path;
    build_random_path(path, 100, 4242);
    uint32_t ref_count = build_reference(path.view());

    EXPECT_SUCCESS(h.run(path.view(), tol, kMaxCapacity, &out, &counter, &stored));
    uint32_t full = counter;
    EXPECT_GT(full, 64u);

    EXPECT_EQ(h.run(path.view(), tol, 64, &out, &counter, &stored), bl_make_error(BL_ERROR_OUT_OF_MEMORY));
    EXPECT_EQ(counter, full);
    EXPECT_EQ(stored, 64u);
    EXPECT_EQ(out.capacity, 64u);
    EXPECT_TRUE(segments_follow_reference(stored, ref_count));
  }

  INFO("Empty paths and invalid input");
  {
    BLPathView empty {};
    EXPECT_SUCCESS(h.run(empty, tol, 16, &out, &counter, &stored));
    EXPECT_EQ(out.record_count, 0u);

    BLPath path;
    path.move_to(0, 0);
    path.line_to(10, 10);
    EXPECT_EQ(h.run(path.view(), 0.0f, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(h.run(path.view(), -1.0f, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(h.run(path.view(), tol, 0, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_VALUE));

    {
      const uint8_t cmds[] = { BL_PATH_CMD_MOVE, BL_PATH_CMD_ON };
      const BLPoint pts[] = { BLPoint(0, 0), BLPoint(NAN, 1) };
      BLPathView view { cmds, pts, 2 };
      EXPECT_EQ(h.run(view, tol, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_GEOMETRY));
    }
    {
      const uint8_t cmds[] = { BL_PATH_CMD_ON };
      const BLPoint pts[] = { BLPoint(1, 1) };
      BLPathView view { cmds, pts, 1 };
      EXPECT_EQ(h.run(view, tol, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_GEOMETRY));
    }
    {
      const uint8_t cmds[] = { BL_PATH_CMD_MOVE, BL_PATH_CMD_QUAD };
      const BLPoint pts[] = { BLPoint(0, 0), BLPoint(1, 1) };
      BLPathView view { cmds, pts, 2 };
      EXPECT_EQ(h.run(view, tol, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_GEOMETRY));
    }
    {
      const uint8_t cmds[] = { BL_PATH_CMD_MOVE, BL_PATH_CMD_CUBIC, BL_PATH_CMD_CUBIC };
      const BLPoint pts[] = { BLPoint(0, 0), BLPoint(1, 1), BLPoint(2, 2) };
      BLPathView view { cmds, pts, 3 };
      EXPECT_EQ(h.run(view, tol, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_GEOMETRY));
    }
    // A conic must be the complete [CONIC, WEIGHT, ON] (Task 6.13).
    {
      const uint8_t cmds[] = { BL_PATH_CMD_MOVE, BL_PATH_CMD_CONIC, BL_PATH_CMD_ON, BL_PATH_CMD_WEIGHT };
      const BLPoint pts[] = { BLPoint(0, 0), BLPoint(1, 1), BLPoint(2, 0), BLPoint(0.5, NAN) };
      BLPathView view { cmds, pts, 4 };
      EXPECT_EQ(h.run(view, tol, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_GEOMETRY));
    }
    {
      const uint8_t cmds[] = { BL_PATH_CMD_MOVE, BL_PATH_CMD_CONIC, BL_PATH_CMD_WEIGHT };
      const BLPoint pts[] = { BLPoint(0, 0), BLPoint(1, 1), BLPoint(0.5, NAN) };
      BLPathView view { cmds, pts, 3 };
      EXPECT_EQ(h.run(view, tol, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_GEOMETRY));
    }
    {
      const uint8_t cmds[] = { BL_PATH_CMD_CONIC, BL_PATH_CMD_WEIGHT, BL_PATH_CMD_ON };
      const BLPoint pts[] = { BLPoint(1, 1), BLPoint(0.5, NAN), BLPoint(2, 0) };
      BLPathView view { cmds, pts, 3 };
      EXPECT_EQ(h.run(view, tol, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_GEOMETRY));
    }
    {
      const uint8_t cmds[] = { BL_PATH_CMD_MOVE, BL_PATH_CMD_CONIC, BL_PATH_CMD_WEIGHT, BL_PATH_CMD_ON };
      const BLPoint pts[] = { BLPoint(0, 0), BLPoint(INFINITY, 1), BLPoint(0.5, NAN), BLPoint(2, 0) };
      BLPathView view { cmds, pts, 4 };
      EXPECT_EQ(h.run(view, tol, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_GEOMETRY));
    }
    {
      const uint8_t cmds[] = { BL_PATH_CMD_MOVE, BL_PATH_CMD_CONIC, BL_PATH_CMD_WEIGHT, BL_PATH_CMD_ON };
      const BLPoint pts[] = { BLPoint(0, 0), BLPoint(1, 1), BLPoint(0.5, NAN), BLPoint(2, NAN) };
      BLPathView view { cmds, pts, 4 };
      EXPECT_EQ(h.run(view, tol, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_INVALID_GEOMETRY));
    }
  }

  INFO("Conics are written as the quad of their points, the weight ignored, like the CPU (Task 6.13)");
  {
    // Host records: a path of conics (any weight, also NaN as after a transform) gives the records of the same quads.
    static constexpr uint32_t kRecords = 64;
    static uint8_t conic_records[kRecords * BL_D3D12_FLATTEN_RECORD_SIZE];
    static uint8_t quad_records[kRecords * BL_D3D12_FLATTEN_RECORD_SIZE];

    const double weights[] = { 0.25, 0.70710678, 1.0, 4.0, NAN };
    for (double w : weights) {
      BLPath conic, quad;
      conic.move_to(10, 200); conic.conic_to(10, 10, 200, 10, w); conic.line_to(200, 200);
      conic.conic_to(150, 250, 60, 220, w); conic.close();
      conic.move_to(300, 300); conic.conic_to(400, 300, 400, 400, w); // Open, closed implicitly.
      quad.move_to(10, 200); quad.quad_to(10, 10, 200, 10); quad.line_to(200, 200);
      quad.quad_to(150, 250, 60, 220); quad.close();
      quad.move_to(300, 300); quad.quad_to(400, 300, 400, 400);

      if (w != w) {
        // The weight's slot after `bl_path_add_transformed_path()`.
        for (size_t i = 0; i < conic.size(); i++)
          if (conic.command_data()[i] == BL_PATH_CMD_WEIGHT)
            EXPECT_SUCCESS(conic.set_vertex_at(i, BL_PATH_CMD_PRESERVE, BLPoint(NAN, NAN)));
      }

      uint32_t conic_count = 0, quad_count = 0;
      BLD3D12FlattenBounds conic_bounds, quad_bounds;
      memset(conic_records, 0xCD, sizeof(conic_records));
      memset(quad_records, 0xCD, sizeof(quad_records));
      const BLPathView conic_view = conic.view();
      const BLPathView quad_view = quad.view();
      EXPECT_SUCCESS(bl_d3d12_flatten_build_records(&conic_view, float(tol), 0.0, conic_records, kRecords, &conic_count, &conic_bounds));
      EXPECT_SUCCESS(bl_d3d12_flatten_build_records(&quad_view, float(tol), 0.0, quad_records, kRecords, &quad_count, &quad_bounds));
      EXPECT_EQ(conic_count, quad_count);
      EXPECT_EQ(conic_count, 6u); // 3 curves, 1 line and 2 closing lines.
      EXPECT_EQ(memcmp(conic_records, quad_records, size_t(quad_count) * BL_D3D12_FLATTEN_RECORD_SIZE), 0);
      EXPECT_EQ(conic_bounds.segments, quad_bounds.segments);
      EXPECT_EQ(conic_bounds.variation, quad_bounds.variation);
    }

    // GPU: a conic is flattened into the segments of its quad.
    BLPath conic, quad;
    conic.move_to(20, 300); conic.conic_to(20, 20, 300, 20, 0.5); conic.close();
    quad.move_to(20, 300); quad.quad_to(20, 20, 300, 20); quad.close();

    FlattenResult conic_out, quad_out;
    uint32_t conic_counter = 0, conic_stored = 0;
    EXPECT_SUCCESS(h.run(conic.view(), tol, 4096, &conic_out, &conic_counter, &conic_stored));
    std::sort(g_segments, g_segments + conic_stored, [](const Segment& a, const Segment& b) { return memcmp(&a, &b, sizeof(Segment)) < 0; });
    static Segment conic_segments[4096];
    memcpy(conic_segments, g_segments, conic_stored * sizeof(Segment));

    EXPECT_SUCCESS(h.run(quad.view(), tol, 4096, &quad_out, &counter, &stored));
    std::sort(g_segments, g_segments + stored, [](const Segment& a, const Segment& b) { return memcmp(&a, &b, sizeof(Segment)) < 0; });
    EXPECT_GT(stored, 2u);
    EXPECT_EQ(conic_stored, stored);
    EXPECT_EQ(conic_out.record_count, quad_out.record_count);
    EXPECT_EQ(memcmp(conic_segments, g_segments, stored * sizeof(Segment)), 0);
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
