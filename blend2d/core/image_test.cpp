// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST)

#include <blend2d/core/context.h>
#include <blend2d/core/format_p.h>
#include <blend2d/core/image_p.h>
#include <blend2d/core/imagecodec.h>
#include <blend2d/core/pixelconverter.h>
#include <blend2d/core/random.h>
#include <blend2d/support/math_p.h>

#include <limits>

// bl::Image - Tests
// =================

namespace bl {
namespace Tests {

static void* image_pixel_ptr(const BLImageData& data, int x, int y) noexcept {
  return static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride + size_t(unsigned(x)) * (bl_format_info[data.format].depth / 8u);
}

// Converts a single PRGB128F pixel to an 8-bit `format`. Uses a larger image to verify all pixels are converted.
static uint32_t convert_f32_pixel(float r, float g, float b, float a, BLFormat format) {
  constexpr int kW = 7;
  constexpr int kH = 3;

  BLImage img;
  BLImageData data;
  float pixel[4] = { r, g, b, a };

  EXPECT_SUCCESS(img.create(kW, kH, BL_FORMAT_PRGB128F));
  EXPECT_SUCCESS(img.make_mutable(&data));

  for (int y = 0; y < kH; y++)
    for (int x = 0; x < kW; x++)
      memcpy(image_pixel_ptr(data, x, y), pixel, 16);

  EXPECT_SUCCESS(img.convert(format));
  EXPECT_EQ(img.format(), format);
  EXPECT_SUCCESS(img.get_data(&data));

  uint32_t first = 0;
  size_t bpp = bl_format_info[format].depth / 8u;
  memcpy(&first, data.pixel_data, bpp);

  for (int y = 0; y < kH; y++)
    for (int x = 0; x < kW; x++)
      EXPECT_EQ(memcmp(image_pixel_ptr(data, x, y), &first, bpp), 0);
  return first;
}

static void test_image_export_half() {
  constexpr int kMaxW = 9;
  constexpr int kH = 3;
  constexpr size_t kBufferSize = 512;

  // Colors that have zero alpha must be kept, the last component of each pixel is alpha.
  static const float f32_values[8] = { 4.0f, -0.25f, 65504.0f, 0.0f,  0.5f, 70000.0f, 1e-7f, 1.0f };
  static const uint16_t f16_values[8] = { 0x4400u, 0xB400u, 0x7BFFu, 0x0000u, 0x3800u, 0x7C00u, 0x0002u, 0x3C00u };

  INFO("Testing BLImage::export_half()");
  for (int w = 1; w <= kMaxW; w++) {
    for (uint32_t src_variant = 0; src_variant < 2; src_variant++) {
      BLImage img;
      BLImageData data;

      EXPECT_SUCCESS(img.create(w, kH, BL_FORMAT_PRGB128F));
      EXPECT_SUCCESS(img.make_mutable(&data));

      auto value_index = [&](int x, int y, int c) { return size_t(((x + y) & 1) * 4 + c); };
      for (int y = 0; y < kH; y++)
        for (int x = 0; x < w; x++)
          for (int c = 0; c < 4; c++)
            memcpy(static_cast<uint8_t*>(image_pixel_ptr(data, x, y)) + c * 4, &f32_values[value_index(x, y, c)], 4);

      // The source image can have a negative stride too, in that case it's upside down.
      bool flipped = src_variant != 0;
      BLImage src(img);
      if (flipped)
        EXPECT_SUCCESS(src.create_from_data(w, kH, BL_FORMAT_PRGB128F, image_pixel_ptr(data, 0, kH - 1), -data.stride, BL_DATA_ACCESS_READ));

      for (int padding : { 0, 1, 8, 23 }) {
        for (int direction : { 1, -1 }) {
          for (int offset = 0; offset < 2; offset++) {
            uint8_t buffer[kBufferSize];
            uint8_t expected[kBufferSize];
            memset(buffer, 0xCD, kBufferSize);
            memset(expected, 0xCD, kBufferSize);

            intptr_t stride = intptr_t(w * 8 + padding) * direction;
            size_t first = size_t(offset) + (direction < 0 ? size_t(kH - 1) * size_t(w * 8 + padding) : size_t(0));

            for (int y = 0; y < kH; y++)
              for (int x = 0; x < w; x++)
                for (int c = 0; c < 4; c++)
                  memcpy(expected + intptr_t(first) + y * stride + x * 8 + c * 2, &f16_values[value_index(x, flipped ? kH - 1 - y : y, c)], 2);

            EXPECT_SUCCESS(src.export_half(buffer + first, stride));
            EXPECT_EQ(memcmp(buffer, expected, kBufferSize), 0)
              .message("Invalid output [w=%d flipped=%d stride=%lld offset=%d]", w, int(flipped), (long long)(stride), offset);
          }
        }
      }
    }
  }

  INFO("Testing invalid arguments of BLImage::export_half()");
  {
    uint8_t buffer[kBufferSize];
    memset(buffer, 0xCD, kBufferSize);

    BLImage img;
    EXPECT_EQ(img.export_half(buffer, 64), BL_ERROR_NOT_INITIALIZED);

    for (BLFormat format : { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 }) {
      EXPECT_SUCCESS(img.create(4, 2, format));
      EXPECT_EQ(img.export_half(buffer, 64), BL_ERROR_NOT_IMPLEMENTED);
    }

    EXPECT_SUCCESS(img.create(4, 2, BL_FORMAT_PRGB128F));
    EXPECT_EQ(img.export_half(nullptr, 64), BL_ERROR_INVALID_VALUE);
    for (intptr_t stride : { intptr_t(0), intptr_t(31), intptr_t(-31) })
      EXPECT_EQ(img.export_half(buffer + 256, stride), BL_ERROR_INVALID_VALUE);

    for (uint8_t b : buffer)
      EXPECT_EQ(b, 0xCDu);
  }

  INFO("Testing BLImage::export_half() of a rendered image");
  {
    BLImage img;
    EXPECT_SUCCESS(img.create(5, 1, BL_FORMAT_PRGB128F));

    BLContext ctx(img);
    EXPECT_SUCCESS(ctx.set_comp_op(BL_COMP_OP_SRC_COPY));
    EXPECT_SUCCESS(ctx.fill_all(BLRgba(8.0f, -2.0f, 0.5f, 0.5f)));
    EXPECT_SUCCESS(ctx.end());

    uint16_t half[5 * 4];
    EXPECT_SUCCESS(img.export_half(half, 5 * 8));
    for (size_t i = 0; i < 5; i++) {
      EXPECT_EQ(half[i * 4 + 0], 0x4400u); // 4.0
      EXPECT_EQ(half[i * 4 + 1], 0xBC00u); // -1.0
      EXPECT_EQ(half[i * 4 + 2], 0x3400u); // 0.25
      EXPECT_EQ(half[i * 4 + 3], 0x3800u); // 0.5
    }
  }
}

static void test_image_prgb128f() {
  INFO("Testing BL_FORMAT_PRGB128F format information");
  {
    BLFormatInfo info;
    EXPECT_SUCCESS(info.query(BL_FORMAT_PRGB128F));
    EXPECT_EQ(info.depth, 128u);
    EXPECT_TRUE(info.has_flag(BL_FORMAT_FLAG_FLOAT));
    EXPECT_TRUE(info.has_flag(BL_FORMAT_FLAG_PREMULTIPLIED));

    for (uint32_t i = 0; i < 4; i++) {
      EXPECT_EQ(info.sizes[i], 32u);
      EXPECT_EQ(info.shifts[i], i * 32u);
    }

    // Internal formats are defined relatively to BL_FORMAT_MAX_VALUE, so verify the table matches the enumeration.
    EXPECT_EQ(bl_format_info[size_t(FormatExt::kFRGB32)].depth, 32u);
    EXPECT_EQ(bl_format_info[size_t(FormatExt::kZERO32)].depth, 32u);
    EXPECT_EQ(bl_format_info[size_t(FormatExt::kPRGB64)].depth, 64u);
    EXPECT_EQ(bl_format_info[size_t(FormatExt::kZERO64)].depth, 64u);
    EXPECT_EQ(bl_format_info[size_t(FormatExt::kFRGB128F)].depth, 128u);
    EXPECT_EQ(bl_format_info[size_t(FormatExt::kZERO128F)].depth, 128u);

    // The integer pixel converter doesn't support floating point formats.
    BLPixelConverter pc;
    EXPECT_EQ(info.sanitize(), BL_ERROR_INVALID_VALUE);
    EXPECT_NE(pc.create(bl_format_info[BL_FORMAT_PRGB32], bl_format_info[BL_FORMAT_PRGB128F]), BL_SUCCESS);
    EXPECT_NE(pc.create(bl_format_info[BL_FORMAT_PRGB128F], bl_format_info[BL_FORMAT_PRGB32]), BL_SUCCESS);
  }

  INFO("Testing BL_FORMAT_PRGB128F image create(), assign_deep(), and equals()");
  {
    constexpr int kW = 33;
    constexpr int kH = 5;

    BLImage a;
    BLImage b;
    BLImageData data;

    EXPECT_SUCCESS(a.create(kW, kH, BL_FORMAT_PRGB128F));
    EXPECT_EQ(a.format(), BL_FORMAT_PRGB128F);
    EXPECT_EQ(a.depth(), 128u);
    EXPECT_SUCCESS(a.make_mutable(&data));
    EXPECT_GE(data.stride, intptr_t(kW * 16));

    for (int y = 0; y < kH; y++) {
      for (int x = 0; x < kW; x++) {
        float pixel[4] = { float(x) * 4.0f, -float(y), 1e-6f, 0.25f };
        memcpy(image_pixel_ptr(data, x, y), pixel, 16);
      }
    }

    EXPECT_SUCCESS(b.assign_deep(a));
    EXPECT_TRUE(a.equals(b));

    // Change the last component of the last pixel.
    float changed = 0.250001f;
    EXPECT_SUCCESS(b.make_mutable(&data));
    memcpy(static_cast<uint8_t*>(image_pixel_ptr(data, kW - 1, kH - 1)) + 12, &changed, 4);
    EXPECT_FALSE(a.equals(b));

    // One image is limited to 2^31 - 1 bytes.
    EXPECT_EQ(b.create(16384, 8192, BL_FORMAT_PRGB128F), BL_ERROR_IMAGE_TOO_LARGE);
  }

  INFO("Testing BL_FORMAT_PRGB128F image create_from_data()");
  {
    float pixels[4 * 4 * 2] {};
    BLImage img;
    BLImageData data;

    EXPECT_EQ(img.create_from_data(4, 2, BL_FORMAT_PRGB128F, pixels, 4 * 16 - 1, BL_DATA_ACCESS_RW), BL_ERROR_INVALID_VALUE);
    EXPECT_SUCCESS(img.create_from_data(4, 2, BL_FORMAT_PRGB128F, pixels, 4 * 16, BL_DATA_ACCESS_RW));
    EXPECT_SUCCESS(img.make_mutable(&data));
    EXPECT_EQ(data.pixel_data, static_cast<void*>(pixels));

    // Negative stride and pixel data that is not aligned.
    uint8_t unaligned[2 * 16 * 2 + 1];
    for (uint32_t i = 0; i < 4; i++) {
      float v = float(i) / 4.0f;
      float pixel[4] = { v, v, v, 1.0f };
      memcpy(unaligned + 1 + i * 16, pixel, 16);
    }

    EXPECT_SUCCESS(img.create_from_data(2, 2, BL_FORMAT_PRGB128F, unaligned + 1 + 32, -32, BL_DATA_ACCESS_READ));
    EXPECT_SUCCESS(img.convert(BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(img.get_data(&data));
    EXPECT_EQ(*static_cast<uint32_t*>(image_pixel_ptr(data, 0, 0)), 0xFF808080u);
    EXPECT_EQ(*static_cast<uint32_t*>(image_pixel_ptr(data, 1, 1)), 0xFF404040u);
  }

  INFO("Testing BL_FORMAT_PRGB128F image convert()");
  {
    static constexpr BLFormat formats[] = { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 };

    // Every 8-bit value must survive a round-trip, and going through PRGB128F must match a direct 8-bit conversion.
    for (BLFormat src_format : formats) {
      for (BLFormat dst_format : formats) {
        BLImage src;
        BLImageData data;
        EXPECT_SUCCESS(src.create(256, 4, src_format));
        EXPECT_SUCCESS(src.make_mutable(&data));

        for (uint32_t y = 0; y < 4; y++) {
          for (uint32_t x = 0; x < 256; x++) {
            uint32_t a = src_format == BL_FORMAT_XRGB32 ? 255u : x;
            uint32_t pixel = (a << 24) | (bl_min(x, a) << 16) | ((x * y / 4u) << 8) | (x / 2u);
            if (src_format == BL_FORMAT_A8)
              *static_cast<uint8_t*>(image_pixel_ptr(data, int(x), int(y))) = uint8_t(x);
            else
              *static_cast<uint32_t*>(image_pixel_ptr(data, int(x), int(y))) = pixel;
          }
        }

        BLImage direct(src);
        BLImage via_float(src);
        EXPECT_SUCCESS(via_float.convert(BL_FORMAT_PRGB128F));
        EXPECT_SUCCESS(via_float.convert(dst_format));

        // Conversion from XRGB32 to A8 is not provided by the pixel converter.
        if (src_format == BL_FORMAT_XRGB32 && dst_format == BL_FORMAT_A8)
          continue;

        EXPECT_SUCCESS(direct.convert(dst_format));
        EXPECT_SUCCESS(direct.get_data(&data));

        BLImageData via_data;
        EXPECT_SUCCESS(via_float.get_data(&via_data));

        // The X byte of XRGB32 is undefined, so ignore it.
        uint32_t mask = dst_format == BL_FORMAT_XRGB32 ? 0x00FFFFFFu : 0xFFFFFFFFu;
        for (int y = 0; y < 4; y++) {
          for (int x = 0; x < 256; x++) {
            uint32_t p0 = 0, p1 = 0;
            memcpy(&p0, image_pixel_ptr(data, x, y), bl_format_info[dst_format].depth / 8u);
            memcpy(&p1, image_pixel_ptr(via_data, x, y), bl_format_info[dst_format].depth / 8u);
            EXPECT_EQ(p0 & mask, p1 & mask)
              .message("Conversion %u->PRGB128F->%u of pixel [%d, %d] doesn't match (%08X != %08X)", src_format, dst_format, x, y, p0, p1);
          }
        }
      }
    }

    // XRGB32 is always opaque.
    BLImage x;
    BLImageData data;
    EXPECT_SUCCESS(x.create(1, 1, BL_FORMAT_XRGB32));
    EXPECT_SUCCESS(x.make_mutable(&data));
    *static_cast<uint32_t*>(data.pixel_data) = 0x00FF0000u;
    EXPECT_SUCCESS(x.convert(BL_FORMAT_PRGB128F));
    EXPECT_SUCCESS(x.get_data(&data));

    static constexpr float expected[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
    EXPECT_EQ(memcmp(data.pixel_data, expected, 16), 0);

    // Rounding, clamping, and values that cannot be represented by 8-bit formats.
    constexpr float kInf = std::numeric_limits<float>::infinity();
    constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();

    EXPECT_EQ(convert_f32_pixel(0.5f, 0.25f, 0.0f, 1.0f, BL_FORMAT_PRGB32), 0xFF804000u);
    EXPECT_EQ(convert_f32_pixel(4.0f, 0.5f, -0.2f, 1.0f, BL_FORMAT_PRGB32), 0xFFFF8000u);
    EXPECT_EQ(convert_f32_pixel(4.0f, 0.5f, -0.2f, 1.0f, BL_FORMAT_XRGB32), 0xFFFF8000u);
    EXPECT_EQ(convert_f32_pixel(kInf, kNaN, -kInf, 1.0f, BL_FORMAT_PRGB32), 0xFFFF0000u);
    EXPECT_EQ(convert_f32_pixel(1.0f, 1.0f, 1.0f, kNaN, BL_FORMAT_PRGB32), 0x00000000u);
    EXPECT_EQ(convert_f32_pixel(1.0f, 1.0f, 1.0f, 2.0f, BL_FORMAT_A8), 0xFFu);
    EXPECT_EQ(convert_f32_pixel(1.0f, 0.1f, 0.0f, 0.5f, BL_FORMAT_A8), 0x80u);

    // Premultiplied color is limited by alpha in PRGB32, but not in XRGB32, which has no alpha.
    EXPECT_EQ(convert_f32_pixel(1.0f, 0.1f, 0.0f, 0.5f, BL_FORMAT_PRGB32), 0x80801A00u);
    EXPECT_EQ(convert_f32_pixel(1.0f, 0.1f, 0.0f, 0.5f, BL_FORMAT_XRGB32), 0xFFFF1A00u);
    EXPECT_EQ(convert_f32_pixel(1.0f, 0.5f, 0.0f, 0.0f, BL_FORMAT_PRGB32), 0x00000000u);

    EXPECT_NE(x.convert(BL_FORMAT_NONE), BL_SUCCESS);
    EXPECT_EQ(x.format(), BL_FORMAT_PRGB128F);
  }

  INFO("Testing operations not implemented by BL_FORMAT_PRGB128F images");
  {
    BLImage img;
    EXPECT_SUCCESS(img.create(16, 16, BL_FORMAT_PRGB128F));

    static constexpr const char* codec_names[] = { "BMP", "PNG", "QOI" };
    for (const char* name : codec_names) {
      BLImageCodec codec;
      BLArray<uint8_t> buffer;

      EXPECT_SUCCESS(codec.find_by_name(name));
      EXPECT_EQ(img.write_to_data(buffer, codec), BL_ERROR_NOT_IMPLEMENTED).message("%s encoder must refuse PRGB128F", name);
      EXPECT_TRUE(buffer.is_empty());
    }

    BLImageCodec jpeg;
    BLArray<uint8_t> buffer;
    EXPECT_SUCCESS(jpeg.find_by_name("JPEG"));
    EXPECT_NE(img.write_to_data(buffer, jpeg), BL_SUCCESS);
  }
}

UNIT(image, BL_TEST_GROUP_IMAGE_CONTAINERS) {
  constexpr uint32_t kSize = 256;

  INFO("Testing BLImage::create() and BLImage::make_mutable()");
  {
    BLImage img0;
    BLImage img1;

    EXPECT_SUCCESS(img0.create(kSize, kSize, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(img1.create(kSize, kSize, BL_FORMAT_PRGB32));

    EXPECT_EQ(img0.width(), int(kSize));
    EXPECT_EQ(img0.height(), int(kSize));
    EXPECT_EQ(img0.format(), BL_FORMAT_PRGB32);

    EXPECT_EQ(img1.width(), int(kSize));
    EXPECT_EQ(img1.height(), int(kSize));
    EXPECT_EQ(img1.format(), BL_FORMAT_PRGB32);

    BLImageData imgData0;
    BLImageData imgData1;

    EXPECT_SUCCESS(img0.make_mutable(&imgData0));
    EXPECT_SUCCESS(img1.make_mutable(&imgData1));

    EXPECT_EQ(imgData0.size.w, int(kSize));
    EXPECT_EQ(imgData0.size.h, int(kSize));
    EXPECT_EQ(imgData0.format, BL_FORMAT_PRGB32);

    EXPECT_EQ(imgData1.size.w, int(kSize));
    EXPECT_EQ(imgData1.size.h, int(kSize));
    EXPECT_EQ(imgData1.format, BL_FORMAT_PRGB32);

    // Direct memory manipulation.
    for (size_t y = 0; y < kSize; y++) {
      memset(static_cast<uint8_t*>(imgData0.pixel_data) + intptr_t(y) * imgData0.stride, int(y & 0xFF), kSize * 4);
      memset(static_cast<uint8_t*>(imgData1.pixel_data) + intptr_t(y) * imgData1.stride, int(y & 0xFF), kSize * 4);
    }

    EXPECT_TRUE(img0.equals(img1));
  }

  INFO("Testing BLImage::create() and BLImage::convert()");
  {
    BLImage img0;
    BLImage img1;

    EXPECT_SUCCESS(img0.create(kSize, kSize, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(img1.create(kSize, kSize, BL_FORMAT_A8));

    EXPECT_EQ(img0.width(), int(kSize));
    EXPECT_EQ(img0.height(), int(kSize));
    EXPECT_EQ(img0.format(), BL_FORMAT_PRGB32);

    EXPECT_EQ(img1.width(), int(kSize));
    EXPECT_EQ(img1.height(), int(kSize));
    EXPECT_EQ(img1.format(), BL_FORMAT_A8);

    BLImageData imgData0;
    BLImageData imgData1;

    EXPECT_SUCCESS(img0.make_mutable(&imgData0));
    EXPECT_SUCCESS(img1.make_mutable(&imgData1));

    for (size_t y = 0; y < kSize; y++) {
      uint32_t* line0 = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(imgData0.pixel_data) + intptr_t(y) * imgData0.stride);
      uint8_t* line1 = static_cast<uint8_t*>(imgData1.pixel_data) + intptr_t(y) * imgData1.stride;

      for (uint32_t x = 0; x < kSize; x++) {
        line0[x] = uint32_t((x + y) & 0xFF) << 24;
        line1[x] = uint8_t((x + y) & 0xFF);
      }
    }

    EXPECT_SUCCESS(img0.convert(BL_FORMAT_A8));
    EXPECT_TRUE(img0.equals(img1));
  }

  INFO("Testing BLImage::create_from_data()");
  {
    struct ExternalDataInfo {
      void* external_data;
      size_t destroy_count;
    };

    void* external_data_ptr = malloc(kSize * kSize * 4);
    EXPECT_NE(external_data_ptr, nullptr);

    BLImage img;
    BLImageData img_data;

    // Test create_from_data() without a destroy handler.
    EXPECT_SUCCESS(img.create_from_data(kSize, kSize, BL_FORMAT_PRGB32, external_data_ptr, kSize * 4, BL_DATA_ACCESS_RW));
    EXPECT_EQ(img.width(), int(kSize));
    EXPECT_EQ(img.height(), int(kSize));
    EXPECT_EQ(img.format(), BL_FORMAT_PRGB32);

    EXPECT_SUCCESS(img.make_mutable(&img_data));
    EXPECT_EQ(img_data.size.w, int(kSize));
    EXPECT_EQ(img_data.size.h, int(kSize));
    EXPECT_EQ(img_data.format, BL_FORMAT_PRGB32);
    EXPECT_EQ(img_data.pixel_data, external_data_ptr);

    EXPECT_SUCCESS(img.reset());

    // Test create_from_data() with a destroy handler.
    ExternalDataInfo external_data_info {};

    auto destroy_func = [](void* impl, void* external_data, void* user_data) noexcept -> void {
      bl_unused(impl);

      ExternalDataInfo* info = static_cast<ExternalDataInfo*>(user_data);
      info->destroy_count++;
      info->external_data = external_data;
    };

    EXPECT_SUCCESS(img.create_from_data(kSize, kSize, BL_FORMAT_PRGB32, external_data_ptr, kSize * 4, BL_DATA_ACCESS_RW, destroy_func, &external_data_info));
    EXPECT_EQ(img.width(), int(kSize));
    EXPECT_EQ(img.height(), int(kSize));
    EXPECT_EQ(img.format(), BL_FORMAT_PRGB32);

    EXPECT_SUCCESS(img.make_mutable(&img_data));
    EXPECT_EQ(img_data.size.w, int(kSize));
    EXPECT_EQ(img_data.size.h, int(kSize));
    EXPECT_EQ(img_data.format, BL_FORMAT_PRGB32);
    EXPECT_EQ(img_data.pixel_data, external_data_ptr);

    // Verify our info is zero initialized.
    EXPECT_EQ(external_data_info.external_data, nullptr);
    EXPECT_EQ(external_data_info.destroy_count, 0u);

    // Destroy the image, should call the destroy handler.
    EXPECT_SUCCESS(img.reset());

    // Verify the destroy handler was called once.
    EXPECT_EQ(external_data_info.external_data, external_data_ptr);
    EXPECT_EQ(external_data_info.destroy_count, 1u);

    // Test create_from_data() called on an image that already uses external data, with all combinations of access flags.
    for (BLDataAccessFlags first_access : { BL_DATA_ACCESS_RW, BL_DATA_ACCESS_READ }) {
      for (BLDataAccessFlags second_access : { BL_DATA_ACCESS_RW, BL_DATA_ACCESS_READ }) {
        for (bool shared : { false, true }) {
          uint32_t first_data[4] = { 1, 2, 3, 4 };
          uint32_t second_data[4] = { 5, 6, 7, 8 };

          ExternalDataInfo first_info {};
          ExternalDataInfo second_info {};

          EXPECT_SUCCESS(img.create_from_data(2, 2, BL_FORMAT_PRGB32, first_data, 8, first_access, destroy_func, &first_info));
          EXPECT_SUCCESS(img.create_from_data(2, 2, BL_FORMAT_PRGB32, second_data, 8, second_access, destroy_func, &second_info));
          EXPECT_EQ(first_info.external_data, first_data);
          EXPECT_EQ(first_info.destroy_count, 1u);
          EXPECT_EQ(second_info.destroy_count, 0u);

          // The data must be kept until the last reference is destroyed.
          if (shared) {
            BLImage copy(img);
            EXPECT_SUCCESS(copy.reset());
            EXPECT_EQ(second_info.destroy_count, 0u);
          }

          // Only writable data can be used directly, otherwise the image must make its own copy.
          bool writable = second_access == BL_DATA_ACCESS_RW;
          EXPECT_SUCCESS(img.make_mutable(&img_data));
          EXPECT_EQ(img_data.pixel_data == second_data, writable);
          EXPECT_EQ(static_cast<uint32_t*>(img_data.pixel_data)[0], 5u);
          EXPECT_EQ(second_info.destroy_count, writable ? 0u : 1u);

          EXPECT_SUCCESS(img.reset());
          EXPECT_EQ(second_info.external_data, second_data);
          EXPECT_EQ(first_info.destroy_count, 1u);
          EXPECT_EQ(second_info.destroy_count, 1u);
        }
      }
    }

    free(external_data_ptr);
  }

  INFO("Testing BLImage reference counting");
  {
    BLImage img0;
    BLImageData imgData0;

    EXPECT_SUCCESS(img0.create(kSize, kSize, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(img0.make_mutable(&imgData0));

    for (size_t y = 0; y < kSize; y++) {
      uint32_t* line = reinterpret_cast<uint32_t*>(static_cast<uint8_t*>(imgData0.pixel_data) + intptr_t(y) * imgData0.stride);
      for (uint32_t x = 0; x < kSize; x++) {
        line[x] = uint32_t((x + y) & 0xFF) << 24;
      }
    }

    BLImage img1(img0);
    EXPECT_EQ(img0, img1);

    BLImageData imgData1;
    EXPECT_SUCCESS(img0.make_mutable(&imgData0));
    EXPECT_SUCCESS(img1.make_mutable(&imgData1));

    EXPECT_NE(imgData0.pixel_data, imgData1.pixel_data);
    EXPECT_EQ(img0, img1);
  }

  test_image_prgb128f();
  test_image_export_half();
}

// bl::Image - Scale - Tests
// =========================

struct ScalePixel { float c[4]; };

static ScalePixel& scale_pixel_at(const BLImageData& data, int x, int y) noexcept {
  return *static_cast<ScalePixel*>(image_pixel_ptr(data, x, y));
}

static double scale_filter_weight(BLImageScaleFilter filter, double t) noexcept {
  constexpr double kPi = 3.14159265358979323846;
  t = bl_abs(t);

  switch (filter) {
    case BL_IMAGE_SCALE_FILTER_NEAREST : return t <= 0.5 ? 1.0 : 0.0;
    case BL_IMAGE_SCALE_FILTER_BILINEAR: return t < 1.0 ? 1.0 - t : 0.0;
    case BL_IMAGE_SCALE_FILTER_BICUBIC : return t < 1.0 ? 2.0 / 3.0 - t * t + t * t * t / 2.0 : t < 2.0 ? (2.0 - t) * (2.0 - t) * (2.0 - t) / 6.0 : 0.0;
    default                            : return t == 0.0 ? 1.0 : t < 2.0 ? Math::sin(t * kPi) * Math::sin(t * kPi / 2.0) / (t * kPi * t * kPi / 2.0) : 0.0;
  }
}

// Scales one direction of an array of pixels - the definition of the filter without any optimization.
static void scale_reference(double* dst, int dst_size, intptr_t dst_step, const double* src, int src_size, intptr_t src_step, BLImageScaleFilter filter) noexcept {
  double scale = double(dst_size) / double(src_size);
  double factor = bl_min(scale, 1.0);
  int radius = int(2.0 / factor) + 2;

  for (int i = 0; i < dst_size; i++) {
    double center = (double(i) + 0.5) / scale - 0.5;
    double sum[4] {};
    double weight_sum = 0.0;

    for (int j = int(center) - radius; j <= int(center) + radius; j++) {
      double w = scale_filter_weight(filter, (center - double(j)) * factor);
      const double* p = src + intptr_t(bl_clamp(j, 0, src_size - 1)) * src_step;
      weight_sum += w;
      for (uint32_t k = 0; k < 4; k++)
        sum[k] += p[k] * w;
    }

    for (uint32_t k = 0; k < 4; k++)
      dst[intptr_t(i) * dst_step + intptr_t(k)] = sum[k] / weight_sum;
  }
}

static constexpr BLImageScaleFilter scale_filters[] = {
  BL_IMAGE_SCALE_FILTER_NEAREST, BL_IMAGE_SCALE_FILTER_BILINEAR, BL_IMAGE_SCALE_FILTER_BICUBIC, BL_IMAGE_SCALE_FILTER_LANCZOS
};

static void test_image_scale_reference() noexcept {
  INFO("Testing BLImage::scale() with BL_FORMAT_PRGB128F against a reference implementation");

  constexpr int kMaxSize = 150;
  constexpr intptr_t kLine = kMaxSize * 4;
  static double a[kMaxSize * kLine];
  static double b[kMaxSize * kLine];
  static uint8_t external[(kMaxSize + 1) * kMaxSize * 16];

  BLRandom rnd(0x1234);
  uint32_t limited_count = 0;

  for (uint32_t n = 0; n < 1200; n++) {
    BLImageScaleFilter filter = scale_filters[n % 4u];
    auto random_size = [&]() noexcept { return 1 + int(rnd.next_uint32() % (rnd.next_uint32() % 3u ? 40u : uint32_t(kMaxSize))); };

    int sw = random_size();
    int sh = random_size();
    int dw = n % 5u == 0 ? sw : random_size();
    int dh = n % 7u == 0 ? sh : random_size();

    // Use external data as well - the stride is padded and it's negative if the image is stored bottom-up.
    BLImage src;
    intptr_t stride = (kMaxSize + 1) * 16;
    if (n % 3u == 0)
      EXPECT_SUCCESS(src.create(sw, sh, BL_FORMAT_PRGB128F));
    else if (n % 3u == 1)
      EXPECT_SUCCESS(src.create_from_data(sw, sh, BL_FORMAT_PRGB128F, external, stride));
    else
      EXPECT_SUCCESS(src.create_from_data(sw, sh, BL_FORMAT_PRGB128F, external + (sh - 1) * stride, -stride));

    BLImageData sd;
    EXPECT_SUCCESS(src.make_mutable(&sd));
    for (int y = 0; y < sh; y++) {
      for (int x = 0; x < sw; x++) {
        ScalePixel& p = scale_pixel_at(sd, x, y);
        uint32_t r = rnd.next_uint32() % 4u;
        p.c[3] = r == 0 ? 0.0f : r == 1 ? 1.0f : float(rnd.next_double());
        for (uint32_t k = 0; k < 3; k++)
          p.c[k] = float(rnd.next_double() * 6.0 - 1.0);
        for (uint32_t k = 0; k < 4; k++)
          a[y * kLine + x * 4 + intptr_t(k)] = double(p.c[k]);
      }
    }

    // A direction that doesn't change the size is only processed if there is no other one.
    const double* expected = a;
    if (dw != sw || dh == sh) {
      for (int y = 0; y < sh; y++)
        scale_reference(b + y * kLine, dw, 4, a + y * kLine, sw, 4, filter);
      expected = b;
    }

    if (dh != sh) {
      double* out = expected == a ? b : a;
      for (int x = 0; x < dw; x++)
        scale_reference(out + x * 4, dh, kLine, expected + x * 4, sh, kLine, filter);
      expected = out;
    }

    // Both images can be the same.
    BLImage dst;
    if (n % 11u == 0) {
      EXPECT_SUCCESS(BLImage::scale(src, src, BLSizeI(dw, dh), filter));
      dst = src;
    }
    else {
      EXPECT_SUCCESS(BLImage::scale(dst, src, BLSizeI(dw, dh), filter));
    }

    EXPECT_EQ(dst.size(), BLSizeI(dw, dh));
    EXPECT_EQ(dst.format(), BL_FORMAT_PRGB128F);

    BLImageData dd;
    EXPECT_SUCCESS(dst.get_data(&dd));
    for (int y = 0; y < dh; y++) {
      for (int x = 0; x < dw; x++) {
        double e[4];
        memcpy(e, expected + y * kLine + x * 4, sizeof(e));

        // Color follows alpha if it has to be limited.
        if (e[3] > 1.0 + 1e-6 || e[3] < -1e-6) {
          limited_count++;
          for (uint32_t k = 0; k < 3; k++)
            e[k] = e[3] > 1.0 ? e[k] / e[3] : bl_max(e[k], 0.0);
        }
        else if (e[3] < 1e-6 && filter == BL_IMAGE_SCALE_FILTER_LANCZOS) {
          // It's not certain whether alpha is negative, both is correct.
          continue;
        }
        e[3] = bl_clamp(e[3], 0.0, 1.0);

        const ScalePixel& p = scale_pixel_at(dd, x, y);
        EXPECT_GE(p.c[3], 0.0f);
        EXPECT_LE(p.c[3], 1.0f);
        for (uint32_t k = 0; k < 4; k++)
          EXPECT_LT(bl_abs(double(p.c[k]) - e[k]), 1e-5)
            .message("[%d, %d] component %u is %g, expected %g (filter=%u %dx%d -> %dx%d)", x, y, k, double(p.c[k]), e[k], unsigned(filter), sw, sh, dw, dh);
      }
    }
  }

  // Make sure that limiting of alpha was tested.
  EXPECT_GT(limited_count, 1000u);
}

static void test_image_scale_special_cases() noexcept {
  constexpr float kInf = std::numeric_limits<float>::infinity();
  constexpr float kNaN = std::numeric_limits<float>::quiet_NaN();
  static constexpr int sizes[] = { 1, 2, 7, 33, 96, 98, 150, 500 };

  auto fill = [](BLImage& img, const ScalePixel& p) noexcept {
    BLImageData data;
    EXPECT_SUCCESS(img.make_mutable(&data));
    for (int y = 0; y < data.size.h; y++)
      for (int x = 0; x < data.size.w; x++)
        scale_pixel_at(data, x, y) = p;
  };

  INFO("Testing BLImage::scale() with BL_FORMAT_PRGB128F images that have a constant color");
  static constexpr ScalePixel colors[] = {
    {{ 0.1f, 1.0f / 3.0f, 12345.678f, 1.0f }}, {{ -0.7f, 0.3f, 1e-20f, 0.9f }}, {{ 0.5f, 0.25f, 3.0f, 0.0f }}
  };

  for (const ScalePixel& color : colors) {
    BLImage src;
    EXPECT_SUCCESS(src.create(97, 61, BL_FORMAT_PRGB128F));
    fill(src, color);

    for (BLImageScaleFilter filter : scale_filters) {
      for (int size : sizes) {
        BLImage dst;
        EXPECT_SUCCESS(BLImage::scale(dst, src, BLSizeI(size, 151 - size % 151), filter));

        BLImageData data;
        EXPECT_SUCCESS(dst.get_data(&data));
        for (int y = 0; y < data.size.h; y++)
          for (int x = 0; x < data.size.w; x++)
            EXPECT_EQ(memcmp(&scale_pixel_at(data, x, y), &color, sizeof(color)), 0)
              .message("Pixel [%d, %d] differs (filter=%u size=%d)", x, y, unsigned(filter), size);
      }
    }
  }

  INFO("Testing BLImage::scale() with BL_FORMAT_PRGB128F images that are reduced to a single pixel");
  {
    // Each pixel has the same weight if the nearest filter is used, so the output is the average.
    BLImage src;
    BLImageData data;
    EXPECT_SUCCESS(src.create(3000, 2, BL_FORMAT_PRGB128F));
    EXPECT_SUCCESS(src.make_mutable(&data));
    for (int y = 0; y < 2; y++)
      for (int x = 0; x < 3000; x++)
        scale_pixel_at(data, x, y) = ScalePixel{{ float(x), float(y), 0.0f, 1.0f }};

    BLImage dst;
    EXPECT_SUCCESS(BLImage::scale(dst, src, BLSizeI(1, 1), BL_IMAGE_SCALE_FILTER_NEAREST));
    EXPECT_SUCCESS(dst.get_data(&data));
    EXPECT_EQ(scale_pixel_at(data, 0, 0).c[0], 1499.5f);
    EXPECT_EQ(scale_pixel_at(data, 0, 0).c[1], 0.5f);
    EXPECT_EQ(scale_pixel_at(data, 0, 0).c[3], 1.0f);
  }

  INFO("Testing BLImage::scale() with BL_FORMAT_PRGB128F images that have pixels that are not finite");
  for (float value : { kInf, kNaN }) {
    for (BLImageScaleFilter filter : scale_filters) {
      for (int size : { 3, 9, 27, 45 }) {
        BLImage src;
        EXPECT_SUCCESS(src.create(9, 9, BL_FORMAT_PRGB128F));
        fill(src, ScalePixel{{ 0.5f, 0.5f, 0.5f, 1.0f }});

        BLImageData data;
        EXPECT_SUCCESS(src.make_mutable(&data));
        scale_pixel_at(data, 4, 4).c[0] = value;

        BLImage dst;
        EXPECT_SUCCESS(BLImage::scale(dst, src, BLSizeI(size, size), filter));
        EXPECT_SUCCESS(dst.get_data(&data));

        // Only pixels that have a non-zero weight can be affected, other components never are.
        double scale = double(size) / 9.0;
        double factor = bl_min(scale, 1.0);
        for (int y = 0; y < size; y++) {
          for (int x = 0; x < size; x++) {
            const ScalePixel& p = scale_pixel_at(data, x, y);
            double wx = scale_filter_weight(filter, ((double(x) + 0.5) / scale - 4.5) * factor);
            double wy = size == 9 ? double(y == 4) : scale_filter_weight(filter, ((double(y) + 0.5) / scale - 4.5) * factor);

            bool is_affected = bl_abs(wx) > 1e-9 && bl_abs(wy) > 1e-9;
            EXPECT_EQ(Math::is_finite(p.c[0]), !is_affected)
              .message("Pixel [%d, %d] is %g (filter=%u size=%d)", x, y, double(p.c[0]), unsigned(filter), size);
            EXPECT_EQ(p.c[1], 0.5f);
            EXPECT_EQ(p.c[3], 1.0f);
          }
        }
      }
    }
  }

  INFO("Testing BLImage::scale() with invalid arguments");
  {
    BLImage src;
    BLImage dst;
    EXPECT_SUCCESS(src.create(4, 4, BL_FORMAT_PRGB128F));
    EXPECT_EQ(BLImage::scale(dst, src, BLSizeI(0, 4), BL_IMAGE_SCALE_FILTER_BILINEAR), BL_ERROR_INVALID_VALUE);
    EXPECT_EQ(BLImage::scale(dst, src, BLSizeI(4, 4), BL_IMAGE_SCALE_FILTER_NONE), BL_ERROR_INVALID_VALUE);
    EXPECT_TRUE(dst.is_empty());
  }
}

static void test_image_scale_a8() noexcept {
  INFO("Testing BLImage::scale() with BL_FORMAT_A8 images");

  // Alpha of a PRGB32 image is calculated from the same weights, so it must be the same. Narrow images are important,
  // because the vertical pass aligns the beginning of each row.
  BLRandom rnd(0x5678);

  for (BLImageScaleFilter filter : scale_filters) {
    for (int sw = 1; sw <= 20; sw++) {
      for (int dw = 1; dw <= 20; dw++) {
        int sh = 1 + int(rnd.next_uint32() % 40u);
        int dh = 1 + int(rnd.next_uint32() % 40u);

        BLImage src[2];
        BLImageData sd[2];
        EXPECT_SUCCESS(src[0].create(sw, sh, BL_FORMAT_A8));
        EXPECT_SUCCESS(src[1].create(sw, sh, BL_FORMAT_PRGB32));
        EXPECT_SUCCESS(src[0].make_mutable(&sd[0]));
        EXPECT_SUCCESS(src[1].make_mutable(&sd[1]));

        for (int y = 0; y < sh; y++) {
          for (int x = 0; x < sw; x++) {
            uint32_t a = rnd.next_uint32() & 0xFFu;
            *static_cast<uint8_t*>(image_pixel_ptr(sd[0], x, y)) = uint8_t(a);
            *static_cast<uint32_t*>(image_pixel_ptr(sd[1], x, y)) = a << 24;
          }
        }

        BLImage dst[2];
        BLImageData dd[2];
        for (uint32_t i = 0; i < 2; i++) {
          EXPECT_SUCCESS(BLImage::scale(dst[i], src[i], BLSizeI(dw, dh), filter));
          EXPECT_SUCCESS(dst[i].get_data(&dd[i]));
        }

        for (int y = 0; y < dh; y++) {
          for (int x = 0; x < dw; x++) {
            uint32_t a = *static_cast<const uint8_t*>(image_pixel_ptr(dd[0], x, y));
            uint32_t b = *static_cast<const uint32_t*>(image_pixel_ptr(dd[1], x, y)) >> 24;
            EXPECT_EQ(a, b)
              .message("Pixel [%d, %d] differs (filter=%u %dx%d -> %dx%d)", x, y, unsigned(filter), sw, sh, dw, dh);
          }
        }
      }
    }
  }
}

static void test_image_scale_8bit_precision() noexcept {
  INFO("Testing BLImage::scale() with 8-bit images against BL_FORMAT_PRGB128F images");

  static constexpr BLFormat formats[] = { BL_FORMAT_PRGB32, BL_FORMAT_XRGB32, BL_FORMAT_A8 };
  static constexpr BLSizeI sizes[][2] = {
    { BLSizeI(  40,  50), BLSizeI( 61, 170) },
    { BLSizeI(  64,  64), BLSizeI( 32,  32) },
    { BLSizeI( 200, 300), BLSizeI( 31,  40) },
    { BLSizeI(1000, 900), BLSizeI( 16,  13) },
    { BLSizeI(2000, 300), BLSizeI(  5, 300) },
    { BLSizeI( 300, 2000), BLSizeI( 300,  5) },
    { BLSizeI(1200, 1500), BLSizeI( 2,   3) }
  };

  BLRandom rnd(0x9ABC);

  for (BLFormat format : formats) {
    for (const BLSizeI* size : sizes) {
      // Weights are multiples of 1/256, so some pixels are not used at all if there are more than 256 of them. This is
      // sampling, which has a standard error of about 1.8 with random pixels that are used by this test.
      bool is_sampled = size[0].w > size[1].w * 256 || size[0].h > size[1].h * 256;
      double max_error_limit = is_sampled ? 12.0 : 2.5;
      double mean_error_limit = is_sampled ? 2.2 : 0.8;

      BLImage src[2];
      BLImageData sd[2];

      EXPECT_SUCCESS(src[0].create(size[0].w, size[0].h, format));
      EXPECT_SUCCESS(src[1].create(size[0].w, size[0].h, BL_FORMAT_PRGB128F));
      EXPECT_SUCCESS(src[0].make_mutable(&sd[0]));
      EXPECT_SUCCESS(src[1].make_mutable(&sd[1]));

      // The range of values is limited, so Lanczos never exceeds the 8-bit range, which would be clamped by each pass.
      for (int y = 0; y < size[0].h; y++) {
        for (int x = 0; x < size[0].w; x++) {
          uint32_t v = (rnd.next_uint32() & 0x007F7F7Fu) + 0x00404040u;
          ScalePixel& p = scale_pixel_at(sd[1], x, y);

          if (format == BL_FORMAT_A8)
            *static_cast<uint8_t*>(image_pixel_ptr(sd[0], x, y)) = uint8_t(v & 0xFFu);
          else
            *static_cast<uint32_t*>(image_pixel_ptr(sd[0], x, y)) = v | 0xFF000000u;

          for (uint32_t k = 0; k < 3; k++)
            p.c[k] = float((v >> (k * 8u)) & 0xFFu);
          p.c[3] = 1.0f;
        }
      }

      for (BLImageScaleFilter filter : scale_filters) {
        BLImage dst[2];
        BLImageData dd[2];

        for (uint32_t i = 0; i < 2; i++) {
          EXPECT_SUCCESS(BLImage::scale(dst[i], src[i], size[1], filter));
          EXPECT_SUCCESS(dst[i].get_data(&dd[i]));
        }

        double error_sum = 0.0;
        uint32_t channel_count = format == BL_FORMAT_A8 ? 1u : 3u;

        for (int y = 0; y < size[1].h; y++) {
          for (int x = 0; x < size[1].w; x++) {
            const uint8_t* p = static_cast<const uint8_t*>(image_pixel_ptr(dd[0], x, y));
            uint32_t v = format == BL_FORMAT_A8 ? uint32_t(p[0]) : *reinterpret_cast<const uint32_t*>(p);

            if (format != BL_FORMAT_A8)
              EXPECT_EQ(v >> 24, 0xFFu);

            for (uint32_t k = 0; k < channel_count; k++) {
              double a = double((v >> (k * 8u)) & 0xFFu);
              double b = double(scale_pixel_at(dd[1], x, y).c[k]);

              error_sum += bl_abs(a - b);
              EXPECT_LT(bl_abs(a - b), max_error_limit)
                .message("[%d, %d] component %u is %g, expected %g (format=%u filter=%u %dx%d -> %dx%d)", x, y, k, a, b, unsigned(format), unsigned(filter), size[0].w, size[0].h, size[1].w, size[1].h);
            }
          }
        }

        double mean_error = error_sum / (double(size[1].w) * double(size[1].h) * double(channel_count));
        EXPECT_LT(mean_error, mean_error_limit)
          .message("Mean error is %g (format=%u filter=%u %dx%d -> %dx%d)", mean_error, unsigned(format), unsigned(filter), size[0].w, size[0].h, size[1].w, size[1].h);
      }
    }
  }

  INFO("Testing BLImage::scale() with 8-bit images that have sharp edges");
  for (BLFormat format : formats) {
    // Only one direction is scaled, because each pass clamps its output.
    for (bool is_vertical : { false, true }) {
      for (int dst_size : { 11, 57, 90 }) {
        BLSizeI src_size = is_vertical ? BLSizeI(12, 30) : BLSizeI(30, 12);
        BLImage src[2];
        BLImageData sd[2];

        EXPECT_SUCCESS(src[0].create(src_size.w, src_size.h, format));
        EXPECT_SUCCESS(src[1].create(src_size.w, src_size.h, BL_FORMAT_PRGB128F));
        EXPECT_SUCCESS(src[0].make_mutable(&sd[0]));
        EXPECT_SUCCESS(src[1].make_mutable(&sd[1]));

        for (int y = 0; y < src_size.h; y++) {
          for (int x = 0; x < src_size.w; x++) {
            uint32_t v = ((is_vertical ? y : x) / 5) & 1 ? 0xFFFFFFFFu : 0xFF000000u;
            if (format == BL_FORMAT_A8)
              *static_cast<uint8_t*>(image_pixel_ptr(sd[0], x, y)) = uint8_t(v & 0xFFu);
            else
              *static_cast<uint32_t*>(image_pixel_ptr(sd[0], x, y)) = v;

            float c = float(v & 0xFFu);
            scale_pixel_at(sd[1], x, y) = ScalePixel{{ c, c, c, 1.0f }};
          }
        }

        for (BLImageScaleFilter filter : scale_filters) {
          BLImage dst[2];
          BLImageData dd[2];
          BLSizeI size = is_vertical ? BLSizeI(src_size.w, dst_size) : BLSizeI(dst_size, src_size.h);

          for (uint32_t i = 0; i < 2; i++) {
            EXPECT_SUCCESS(BLImage::scale(dst[i], src[i], size, filter));
            EXPECT_SUCCESS(dst[i].get_data(&dd[i]));
          }

          for (int y = 0; y < size.h; y++) {
            for (int x = 0; x < size.w; x++) {
              double a = double(*static_cast<const uint8_t*>(image_pixel_ptr(dd[0], x, y)));
              double b = bl_clamp(double(scale_pixel_at(dd[1], x, y).c[0]), 0.0, 255.0);
              EXPECT_LT(bl_abs(a - b), 2.5)
                .message("[%d, %d] is %g, expected %g (format=%u filter=%u size=%d)", x, y, a, b, unsigned(format), unsigned(filter), dst_size);
            }
          }
        }
      }
    }
  }

  INFO("Testing BLImage::scale() with 8-bit images that have a constant color");
  {
    static constexpr int src_sizes[] = { 1, 3, 100, 255, 256, 257, 700, 3000 };
    static constexpr int dst_sizes[] = { 1, 2, 9, 130 };

    for (BLFormat format : formats) {
      for (int src_size : src_sizes) {
        BLImage src;
        BLImageData sd;
        EXPECT_SUCCESS(src.create(src_size, 1 + src_size / 2, format));
        EXPECT_SUCCESS(src.make_mutable(&sd));

        uint32_t color = format == BL_FORMAT_A8 ? 0xFFu : format == BL_FORMAT_XRGB32 ? 0xFFFF8001u : 0xC0C08001u;
        size_t pixel_size = format == BL_FORMAT_A8 ? 1u : 4u;

        for (int y = 0; y < sd.size.h; y++)
          for (int x = 0; x < sd.size.w; x++)
            memcpy(image_pixel_ptr(sd, x, y), &color, pixel_size);

        for (BLImageScaleFilter filter : scale_filters) {
          for (int dst_size : dst_sizes) {
            BLImage dst;
            BLImageData dd;
            EXPECT_SUCCESS(BLImage::scale(dst, src, BLSizeI(dst_size, dst_size), filter));
            EXPECT_SUCCESS(dst.get_data(&dd));

            for (int y = 0; y < dst_size; y++)
              for (int x = 0; x < dst_size; x++)
                EXPECT_EQ(memcmp(image_pixel_ptr(dd, x, y), &color, pixel_size), 0)
                  .message("Pixel [%d, %d] differs (format=%u filter=%u %d -> %d)", x, y, unsigned(format), unsigned(filter), src_size, dst_size);
          }
        }
      }
    }
  }
}

UNIT(image_scale, BL_TEST_GROUP_IMAGE_CONTAINERS) {
  test_image_scale_8bit_precision();
  test_image_scale_a8();
  test_image_scale_reference();
  test_image_scale_special_cases();
}

} // {Tests}
} // {bl}

#endif // BL_TEST
