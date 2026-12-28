// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST)

#include <blend2d/core/gradient_p.h>
#include <blend2d/core/object_p.h>
#include <blend2d/core/random_p.h>
#include <blend2d/core/rgba_p.h>
#include <blend2d/core/var.h>

#include <cmath>
#include <limits>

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

// Simple model of gradient stops, which is used to verify gradients that have both 16-bit and floating point colors.
struct GradientStopsModel {
  static constexpr size_t kMaxStops = 32;

  struct Stop {
    double offset;
    BLRgba64 rgba64;
    BLRgba rgba;
  };

  size_t size = 0;
  Stop stops[kMaxStops];

  static Stop make_stop(double offset, const BLRgba64& c) noexcept {
    return Stop{offset, c, BLRgba(float(c.r()) / 65535.0f, float(c.g()) / 65535.0f, float(c.b()) / 65535.0f, float(c.a()) / 65535.0f)};
  }

  static Stop make_stop(double offset, const BLRgba& c) noexcept {
    // Adding a positive zero changes a negative zero to a positive one.
    BLRgba normalized(c.r + 0.0f, c.g + 0.0f, c.b + 0.0f, c.a > 1.0f ? 1.0f : c.a > 0.0f ? c.a : 0.0f);
    return Stop{offset, normalized.to_rgba64(), normalized};
  }

  bool needs_float_colors() const noexcept {
    for (size_t i = 0; i < size; i++) {
      if (make_stop(0.0, stops[i].rgba64).rgba != stops[i].rgba) {
        return true;
      }
    }
    return false;
  }

  void remove(size_t start, size_t end) noexcept {
    for (size_t i = end; i < size; i++) {
      stops[start + i - end] = stops[i];
    }
    size -= end - start;
  }

  void add(const Stop& stop) noexcept {
    size_t i = 0;
    while (i < size && stops[i].offset <= stop.offset) {
      i++;
    }

    if (i >= 2 && stops[i - 2].offset == stop.offset) {
      stops[i - 1] = stop;
      return;
    }

    for (size_t j = size; j > i; j--) {
      stops[j] = stops[j - 1];
    }
    stops[i] = stop;
    size++;
  }

  void replace(size_t index, const Stop& stop) noexcept {
    if (stops[index].offset == stop.offset) {
      stops[index] = stop;
    }
    else {
      remove(index, index + 1);
      add(stop);
    }
  }

  void verify(const BLGradient& g) const noexcept {
    EXPECT_EQ(g.size(), size);
    EXPECT_GE(g.capacity(), size);
    EXPECT_EQ(GradientInternal::get_stop_colors(GradientInternal::get_impl(&g)) != nullptr, needs_float_colors());

    // The same values and the same stops added one by one must create the same gradient.
    BLGradient rebuilt;
    for (size_t i = 0; i <= BL_GRADIENT_VALUE_MAX_VALUE; i++) {
      EXPECT_SUCCESS(rebuilt.set_value(i, g.value(i)));
    }

    for (size_t i = 0; i < size; i++) {
      BLRgba rgba = g.stop_rgba_at(i);
      EXPECT_EQ(g.stop_at(i).offset, stops[i].offset);
      EXPECT_EQ(g.stop_at(i).rgba.value, stops[i].rgba64.value);
      EXPECT_EQ(memcmp(&rgba, &stops[i].rgba, sizeof(BLRgba)), 0);
      EXPECT_SUCCESS(rebuilt.add_stop(stops[i].offset, stops[i].rgba));
    }

    EXPECT_TRUE(g == rebuilt);
  }
};

UNIT(gradient_float_stops, BL_TEST_GROUP_RENDERING_STYLES) {
  const float inf = std::numeric_limits<float>::infinity();
  const float nan = std::numeric_limits<float>::quiet_NaN();
  const BLRgba hdr(4.0f, 0.5f, -0.2f, 1.0f);

  INFO("Testing floating point colors of gradient stops");
  {
    BLGradient g;
    EXPECT_SUCCESS(g.add_stop(1.0, BLRgba64(0x0123456789ABCDEFu)));
    EXPECT_SUCCESS(g.add_stop(0.0, hdr));
    EXPECT_SUCCESS(g.add_stop(0.5, BLRgba(-0.0f, 1e30f, -1e30f, 5.0f)));

    EXPECT_TRUE(g.stop_rgba_at(0) == hdr);
    EXPECT_TRUE(g.stop_rgba_at(1) == BLRgba(0.0f, 1e30f, -1e30f, 1.0f));
    EXPECT_FALSE(std::signbit(g.stop_rgba_at(1).r));
    EXPECT_EQ(g.stop_rgba_at(2).a, float(0x0123) / 65535.0f);
    EXPECT_EQ(g.stop_rgba_at(2).r, float(0x4567) / 65535.0f);

    EXPECT_EQ(g.stop_at(0).rgba.value, BLRgba64(0xFFFFu, 0x8000u, 0u, 0xFFFFu).value);
    EXPECT_EQ(g.stop_at(1).rgba.value, BLRgba64(0u, 0xFFFFu, 0u, 0xFFFFu).value);
    EXPECT_EQ(g.stop_at(2).rgba.value, 0x0123456789ABCDEFu);

    BLRgba out = hdr;
    EXPECT_EQ(bl_gradient_get_stop_rgba(&g, 3, &out), BL_ERROR_INVALID_VALUE);
    EXPECT_TRUE(out == BLRgba(0.0f, 0.0f, 0.0f, 0.0f));
  }

  INFO("Testing that invalid stops don't change the gradient");
  for (uint32_t shared = 0; shared < 2; shared++) {
    for (uint32_t has_float_stop = 0; has_float_stop < 2; has_float_stop++) {
      BLGradient g;
      EXPECT_SUCCESS(g.add_stop(0.0, BLRgba32(0xFF102030u)));
      EXPECT_SUCCESS(g.add_stop(1.0, has_float_stop ? hdr : BLRgba(1.0f, 1.0f, 1.0f, 1.0f)));

      BLGradient copy;
      if (shared) {
        copy = g;
      }

      const BLGradientStop* stops = g.stops();
      for (float bad : { inf, -inf, nan }) {
        for (uint32_t component = 0; component < 4; component++) {
          float c[4] = { 0.5f, 0.5f, 0.5f, 0.5f };
          c[component] = bad;
          EXPECT_EQ(g.add_stop(0.5, BLRgba(c[0], c[1], c[2], c[3])), BL_ERROR_INVALID_VALUE);
          EXPECT_EQ(g.replace_stop(0, 0.0, BLRgba(c[0], c[1], c[2], c[3])), BL_ERROR_INVALID_VALUE);
          EXPECT_EQ(g.replace_stop(0, 0.5, BLRgba(c[0], c[1], c[2], c[3])), BL_ERROR_INVALID_VALUE);
        }
      }
      for (double bad : { -0.1, 1.1, double(inf), double(nan) }) {
        EXPECT_EQ(g.add_stop(bad, hdr), BL_ERROR_INVALID_VALUE);
        EXPECT_EQ(g.replace_stop(0, bad, hdr), BL_ERROR_INVALID_VALUE);
      }
      EXPECT_EQ(g.replace_stop(2, 0.5, hdr), BL_ERROR_INVALID_VALUE);

      EXPECT_EQ(g.stops(), stops);
      EXPECT_EQ(g.size(), 2u);
      EXPECT_EQ(g.stop_at(0).rgba.value, 0xFFFF101020203030u);
      EXPECT_TRUE(g.stop_rgba_at(1) == (has_float_stop ? hdr : BLRgba(1.0f, 1.0f, 1.0f, 1.0f)));
    }
  }

  INFO("Testing equality of gradients having floating point colors");
  {
    BLGradient a, b;
    EXPECT_SUCCESS(a.add_stop(0.0, BLRgba(1.0f, 0.0f, -0.0f, 1.0f)));
    EXPECT_SUCCESS(b.add_stop(0.0, BLRgba32(0xFFFF0000u)));
    EXPECT_TRUE(a == b);

    // These colors only differ if they are not clamped.
    EXPECT_SUCCESS(a.add_stop(1.0, BLRgba(2.0f, 0.0f, 0.0f, 1.0f)));
    EXPECT_SUCCESS(b.add_stop(1.0, BLRgba(3.0f, 0.0f, 0.0f, 1.0f)));
    EXPECT_EQ(a.stop_at(1).rgba.value, b.stop_at(1).rgba.value);
    EXPECT_FALSE(a == b);

    EXPECT_SUCCESS(b.replace_stop(1, 1.0, BLRgba32(0xFFFF0000u)));
    EXPECT_FALSE(a == b);
    EXPECT_FALSE(b == a);

    EXPECT_SUCCESS(b.replace_stop(1, 1.0, BLRgba(2.0f, 0.0f, 0.0f, 1.0f)));
    EXPECT_TRUE(a == b);
  }

  INFO("Testing that reserved capacity is preserved when the first floating point color is added");
  {
    BLGradient g;
    EXPECT_SUCCESS(g.reserve(100));
    EXPECT_SUCCESS(g.add_stop(0.0, BLRgba32(0xFF000000u)));
    EXPECT_SUCCESS(g.add_stop(1.0, hdr));
    EXPECT_GE(g.capacity(), 100u);
  }

  INFO("Testing random modifications of gradients having both 16-bit and floating point colors");
  BLRandom rnd(0x1234);

  for (uint32_t test = 0; test < 2000; test++) {
    BLGradient g;
    GradientStopsModel model;

    // Most tests use only a few floating point colors, so the gradient often starts and stops using them.
    uint32_t float_ratio = test % 5u;

    auto rand_offset = [&]() { return double(rnd.next_uint32() % 9u) * 0.125; };
    auto rand_rgba64 = [&]() { return BLRgba64(rnd.next_uint64()); };
    auto rand_rgba = [&]() {
      switch (rnd.next_uint32() % 6u) {
        case 0: return BLRgba(1.0f, 0.0f, 0.0f, 1.0f);
        case 1: return GradientStopsModel::make_stop(0.0, rand_rgba64()).rgba;
        case 2: return BLRgba(-0.0f, 1.0f, -0.0f, -3.0f);
        case 3: return BLRgba(0.0f, 1.0f, 0.0f, 0.9999999f);
        case 4: return BLRgba(1.0f, 1.0f, 0.0f, 7.0f);
        default: return BLRgba(float(rnd.next_double() * 20.0 - 5.0), float(rnd.next_double()), 1e-20f, float(rnd.next_double()));
      }
    };

    for (uint32_t step = 0; step < 40; step++) {
      BLGradient copy;
      GradientStopsModel copy_model;

      if (rnd.next_uint32() & 1u) {
        copy = g;
        copy_model = model;
      }

      size_t size = model.size;
      size_t start = rnd.next_uint32() % (size + 1u);
      size_t end = start + rnd.next_uint32() % (size - start + 1u);
      double offset = rand_offset();
      bool use_float = rnd.next_uint32() % 5u < float_ratio;
      BLRgba rgba = rand_rgba();
      BLRgba64 rgba64 = rand_rgba64();
      GradientStopsModel::Stop stop = use_float ? GradientStopsModel::make_stop(offset, rgba) : GradientStopsModel::make_stop(offset, rgba64);

      switch (rnd.next_uint32() % 16u) {
        case 0: case 1: case 2: case 3: case 4: case 5: {
          EXPECT_SUCCESS(use_float ? g.add_stop(offset, rgba) : g.add_stop(offset, rgba64));
          model.add(stop);
          break;
        }

        case 6: case 7: case 8: {
          size_t index = start;
          if (index < size) {
            if (rnd.next_uint32() & 1u) {
              stop.offset = model.stops[index].offset;
            }
            EXPECT_SUCCESS(use_float ? g.replace_stop(index, stop.offset, rgba) : g.replace_stop(index, stop.offset, rgba64));
            model.replace(index, stop);
          }
          break;
        }

        case 9: {
          EXPECT_SUCCESS(g.remove_stops(BLRange{start, end}));
          model.remove(start, end);
          break;
        }

        case 10: {
          if (start < size) {
            EXPECT_SUCCESS(g.remove_stop(start));
            model.remove(start, start + 1);
          }
          break;
        }

        case 11: {
          bool all = (rnd.next_uint32() & 1u) != 0;
          size_t a = 0;
          while (a < size && model.stops[a].offset < offset) {
            a++;
          }
          size_t b = a;
          while (b < size && model.stops[b].offset == offset && (all || b == a)) {
            b++;
          }
          EXPECT_SUCCESS(g.remove_stop_by_offset(offset, all));
          model.remove(a, b);
          break;
        }

        case 12: {
          size_t a = 0;
          while (a < size && model.stops[a].offset < offset) {
            a++;
          }
          size_t b = a;
          while (b < size && model.stops[b].offset <= offset + 0.25) {
            b++;
          }
          EXPECT_SUCCESS(g.remove_stops_by_offset(offset, offset + 0.25));
          model.remove(a, b);
          break;
        }

        case 13: {
          EXPECT_SUCCESS(rnd.next_uint32() & 1u ? g.shrink() : g.reserve(rnd.next_uint32() % (size + 10u)));
          break;
        }

        case 14: {
          EXPECT_SUCCESS(rnd.next_uint32() & 1u ? g.set_value(0, offset) : g.set_values(BLLinearGradientValues(1.0, 2.0, 3.0, 4.0)));
          break;
        }

        default: {
          // These functions replace all stops, so they also remove all floating point colors.
          uint32_t kind = rnd.next_uint32() % 4u;
          if (kind == 0) {
            EXPECT_SUCCESS(g.reset_stops());
            model.size = 0;
          }
          else {
            BLGradientStop stops[4];
            size_t n = kind == 1 ? size_t(0) : size_t(rnd.next_uint32() % 4u);

            model.size = 0;
            for (size_t i = 0; i < n; i++) {
              stops[i].reset(rand_offset(), rand_rgba64());
              model.add(GradientStopsModel::make_stop(stops[i].offset, stops[i].rgba));
            }

            if (kind == 3) {
              EXPECT_SUCCESS(g.assign_stops(stops, n));
            }
            else {
              EXPECT_SUCCESS(g.create(BLLinearGradientValues(0.0, 0.0, 1.0, 1.0), BL_EXTEND_MODE_PAD, stops, n));
            }
          }
          break;
        }
      }

      model.verify(g);
      copy_model.verify(copy);
    }
  }
}

UNIT(gradient_reserve, BL_TEST_GROUP_RENDERING_STYLES) {
  INFO("Testing reserve of gradients that are shared and not shared");

  for (size_t size = 0; size <= 40; size++) {
    for (size_t n = 0; n <= size + 5u; n++) {
      for (uint32_t variant = 0; variant < 4; variant++) {
        bool shared = (variant & 1u) != 0;
        bool float_colors = (variant & 2u) != 0;

        // Every stop has a different color, so it's verified that all of them are preserved.
        BLGradient original;
        for (size_t i = 0; i < size; i++) {
          double offset = double(i) / 64.0;
          if (float_colors) {
            EXPECT_SUCCESS(original.add_stop(offset, BLRgba(float(i) + 2.0f, 0.0f, 0.0f, 1.0f)));
          }
          else {
            EXPECT_SUCCESS(original.add_stop(offset, BLRgba64(0xFFFF000000000000u | i)));
          }
        }

        BLGradient g(original);
        if (!shared) {
          original.reset();
        }

        EXPECT_SUCCESS(g.reserve(n));
        EXPECT_GE(g.capacity(), bl_max(size, n));

        for (const BLGradient* x : { &g, &original }) {
          if (x == &original && !shared) {
            continue;
          }

          EXPECT_EQ(x->size(), size);
          for (size_t i = 0; i < size; i++) {
            EXPECT_EQ(x->stop_at(i).offset, double(i) / 64.0);
            if (float_colors) {
              EXPECT_EQ(x->stop_rgba_at(i).r, float(i) + 2.0f);
            }
            else {
              EXPECT_EQ(x->stop_at(i).rgba.value, 0xFFFF000000000000u | i);
            }
          }
        }
      }
    }
  }
}

UNIT(gradient_replace_stop_failure, BL_TEST_GROUP_RENDERING_STYLES) {
  INFO("Testing whether a failed replace_stop() keeps the gradient unchanged");

  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();

  struct Input {
    size_t index;
    double offset;
  };

  const Input inputs[] = {
    { 0, -1.0 }, { 1, -1e-10 }, { 2, 1.0 + 1e-10 }, { 0, 2.0 }, { 1, nan }, { 2, inf }, { 0, -inf }, { 3, 0.5 }, { SIZE_MAX, 0.5 }
  };

  for (const Input& input : inputs) {
    for (uint32_t color_type = 0; color_type < 4; color_type++) {
      for (uint32_t shared = 0; shared < 2; shared++) {
        BLGradient g(BLLinearGradientValues(1.0, 2.0, 3.0, 4.0));
        EXPECT_SUCCESS(g.add_stop(0.0, BLRgba32(0xFFFF0000u)));
        EXPECT_SUCCESS(g.add_stop(0.5, BLRgba32(0xFF00FF00u)));
        EXPECT_SUCCESS(g.add_stop(1.0, BLRgba32(0xFF0000FFu)));

        BLGradient expected(g);
        if (!shared) {
          EXPECT_SUCCESS(expected.reset());
          EXPECT_SUCCESS(expected.create(BLLinearGradientValues(1.0, 2.0, 3.0, 4.0), g.extend_mode(), g.stops(), g.size()));
        }

        BLResult result = BL_SUCCESS;
        switch (color_type) {
          case 0: result = g.replace_stop(input.index, input.offset, BLRgba32(0xFFFFFFFFu)); break;
          case 1: result = g.replace_stop(input.index, input.offset, BLRgba64(0xFFFFFFFFFFFFFFFFu)); break;
          case 2: result = g.replace_stop(input.index, input.offset, BLRgba(1.0f, 1.0f, 1.0f, 1.0f)); break;
          case 3: result = g.replace_stop(input.index, input.offset, BLRgba(4.0f, 1.0f, 1.0f, 1.0f)); break;
        }

        EXPECT_EQ(result, BL_ERROR_INVALID_VALUE);
        EXPECT_EQ(g.size(), 3u);
        EXPECT_TRUE(g == expected)
          .message("Gradient changed (index=%zu offset=%g color_type=%u shared=%u)", input.index, input.offset, color_type, shared);
      }
    }
  }
}

UNIT(gradient_equality, BL_TEST_GROUP_RENDERING_STYLES) {
  auto expect_equality = [](const BLGradient& a, const BLGradient& b, bool expected) {
    EXPECT_EQ(a == b, expected);
    EXPECT_EQ(b == a, expected);
    EXPECT_EQ(a != b, !expected);
    EXPECT_EQ(BLVar(a) == BLVar(b), expected);
  };

  static constexpr uint32_t value_counts[] = { 4, 6, 4 };
  static constexpr BLGradientType types[] = { BL_GRADIENT_TYPE_LINEAR, BL_GRADIENT_TYPE_RADIAL, BL_GRADIENT_TYPE_CONIC };

  // Builds a new gradient each time, so the compared gradients never share data.
  auto make_gradient = [](BLGradientType type) {
    static constexpr double values[] = { 1.0, 2.0, 3.0, 4.0, 5.0, 6.0 };

    BLGradient g;
    EXPECT_SUCCESS(g.set_type(type));
    EXPECT_SUCCESS(g.set_values(0, values, 6));
    EXPECT_SUCCESS(g.add_stop(0.0, BLRgba32(0xFFFF0000u)));
    EXPECT_SUCCESS(g.add_stop(1.0, BLRgba32(0xFF0000FFu)));
    return g;
  };

  INFO("Testing equality of gradients having different values");
  for (size_t type_index = 0; type_index < 3; type_index++) {
    BLGradientType type = types[type_index];
    expect_equality(make_gradient(type), make_gradient(type), true);

    for (uint32_t i = 0; i < 6; i++) {
      BLGradient g = make_gradient(type);
      EXPECT_SUCCESS(g.set_value(i, 100.0));

      // Values that are not used by the gradient type must be ignored.
      expect_equality(make_gradient(type), g, i >= value_counts[type_index]);
    }

    // A deep copy doesn't preserve values, which are not used by the gradient type.
    BLGradient original = make_gradient(type);
    BLGradient copy(original);
    EXPECT_SUCCESS(copy.set_value(0, 100.0));
    expect_equality(original, copy, false);
    EXPECT_SUCCESS(copy.set_value(0, 1.0));
    expect_equality(original, copy, true);
  }

  INFO("Testing equality of gradients having different properties");
  {
    BLGradient reference = make_gradient(BL_GRADIENT_TYPE_LINEAR);

    expect_equality(reference, make_gradient(BL_GRADIENT_TYPE_CONIC), false);

    BLGradient g = make_gradient(BL_GRADIENT_TYPE_LINEAR);
    EXPECT_SUCCESS(g.set_extend_mode(BL_EXTEND_MODE_REPEAT));
    expect_equality(reference, g, false);

    g = make_gradient(BL_GRADIENT_TYPE_LINEAR);
    EXPECT_SUCCESS(g.translate(1.0, 0.0));
    expect_equality(reference, g, false);

    // Both have the same transform type, only the matrix differs.
    BLGradient other = make_gradient(BL_GRADIENT_TYPE_LINEAR);
    EXPECT_SUCCESS(other.translate(2.0, 0.0));
    expect_equality(g, other, false);

    g = make_gradient(BL_GRADIENT_TYPE_LINEAR);
    EXPECT_SUCCESS(g.replace_stop(1, 1.0, BLRgba32(0xFF0000FEu)));
    expect_equality(reference, g, false);

    g = make_gradient(BL_GRADIENT_TYPE_LINEAR);
    EXPECT_SUCCESS(g.remove_stop(1));
    expect_equality(reference, g, false);
  }

  INFO("Testing equality of default constructed and empty gradients");
  {
    BLGradient default_constructed;
    BLGradient reserved;
    BLGradient emptied;

    EXPECT_SUCCESS(reserved.reserve(10));
    EXPECT_SUCCESS(emptied.add_stop(0.5, BLRgba32(0xFFFFFFFFu)));
    expect_equality(default_constructed, emptied, false);
    EXPECT_SUCCESS(emptied.reset_stops());

    expect_equality(default_constructed, BLGradient(), true);
    expect_equality(default_constructed, reserved, true);
    expect_equality(default_constructed, emptied, true);
    expect_equality(reserved, emptied, true);

    EXPECT_SUCCESS(emptied.set_value(0, 1.0));
    expect_equality(default_constructed, emptied, false);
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
