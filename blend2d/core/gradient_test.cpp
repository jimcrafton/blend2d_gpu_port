// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST)

#include <blend2d/core/gradient_p.h>
#include <blend2d/core/object_p.h>
#include <blend2d/core/rgba_p.h>

namespace bl {
namespace Tests {

// bl::Gradient - Tests
// ====================

UNIT(gradient_allocation_strategy, BL_TEST_GROUP_RENDERING_STYLES) {
  BLGradient g;
  size_t kNumItems = 10000000;
  size_t capacity = g.capacity();

  for (size_t i = 0; i < kNumItems; i++) {
    g.add_stop(double(i) / double(kNumItems), BLRgba32(0xFFFFFFFF));

    if (capacity != g.capacity()) {
      size_t impl_size = GradientInternal::impl_size_from_capacity(g.capacity()).value();
      INFO("Capacity increased from %zu to %zu [ImplSize=%zu]\n", capacity, g.capacity(), impl_size);

      capacity = g.capacity();
    }
  }
}

UNIT(gradient_color_stops, BL_TEST_GROUP_RENDERING_STYLES) {
  INFO("Testing gradient color stops");
  {
    BLGradient g;

    g.add_stop(0.0, BLRgba32(0x00000000u));
    EXPECT_EQ(g.size(), 1u);
    EXPECT_EQ(g.stop_at(0).rgba.value, 0x0000000000000000u);

    g.add_stop(1.0, BLRgba32(0xFF000000u));
    EXPECT_EQ(g.size(), 2u);
    EXPECT_EQ(g.stop_at(1).rgba.value, 0xFFFF000000000000u);

    g.add_stop(0.5, BLRgba32(0xFFFF0000u));
    EXPECT_EQ(g.size(), 3u);
    EXPECT_EQ(g.stop_at(1).rgba.value, 0xFFFFFFFF00000000u);

    g.add_stop(0.5, BLRgba32(0xFFFFFF00u));
    EXPECT_EQ(g.size(), 4u);
    EXPECT_EQ(g.stop_at(2).rgba.value, 0xFFFFFFFFFFFF0000u);

    g.remove_stop_by_offset(0.5, true);
    EXPECT_EQ(g.size(), 2u);
    EXPECT_EQ(g.stop_at(0).rgba.value, 0x0000000000000000u);
    EXPECT_EQ(g.stop_at(1).rgba.value, 0xFFFF000000000000u);

    g.add_stop(0.5, BLRgba32(0x80000000u));
    EXPECT_EQ(g.size(), 3u);
    EXPECT_EQ(g.stop_at(1).rgba.value, 0x8080000000000000u);

    // Check whether copy-on-write works as expected.
    BLGradient copy(g);
    EXPECT_EQ(copy.size(), 3u);

    g.add_stop(0.5, BLRgba32(0xCC000000u));
    EXPECT_EQ(copy.size(), 3u);
    EXPECT_EQ(g.size(), 4u);
    EXPECT_EQ(g.stop_at(0).rgba.value, 0x0000000000000000u);
    EXPECT_EQ(g.stop_at(1).rgba.value, 0x8080000000000000u);
    EXPECT_EQ(g.stop_at(2).rgba.value, 0xCCCC000000000000u);
    EXPECT_EQ(g.stop_at(3).rgba.value, 0xFFFF000000000000u);

    g.reset_stops();
    EXPECT_EQ(g.size(), 0u);
  }
}

UNIT(gradient_assign_stops, BL_TEST_GROUP_RENDERING_STYLES) {
  INFO("Testing assignment of stops in any order");

  // Tests all arrays of up to 5 stops that have offsets [0, 0.25, 0.5, 0.75] - sorted, unsorted, and with duplicates.
  constexpr uint32_t kMaxStops = 5;

  for (uint32_t n = 1; n <= kMaxStops; n++) {
    for (uint32_t variant = 0; variant < (1u << (n * 2u)); variant++) {
      BLGradientStop stops[kMaxStops];
      for (uint32_t i = 0; i < n; i++) {
        stops[i].reset(double((variant >> (i * 2u)) & 0x3u) * 0.25, BLRgba64(0xFFFF000000000000u | (i + 1u)));
      }

      // Only the first and the last stop are kept if there are more stops that have the same offset.
      BLGradientStop expected[kMaxStops];
      size_t expected_size = 0;

      for (uint32_t k = 0; k < 4; k++) {
        size_t count = 0;
        for (uint32_t i = 0; i < n; i++) {
          if (stops[i].offset != double(k) * 0.25) {
            continue;
          }

          expected_size -= size_t(count == 2u);
          count -= size_t(count == 2u);
          expected[expected_size++] = stops[i];
          count++;
        }
      }

      BLGradient created(BLLinearGradientValues(0.0, 0.0, 1.0, 1.0), BL_EXTEND_MODE_PAD, stops, n);
      BLGradient assigned;
      BLGradient added;

      EXPECT_SUCCESS(assigned.assign_stops(stops, n));
      for (uint32_t i = 0; i < n; i++) {
        EXPECT_SUCCESS(added.add_stop(stops[i].offset, stops[i].rgba));
      }

      for (const BLGradient* g : { &created, &assigned, &added }) {
        EXPECT_EQ(g->size(), expected_size);
        for (size_t i = 0; i < expected_size; i++) {
          EXPECT_TRUE(g->stop_at(i) == expected[i]);
        }
      }
    }
  }
}

UNIT(gradient_remove_stops, BL_TEST_GROUP_RENDERING_STYLES) {
  INFO("Testing removal of stops of gradients that are shared and not shared");

  constexpr size_t kNumStops = 5;

  for (size_t start = 0; start <= kNumStops; start++) {
    for (size_t end = start; end <= kNumStops; end++) {
      for (uint32_t shared = 0; shared < 2; shared++) {
        BLGradient original;
        for (size_t i = 0; i < kNumStops; i++) {
          EXPECT_SUCCESS(original.add_stop(double(i) * 0.25, BLRgba64(0xFFFF000000000000u | i)));
        }

        BLGradient g(original);
        if (!shared) {
          original.reset();
        }

        EXPECT_SUCCESS(g.remove_stops(BLRange{start, end}));
        EXPECT_EQ(g.size(), kNumStops - (end - start));

        for (size_t i = 0; i < g.size(); i++) {
          EXPECT_EQ(g.stop_at(i).rgba.value & 0xFFFFu, i < start ? i : i + (end - start));
        }

        // The gradient must stay usable after its stops were removed.
        EXPECT_SUCCESS(g.add_stop(0.125, BLRgba64(0xFFFF000000000000u)));
        EXPECT_EQ(g.size(), kNumStops - (end - start) + 1u);

        if (shared) {
          EXPECT_EQ(original.size(), kNumStops);
          for (size_t i = 0; i < kNumStops; i++) {
            EXPECT_EQ(original.stop_at(i).rgba.value & 0xFFFFu, i);
          }
        }
      }
    }
  }

  INFO("Testing removal of stops of a shared gradient by offset");
  {
    BLGradient original;
    EXPECT_SUCCESS(original.add_stop(0.0, BLRgba32(0xFF000000u)));
    EXPECT_SUCCESS(original.add_stop(0.5, BLRgba32(0xFF000001u)));
    EXPECT_SUCCESS(original.add_stop(0.5, BLRgba32(0xFF000002u)));
    EXPECT_SUCCESS(original.add_stop(1.0, BLRgba32(0xFF000003u)));

    BLGradient a(original);
    EXPECT_SUCCESS(a.remove_stop_by_offset(0.5, false));
    EXPECT_EQ(a.size(), 3u);

    BLGradient b(original);
    EXPECT_SUCCESS(b.remove_stop_by_offset(0.5, true));
    EXPECT_EQ(b.size(), 2u);

    BLGradient c(original);
    EXPECT_SUCCESS(c.remove_stops_by_offset(0.25, 1.0));
    EXPECT_EQ(c.size(), 1u);

    EXPECT_EQ(original.size(), 4u);
  }
}

UNIT(gradient_values, BL_TEST_GROUP_RENDERING_STYLES) {
  INFO("Testing linear gradient values");
  {
    BLGradient g(BLLinearGradientValues(0.0, 0.5, 1.0, 1.5));

    EXPECT_EQ(g.type(), BL_GRADIENT_TYPE_LINEAR);
    EXPECT_EQ(g.x0(), 0.0);
    EXPECT_EQ(g.y0(), 0.5);
    EXPECT_EQ(g.x1(), 1.0);
    EXPECT_EQ(g.y1(), 1.5);

    g.set_x0(0.15);
    g.set_y0(0.85);
    g.set_x1(0.75);
    g.set_y1(0.25);

    EXPECT_EQ(g.x0(), 0.15);
    EXPECT_EQ(g.y0(), 0.85);
    EXPECT_EQ(g.x1(), 0.75);
    EXPECT_EQ(g.y1(), 0.25);
  }

  INFO("Testing radial gradient values");
  {
    BLGradient g(BLRadialGradientValues(1.0, 1.5, 0.0, 0.5, 500.0));

    EXPECT_EQ(g.type(), BL_GRADIENT_TYPE_RADIAL);
    EXPECT_EQ(g.x0(), 1.0);
    EXPECT_EQ(g.y0(), 1.5);
    EXPECT_EQ(g.x1(), 0.0);
    EXPECT_EQ(g.y1(), 0.5);
    EXPECT_EQ(g.r0(), 500.0);

    g.set_r0(150.0);
    EXPECT_EQ(g.r0(), 150.0);
  }

  INFO("Testing conic gradient values");
  {
    BLGradient g(BLConicGradientValues(1.0, 1.5, 0.1));

    EXPECT_EQ(g.type(), BL_GRADIENT_TYPE_CONIC);
    EXPECT_EQ(g.x0(), 1.0);
    EXPECT_EQ(g.y0(), 1.5);
    EXPECT_EQ(g.angle(), 0.1);
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST
