// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12flatten_p.h>

#include <algorithm>
#include <math.h>
#include <string.h>

namespace bl {
namespace Tests {

using Microsoft::WRL::ComPtr;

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

struct FlattenHarness {
  BLD3D12Device device;
  BLD3D12TransientMemory mem;
  BLD3D12FlattenPipeline pipeline;
  ComPtr<ID3D12Resource> readback;
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;

  // Layout of the read-back buffer: counter at 0, segments at 256.
  static constexpr uint64_t kSegmentsOffset = 256;

  bool init() noexcept {
    // The device is created by the caller.
    if (bl_d3d12_transient_init(&mem, &device, 16u * 1024u * 1024u, 16u * 1024u * 1024u) != BL_SUCCESS)
      return false;
    if (bl_d3d12_flatten_pipeline_init(&pipeline, &device) != BL_SUCCESS)
      return false;

    D3D12_HEAP_PROPERTIES heap {};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = kSegmentsOffset + uint64_t(kMaxCapacity) * sizeof(Segment);
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(device.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))))
      return false;
    if (FAILED(device.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
      return false;
    if (FAILED(device.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))))
      return false;
    return SUCCEEDED(list->Close());
  }

  static D3D12_RESOURCE_BARRIER transition(ID3D12Resource* r, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept {
    D3D12_RESOURCE_BARRIER b {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = r;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    return b;
  }

  // Flattens `view`, waits for the GPU and reads back `g_segments`. `stored` receives min(counter, capacity).
  BLResult run(const BLPathView& view, float tolerance, uint32_t capacity, BLD3D12FlattenOutput* out, uint32_t* counter, uint32_t* stored) noexcept {
    *counter = 0;
    *stored = 0;

    if (FAILED(allocator->Reset()) || FAILED(list->Reset(allocator.Get(), nullptr)))
      return bl_make_error(BL_ERROR_INVALID_STATE);

    BLResult result = bl_d3d12_flatten_path(&pipeline, &mem, list.Get(), &view, tolerance, capacity, out);
    const bool recorded = result == BL_SUCCESS && out->record_count != 0;

    if (recorded) {
      ID3D12Resource* scratch = mem.scratch.resource.Get();
      D3D12_RESOURCE_BARRIER to_copy = transition(scratch, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
      list->ResourceBarrier(1, &to_copy);
      list->CopyBufferRegion(readback.Get(), 0, scratch, out->counter.offset, sizeof(uint32_t));
      list->CopyBufferRegion(readback.Get(), kSegmentsOffset, scratch, out->segments.offset, uint64_t(capacity) * sizeof(Segment));
      D3D12_RESOURCE_BARRIER to_uav = transition(scratch, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
      list->ResourceBarrier(1, &to_uav);
    }

    if (FAILED(list->Close()))
      return bl_make_error(BL_ERROR_INVALID_STATE);
    if (!recorded && result != BL_SUCCESS)
      return result;

    ID3D12CommandList* lists[] = { list.Get() };
    device.command_queue->ExecuteCommandLists(1, lists);
    BL_PROPAGATE(bl_d3d12_transient_end_frame(&mem, nullptr));
    BL_PROPAGATE(bl_d3d12_device_wait_idle(&device));

    if (!recorded)
      return BL_SUCCESS;

    void* mapped = nullptr;
    D3D12_RANGE range { 0, size_t(kSegmentsOffset + uint64_t(capacity) * sizeof(Segment)) };
    if (FAILED(readback->Map(0, &range, &mapped)))
      return bl_make_error(BL_ERROR_OUT_OF_MEMORY);

    memcpy(counter, mapped, sizeof(uint32_t));
    *stored = *counter < capacity ? *counter : capacity;
    memcpy(g_segments, static_cast<const uint8_t*>(mapped) + kSegmentsOffset, size_t(*stored) * sizeof(Segment));

    D3D12_RANGE no_write { 0, 0 };
    readback->Unmap(0, &no_write);
    return BL_SUCCESS;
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
  BLResult dr = bl_d3d12_device_create(&h.device);
  if (dr != BL_SUCCESS) {
    INFO("Skipped, no usable D3D12 hardware adapter (error 0x%08X)", unsigned(dr));
    return;
  }
  EXPECT_TRUE(h.init());

  const float tol = float(kTolerance);
  BLD3D12FlattenOutput out;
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

  INFO("Overflow keeps counting but never stores past the capacity");
  {
    BLPath path;
    build_random_path(path, 100, 4242);
    uint32_t ref_count = build_reference(path.view());

    EXPECT_SUCCESS(h.run(path.view(), tol, kMaxCapacity, &out, &counter, &stored));
    uint32_t full = counter;
    EXPECT_GT(full, 64u);

    EXPECT_SUCCESS(h.run(path.view(), tol, 64, &out, &counter, &stored));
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
    {
      const uint8_t cmds[] = { BL_PATH_CMD_MOVE, BL_PATH_CMD_CONIC, BL_PATH_CMD_ON, BL_PATH_CMD_WEIGHT };
      const BLPoint pts[] = { BLPoint(0, 0), BLPoint(1, 1), BLPoint(2, 0), BLPoint(0.5, NAN) };
      BLPathView view { cmds, pts, 4 };
      EXPECT_EQ(h.run(view, tol, 16, &out, &counter, &stored), bl_make_error(BL_ERROR_NOT_IMPLEMENTED));
    }
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
