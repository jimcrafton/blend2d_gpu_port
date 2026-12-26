// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST)

#include <blend2d/core/matrix.h>
#include <blend2d/core/object_p.h>
#include <blend2d/core/path_p.h>

// bl::Path - Tests
// ================

namespace bl {
namespace Tests {

UNIT(path_allocation_strategy, BL_TEST_GROUP_GEOMETRY_CONTAINERS) {
  BLPath p;
  size_t kNumItems = 1000000;
  size_t capacity = p.capacity();

  for (size_t i = 0; i < kNumItems; i++) {
    if (i == 0)
      p.move_to(0, 0);
    else
      p.move_to(double(i), double(i));

    if (capacity != p.capacity()) {
      size_t impl_size = PathInternal::impl_size_from_capacity(p.capacity()).value();
      INFO("Capacity increased from %zu to %zu [ImplSize=%zu]\n", capacity, p.capacity(), impl_size);

      capacity = p.capacity();
    }
  }
}

// Adds an array of `count` items in the given direction to a path that is not empty, and compares it with a path that was
// built from the same items by simple calls. Items around the array are poisoned, so using them changes the output.
template<typename Item, typename MakeItem, typename AddItems>
static void test_path_add_array(const char* name, BLGeometryType type, const MakeItem& make_item, const AddItems& add_items) noexcept {
  constexpr size_t kMaxCount = 9;
  constexpr size_t kPadding = kMaxCount * 5;

  INFO("Testing path.add_geometry() with %s", name);

  const BLMatrix2D transform = BLMatrix2D::make_scaling(2.0, -3.0);

  for (size_t count = 1; count <= kMaxCount; count++) {
    Item items[kPadding + kMaxCount + kPadding];
    for (size_t i = 0; i < BL_ARRAY_SIZE(items); i++)
      items[i] = make_item(1000 + int(i));
    for (size_t i = 0; i < count; i++)
      items[kPadding + i] = make_item(int(i));

    const Item* data = items + kPadding;
    BLArrayView<Item> view { data, count };

    for (BLGeometryDirection dir : { BL_GEOMETRY_DIRECTION_CW, BL_GEOMETRY_DIRECTION_CCW }) {
      BLPath expected;
      expected.move_to(-1.0, -2.0);
      add_items(expected, data, count, dir);

      BLPath path;
      path.move_to(-1.0, -2.0);
      EXPECT_SUCCESS(path.add_geometry(type, &view, nullptr, dir));
      EXPECT_TRUE(path.equals(expected));

      // The transformation must only be applied to the added geometry.
      BLPath transformed;
      transformed.move_to(-1.0, -2.0);
      EXPECT_SUCCESS(transformed.add_geometry(type, &view, &transform, dir));
      EXPECT_SUCCESS(expected.transform(BLRange(1, expected.size()), transform));
      EXPECT_TRUE(transformed.equals(expected));
    }
  }
}

UNIT(path_add_geometry_array, BL_TEST_GROUP_GEOMETRY_CONTAINERS) {
  auto add_points = [](BLPath& dst, const auto* data, size_t count, BLGeometryDirection dir) noexcept {
    for (size_t i = 0; i < count; i++) {
      const auto& pt = data[dir == BL_GEOMETRY_DIRECTION_CW ? i : count - 1 - i];
      if (i == 0)
        dst.move_to(pt.x, pt.y);
      else
        dst.line_to(pt.x, pt.y);
    }
  };

  auto add_closed_points = [&](BLPath& dst, const auto* data, size_t count, BLGeometryDirection dir) noexcept {
    add_points(dst, data, count, dir);
    dst.close();
  };

  // Boxes and rectangles are added in reverse order if the direction is CCW, invalid ones are skipped.
  auto add_boxes = [](BLPath& dst, const auto* data, size_t count, BLGeometryDirection dir) noexcept {
    for (size_t i = 0; i < count; i++) {
      size_t index = dir == BL_GEOMETRY_DIRECTION_CW ? i : count - 1 - i;
      if (index != 3)
        dst.add_box(data[index], dir);
    }
  };

  auto add_rects = [](BLPath& dst, const auto* data, size_t count, BLGeometryDirection dir) noexcept {
    for (size_t i = 0; i < count; i++) {
      size_t index = dir == BL_GEOMETRY_DIRECTION_CW ? i : count - 1 - i;
      if (index != 3)
        dst.add_rect(data[index], dir);
    }
  };

  auto point_i = [](int i) noexcept { return BLPointI(i * 3 + 1, i * i); };
  auto point_d = [](int i) noexcept { return BLPoint(i * 3 + 0.5, i * i + 0.25); };

  // The item at index 3 is not valid.
  auto box_i = [](int i) noexcept { return i == 3 ? BLBoxI(5, 5, 5, 5) : BLBoxI(i, i * 2, i + 7, i * 2 + 5); };
  auto box_d = [](int i) noexcept { return i == 3 ? BLBox(5, 5, 5, 5) : BLBox(i + 0.5, i * 2, i + 7, i * 2 + 5); };
  auto rect_i = [](int i) noexcept { return i == 3 ? BLRectI(5, 5, 0, 0) : BLRectI(i, i * 2, 7, 5); };
  auto rect_d = [](int i) noexcept { return i == 3 ? BLRect(5, 5, 0, 0) : BLRect(i + 0.5, i * 2, 7, 5); };

  test_path_add_array<BLPointI>("polyline [int]", BL_GEOMETRY_TYPE_POLYLINEI, point_i, add_points);
  test_path_add_array<BLPoint>("polyline [double]", BL_GEOMETRY_TYPE_POLYLINED, point_d, add_points);
  test_path_add_array<BLPointI>("polygon [int]", BL_GEOMETRY_TYPE_POLYGONI, point_i, add_closed_points);
  test_path_add_array<BLPoint>("polygon [double]", BL_GEOMETRY_TYPE_POLYGOND, point_d, add_closed_points);
  test_path_add_array<BLBoxI>("array of boxes [int]", BL_GEOMETRY_TYPE_ARRAY_VIEW_BOXI, box_i, add_boxes);
  test_path_add_array<BLBox>("array of boxes [double]", BL_GEOMETRY_TYPE_ARRAY_VIEW_BOXD, box_d, add_boxes);
  test_path_add_array<BLRectI>("array of rectangles [int]", BL_GEOMETRY_TYPE_ARRAY_VIEW_RECTI, rect_i, add_rects);
  test_path_add_array<BLRect>("array of rectangles [double]", BL_GEOMETRY_TYPE_ARRAY_VIEW_RECTD, rect_d, add_rects);
}

} // {Tests}
} // {bl}

#endif // BL_TEST
