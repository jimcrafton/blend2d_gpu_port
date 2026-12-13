// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

// This file provides utility classes and functions shared between some tests.

#ifndef TESTING_COMMONS_IMAGEDIFF_H_INCLUDED
#define TESTING_COMMONS_IMAGEDIFF_H_INCLUDED

#include <blend2d/blend2d.h>
#include <stdint.h>

namespace ImageUtils {

struct DiffInfo {
  uint32_t max_diff;
  uint64_t cumulative_diff;
};

[[maybe_unused]]
static DiffInfo diff_info(const BLImage& a_image, const BLImage& b_image) noexcept {
  DiffInfo info {};
  BLImageData a_data;
  BLImageData b_data;

  // Used in case of error (image size/format doesn't match).
  info.max_diff = 0xFFFFFFFFu;

  if (a_image.size() != b_image.size())
    return info;

  size_t w = size_t(a_image.width());
  size_t h = size_t(a_image.height());

  if (a_image.get_data(&a_data) != BL_SUCCESS)
    return info;

  if (b_image.get_data(&b_data) != BL_SUCCESS)
    return info;

  if (a_data.format != b_data.format) {
    if ((a_data.format == BL_FORMAT_XRGB32 && b_data.format == BL_FORMAT_PRGB32) ||
        (a_data.format == BL_FORMAT_PRGB32 && b_data.format == BL_FORMAT_XRGB32)) {
      // Pass: We would convert between these two formats on the fly.
    }
    else {
      return info;
    }
  }

  intptr_t a_stride = a_data.stride;
  intptr_t b_stride = b_data.stride;

  const uint8_t* a_line = static_cast<const uint8_t*>(a_data.pixel_data);
  const uint8_t* b_line = static_cast<const uint8_t*>(b_data.pixel_data);

  info.max_diff = 0;

  switch (a_data.format) {
    case BL_FORMAT_XRGB32:
    case BL_FORMAT_PRGB32: {
      uint32_t a_mask = a_data.format == BL_FORMAT_XRGB32 ? 0xFF000000u : 0x0u;
      uint32_t b_mask = b_data.format == BL_FORMAT_XRGB32 ? 0xFF000000u : 0x0u;

      for (size_t y = 0; y < h; y++) {
        const uint32_t* a_ptr = reinterpret_cast<const uint32_t*>(a_line);
        const uint32_t* b_ptr = reinterpret_cast<const uint32_t*>(b_line);

        for (size_t x = 0; x < w; x++) {
          uint32_t a_val = a_ptr[x] | a_mask;
          uint32_t b_val = b_ptr[x] | b_mask;

          if (a_val != b_val) {
            uint32_t a_diff = uint32_t(bl_abs(int((a_val >> 24) & 0xFF) - int((b_val >> 24) & 0xFF)));
            uint32_t r_diff = uint32_t(bl_abs(int((a_val >> 16) & 0xFF) - int((b_val >> 16) & 0xFF)));
            uint32_t gDiff = uint32_t(bl_abs(int((a_val >>  8) & 0xFF) - int((b_val >>  8) & 0xFF)));
            uint32_t b_diff = uint32_t(bl_abs(int((a_val      ) & 0xFF) - int((b_val      ) & 0xFF)));
            uint32_t max_diff = bl_max(a_diff, r_diff, gDiff, b_diff);

            info.max_diff = bl_max(info.max_diff, max_diff);
            info.cumulative_diff += max_diff;
          }
        }

        a_line += a_stride;
        b_line += b_stride;
      }
      break;
    }

    case BL_FORMAT_A8: {
      for (size_t y = 0; y < h; y++) {
        const uint8_t* a_ptr = a_line;
        const uint8_t* b_ptr = b_line;

        for (size_t x = 0; x < w; x++) {
          uint32_t a_val = a_ptr[x];
          uint32_t b_val = b_ptr[x];
          uint32_t diff = uint32_t(bl_abs(int(a_val) - int(b_val)));

          info.max_diff = bl_max(info.max_diff, diff);
          info.cumulative_diff += diff;
        }

        a_line += a_stride;
        b_line += b_stride;
      }
      break;
    }

    default: {
      info.max_diff = 0xFFFFFFFFu;
      break;
    }
  }

  return info;
}

[[maybe_unused]]
static BLImage diff_image(const BLImage& a_image, const BLImage& b_image) noexcept {
  BLImage result;
  BLImageData r_data;
  BLImageData a_data;
  BLImageData b_data;

  if (a_image.size() != b_image.size())
    return result;

  size_t w = size_t(a_image.width());
  size_t h = size_t(a_image.height());

  if (a_image.get_data(&a_data) != BL_SUCCESS)
    return result;

  if (b_image.get_data(&b_data) != BL_SUCCESS)
    return result;

  if (a_data.format != b_data.format)
    return result;

  if (result.create(int(w), int(h), BL_FORMAT_XRGB32) != BL_SUCCESS)
    return result;

  if (result.get_data(&r_data) != BL_SUCCESS)
    return result;

  intptr_t d_stride = r_data.stride;
  intptr_t a_stride = a_data.stride;
  intptr_t b_stride = b_data.stride;

  uint8_t* d_line = static_cast<uint8_t*>(r_data.pixel_data);
  const uint8_t* a_line = static_cast<const uint8_t*>(a_data.pixel_data);
  const uint8_t* b_line = static_cast<const uint8_t*>(b_data.pixel_data);

  auto&& color_from_diff = [](uint32_t diff) noexcept -> uint32_t {
    static constexpr uint32_t low_diff[] = {
      0xFF000000u,
      0xFF0000A0u,
      0xFF0000C0u,
      0xFF0000FFu,
      0xFF0040A0u
    };

    if (diff <= 4u)
      return low_diff[diff];
    else if (diff <= 16u)
      return 0xFF000000u + unsigned((diff * 16u - 1u) << 8);
    else
      return 0xFF000000u + unsigned((127u + diff / 2u) << 16);
  };

  switch (a_data.format) {
    case BL_FORMAT_PRGB32:
    case BL_FORMAT_XRGB32: {
      for (size_t y = 0; y < h; y++) {
        uint32_t* d_ptr = reinterpret_cast<uint32_t*>(d_line);
        const uint32_t* a_ptr = reinterpret_cast<const uint32_t*>(a_line);
        const uint32_t* b_ptr = reinterpret_cast<const uint32_t*>(b_line);

        for (size_t x = 0; x < w; x++) {
          uint32_t a_val = a_ptr[x];
          uint32_t b_val = b_ptr[x];
          uint32_t diff = uint32_t(bl_abs(int(a_val) - int(b_val)));

          uint32_t color = color_from_diff(diff);
          d_ptr[x] = color;
        }

        d_line += d_stride;
        a_line += a_stride;
        b_line += b_stride;
      }
      break;
    }

    case BL_FORMAT_A8: {
      for (size_t y = 0; y < h; y++) {
        uint32_t* d_ptr = reinterpret_cast<uint32_t*>(d_line);
        const uint8_t* a_ptr = a_line;
        const uint8_t* b_ptr = b_line;

        for (size_t x = 0; x < w; x++) {
          uint32_t a_val = a_ptr[x];
          uint32_t b_val = b_ptr[x];
          int a_diff = bl_abs(int((a_val >> 24) & 0xFF) - int((b_val >> 24) & 0xFF));
          int r_diff = bl_abs(int((a_val >> 16) & 0xFF) - int((b_val >> 16) & 0xFF));
          int gDiff = bl_abs(int((a_val >>  8) & 0xFF) - int((b_val >>  8) & 0xFF));
          int b_diff = bl_abs(int((a_val      ) & 0xFF) - int((b_val      ) & 0xFF));

          uint32_t color = color_from_diff(uint32_t(bl_max(a_diff, r_diff, gDiff, b_diff)));
          d_ptr[x] = color;
        }

        d_line += d_stride;
        a_line += a_stride;
        b_line += b_stride;
      }
      break;
    }

    default: {
      result.reset();
      break;
    }
  }

  return result;
}

//! Per-pixel difference helper used by the error-map utilities below: returns the maximum channel difference of
//! pixel `x` in the two lines (PRGB32/XRGB32 compare all four channels with alpha forced opaque for XRGB32).
static inline uint32_t pixel_max_diff(BLFormat format, const uint8_t* a_line, const uint8_t* b_line, size_t x) noexcept {
  if (format == BL_FORMAT_A8)
    return uint32_t(bl_abs(int(a_line[x]) - int(b_line[x])));

  uint32_t mask = format == BL_FORMAT_XRGB32 ? 0xFF000000u : 0u;
  uint32_t a_val = reinterpret_cast<const uint32_t*>(a_line)[x] | mask;
  uint32_t b_val = reinterpret_cast<const uint32_t*>(b_line)[x] | mask;
  uint32_t m = 0;
  for (uint32_t shift = 0; shift < 32; shift += 8)
    m = bl_max(m, uint32_t(bl_abs(int((a_val >> shift) & 0xFF) - int((b_val >> shift) & 0xFF))));
  return m;
}

//! Statistics of the pixels whose difference is above a threshold.
struct DiffStats {
  uint32_t max_diff {};
  uint64_t over_count {};     //!< Number of pixels with a difference greater than the threshold.
  int min_x {}, min_y {}, max_x {}, max_y {}; //!< Bounding box (inclusive) of the pixels over the threshold.
  int worst_x {}, worst_y {}; //!< Location of the pixel with the largest difference.
  uint32_t worst_a {}, worst_b {}; //!< Raw pixel values of A and B at the worst location.
  bool valid {};              //!< False when the images cannot be compared (size / format).
};

[[maybe_unused]]
static DiffStats diff_stats(const BLImage& a_image, const BLImage& b_image, uint32_t threshold) noexcept {
  DiffStats s {};
  BLImageData a_data, b_data;
  if (a_image.size() != b_image.size() ||
      a_image.get_data(&a_data) != BL_SUCCESS || b_image.get_data(&b_data) != BL_SUCCESS ||
      a_data.format != b_data.format)
    return s;

  s.valid = true;
  s.min_x = int(a_image.width());
  s.min_y = int(a_image.height());
  s.max_x = s.max_y = -1;

  for (int y = 0; y < a_image.height(); y++) {
    const uint8_t* a_line = static_cast<const uint8_t*>(a_data.pixel_data) + intptr_t(y) * a_data.stride;
    const uint8_t* b_line = static_cast<const uint8_t*>(b_data.pixel_data) + intptr_t(y) * b_data.stride;
    for (int x = 0; x < a_image.width(); x++) {
      uint32_t d = pixel_max_diff(BLFormat(a_data.format), a_line, b_line, size_t(x));
      if (d > s.max_diff) {
        s.max_diff = d;
        s.worst_x = x;
        s.worst_y = y;
        s.worst_a = a_data.format == BL_FORMAT_A8 ? a_line[x] : reinterpret_cast<const uint32_t*>(a_line)[x];
        s.worst_b = a_data.format == BL_FORMAT_A8 ? b_line[x] : reinterpret_cast<const uint32_t*>(b_line)[x];
      }
      if (d > threshold) {
        s.over_count++;
        s.min_x = bl_min(s.min_x, x);
        s.min_y = bl_min(s.min_y, y);
        s.max_x = bl_max(s.max_x, x);
        s.max_y = bl_max(s.max_y, y);
      }
    }
  }
  return s;
}

//! Error map: black = identical, dark blue..cyan..yellow..red = increasing difference up to 32 levels, magenta =
//! above `threshold` (a real failure). Differences within the threshold stay visible in the cool colors.
[[maybe_unused]]
static BLImage error_map_image(const BLImage& a_image, const BLImage& b_image, uint32_t threshold) noexcept {
  BLImage result;
  BLImageData a_data, b_data, r_data;
  if (a_image.size() != b_image.size() ||
      a_image.get_data(&a_data) != BL_SUCCESS || b_image.get_data(&b_data) != BL_SUCCESS ||
      a_data.format != b_data.format ||
      result.create(a_image.width(), a_image.height(), BL_FORMAT_XRGB32) != BL_SUCCESS ||
      result.get_data(&r_data) != BL_SUCCESS)
    return BLImage();

  for (int y = 0; y < a_image.height(); y++) {
    const uint8_t* a_line = static_cast<const uint8_t*>(a_data.pixel_data) + intptr_t(y) * a_data.stride;
    const uint8_t* b_line = static_cast<const uint8_t*>(b_data.pixel_data) + intptr_t(y) * b_data.stride;
    uint32_t* d_ptr = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(r_data.pixel_data) + intptr_t(y) * r_data.stride);
    for (int x = 0; x < a_image.width(); x++) {
      uint32_t d = pixel_max_diff(BLFormat(a_data.format), a_line, b_line, size_t(x));
      uint32_t c;
      if (d == 0)
        c = 0xFF000000u;
      else if (d > threshold)
        c = 0xFFFF00FFu;
      else {
        // 1..32 maps to a blue -> cyan -> yellow -> red ramp.
        uint32_t t = bl_min<uint32_t>(d, 32u) - 1u; // 0..31
        uint32_t r = t < 16u ? 0u : (t - 16u) * 16u + 15u;
        uint32_t g = t < 16u ? t * 16u + 15u : 255u - (t - 16u) * 8u;
        uint32_t b = t < 16u ? 255u - t * 8u : 0u;
        c = 0xFF000000u | (r << 16) | (g << 8) | b;
      }
      d_ptr[x] = c;
    }
  }
  return result;
}

//! Converts any supported image to XRGB32 (A8 is shown as gray) and returns a [A | B | error map] strip.
[[maybe_unused]]
static BLImage side_by_side_image(const BLImage& a_image, const BLImage& b_image, uint32_t threshold) noexcept {
  BLImage map = error_map_image(a_image, b_image, threshold);
  if (map.is_empty())
    return BLImage();

  int w = a_image.width();
  int h = a_image.height();
  BLImage out;
  if (out.create(w * 3 + 8, h, BL_FORMAT_XRGB32) != BL_SUCCESS)
    return BLImage();

  BLContext ctx;
  BLContextCreateInfo cci {};
  cci.flags = BL_CONTEXT_CREATE_FLAG_DISABLE_JIT;
  if (ctx.begin(out, cci) != BL_SUCCESS)
    return BLImage();
  ctx.set_fill_style(BLRgba32(0xFF404040u));
  ctx.fill_all();

  auto draw = [&](const BLImage& src, int x) {
    if (src.format() == BL_FORMAT_A8) {
      // Show coverage as gray on black.
      BLImage tmp;
      BLImageData sd, td;
      if (src.get_data(&sd) == BL_SUCCESS && tmp.create(w, h, BL_FORMAT_XRGB32) == BL_SUCCESS && tmp.get_data(&td) == BL_SUCCESS) {
        for (int y = 0; y < h; y++) {
          const uint8_t* s = static_cast<const uint8_t*>(sd.pixel_data) + intptr_t(y) * sd.stride;
          uint32_t* t = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(td.pixel_data) + intptr_t(y) * td.stride);
          for (int i = 0; i < w; i++)
            t[i] = 0xFF000000u | (uint32_t(s[i]) * 0x010101u);
        }
        ctx.blit_image(BLPointI(x, 0), tmp);
      }
    }
    else {
      ctx.blit_image(BLPointI(x, 0), src);
    }
  };

  draw(a_image, 0);
  draw(b_image, w + 4);
  ctx.blit_image(BLPointI(2 * w + 8, 0), map);
  ctx.end();
  return out;
}

} // {ImageUtils}

#endif // TESTING_COMMONS_IMAGEDIFF_H_INCLUDED
