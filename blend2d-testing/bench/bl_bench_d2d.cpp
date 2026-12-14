// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

// Direct2D reference benchmark (Task 6.18, see docs/design-proposal-d2d-comparison.md).
//
// Draws a subset of the `bl_bench_d3d12` workloads with Direct2D on the same adapter and times them the same way, so
// the D3D12 context's frame times can be compared with a mature GPU 2D renderer at a UI's pace:
//
//   rec    - BeginDraw + the draw calls + EndDraw (host side: Direct2D's batching, tessellation, text layout).
//   wait   - signal a fence, flush the immediate context and wait for it, like `flush(BL_CONTEXT_FLUSH_SYNC)`.
//   frame  - the wall time of the whole frame (rec + wait).
//   GPU    - GPU time per frame from D3D11 timestamp queries around the frame (a second, profiled run).
//
// Direct2D renders into a premultiplied B8G8R8A8 `ID2D1Bitmap1` (the layout of PRGB32) through a D3D11 device created
// on the adapter the D3D12 context picks (high performance, not software). Text uses ABeeZee through a DirectWrite
// in-memory font loader, grayscale antialiasing, baseline placed like Blend2D's `fill_utf8_text()`; images are D2D
// bitmaps of the same pixels; gradients are cached brushes (a D2D UI keeps them, Blend2D builds a BLGradient per draw).
//
// Each workload is written once against `Painter`: the Direct2D painter is timed, a Blend2D raster painter draws the
// reference frame. `diff` / `dpx` are the max channel difference and the pixels differing by more than 32 between the
// two, a sanity check (antialiasing and text rendering differ by design, so there is no limit). The workloads must
// stay identical to their `bl_bench_d3d12` versions: `--save` writes `<workload>-ref.png` (Blend2D, must match
// `bl_bench_d3d12`'s `-cpu.png`) and `<workload>-d2d.png`.
//
// Usage: bl_bench_d2d [--workload=<name>|all] [--frames=N] [--warmup=N] [--interval=<ms>] [--csv=<file>] [--save=<dir>]
//                     [--text=draw|cached] [--list]
//
// `--text=cached` keeps one text layout per string instead of calling `DrawText()` per label (see `D2DState`).

#include <blend2d/blend2d.h>
#include <blend2d-testing/resources/abeezee_regular_ttf.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef NOMINMAX
  #define NOMINMAX
#endif
#include <windows.h>
#include <wrl/client.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <d2d1_3.h>
#include <dwrite_3.h>

using Microsoft::WRL::ComPtr;

namespace {

// Bench - Painter
// ===============

enum FontId : uint32_t { kFont11 = 0, kFont14 = 1, kFontCount = 2 };
enum IconId : uint32_t { kIcon16 = 0, kIcon32 = 1, kIconCount = 2 };
enum GradientId : uint32_t { kGradToolbar = 0, kGradButton = 1, kGradCount = 2 };

//! Vertical two-stop linear gradients of the UI frame (`bl_bench_d3d12`'s `draw_ui()`).
struct GradientDef {
  double y0, y1;
  uint32_t c0, c1;
};

static const GradientDef kGradients[kGradCount] = {
  { 0.0  , 48.0 , 0xFFFFFFFFu, 0xFFE0E4EAu },
  { 740.0, 766.0, 0xFFFDFDFDu, 0xFFDDE3EAu }
};

static const float kFontSizes[kFontCount] = { 11.0f, 14.0f };

//! The draw calls the workloads use. Colors are non-premultiplied 0xAARRGGBB, strokes are 1 pixel wide.
struct Painter {
  virtual ~Painter() noexcept {}
  virtual void clear_all() = 0;
  virtual void fill_all(uint32_t argb) = 0;
  virtual void fill_rect(double x, double y, double w, double h, uint32_t argb) = 0;
  virtual void fill_rect_gradient(double x, double y, double w, double h, GradientId g) = 0;
  virtual void fill_round_rect(double x, double y, double w, double h, double r, uint32_t argb) = 0;
  virtual void fill_round_rect_gradient(double x, double y, double w, double h, double r, GradientId g) = 0;
  virtual void stroke_round_rect(double x, double y, double w, double h, double r, uint32_t argb) = 0;
  virtual void stroke_line(double x0, double y0, double x1, double y1, uint32_t argb) = 0;
  virtual void blit(int x, int y, IconId icon) = 0;
  //! Text with its baseline at `y`, like `fill_utf8_text()`. ASCII only.
  virtual void text(double x, double y, FontId font, const char* s, uint32_t argb) = 0;
  //! Saves the state and intersects the clip with a whole-pixel rect; `restore()` undoes both.
  virtual void save_clip(int x, int y, int w, int h) = 0;
  virtual void restore() = 0;
  //! `star` scaled by `scale` around its center (0.5, 0.5), rotated by `angle` radians and centered at `cx, cy`.
  virtual void fill_star(double cx, double cy, double angle, double scale, uint32_t argb) = 0;
};

// Bench - Workloads (the same draws as in bl_bench_d3d12.cpp)
// ===========================================================

struct Workload {
  const char* name;
  const char* description;
  int width;
  int height;
  uint32_t (*draw)(Painter& p);
};

static uint32_t draw_rects_aligned(Painter& p) {
  p.fill_all(0xFFF0F0F0u);
  uint32_t n = 1;
  for (int i = 0; i < 1000; i++, n++)
    p.fill_rect((i % 40) * 32, (i / 40) * 32, 24, 16, 0xFF000000u | (i * 2654435761u & 0xFFFFFFu));
  return n;
}

static uint32_t draw_text_labels(Painter& p) {
  p.fill_all(0xFFFFFFFFu);
  uint32_t n = 1;
  char buf[32];
  for (int i = 0; i < 400; i++, n++) {
    snprintf(buf, sizeof(buf), "Label text %d", i);
    p.text(8 + (i % 16) * 80, 16 + (i / 16) * 30, kFont11, buf, 0xFF202020u);
  }
  return n;
}

static uint32_t draw_icons_small(Painter& p) {
  p.fill_all(0xFFF0F0F0u);
  uint32_t n = 1;
  for (int i = 0; i < 400; i++, n++)
    p.blit(8 + (i % 20) * 60, 8 + (i / 20) * 38, kIcon32);
  return n;
}

static uint32_t draw_ui(Painter& p) {
  uint32_t n = 0;
  char buf[48];
  p.fill_all(0xFFF3F3F3u); n++;

  // Toolbar: gradient background, 16 icon buttons with labels.
  p.fill_rect_gradient(0, 0, 1280, 48, kGradToolbar); n++;
  for (int i = 0; i < 16; i++) {
    p.blit(12 + i * 76, 8, kIcon16); n++;
    snprintf(buf, sizeof(buf), "Tool %d", i);
    p.text(32 + i * 76, 21, kFont11, buf, 0xFF303030u); n++;
  }

  // Side bar: 24 tree items.
  p.fill_rect(0, 48, 220, 728, 0xFFFAFAFAu); n++;
  p.stroke_line(220.5, 48, 220.5, 776, 0xFFD0D0D0u); n++;
  for (int i = 0; i < 24; i++) {
    if (i == 5) {
      p.fill_round_rect(6, 54 + i * 28, 208, 24, 3, 0xFFCCE0FFu); n++;
    }
    p.blit(14, 58 + i * 28, kIcon16); n++;
    snprintf(buf, sizeof(buf), "Folder item %d", i);
    p.text(38, 71 + i * 28, kFont14, buf, 0xFF202020u); n++;
  }

  // List: header and 30 rows with 4 columns, every row inside its own clip like a child view.
  p.fill_rect(221, 48, 1059, 28, 0xFFEAEAEAu); n++;
  for (int c = 0; c < 4; c++) {
    p.text(232 + c * 260, 66, kFont14, c == 0 ? "Name" : c == 1 ? "Size" : c == 2 ? "Type" : "Modified", 0xFF404040u); n++;
  }
  for (int r = 0; r < 30; r++) {
    const int y = 76 + r * 23;
    p.save_clip(221, y, 1059, 23);
    if (r & 1) {
      p.fill_rect(221, y, 1059, 23, 0xFFFFFFFFu); n++;
    }
    for (int c = 0; c < 4; c++) {
      snprintf(buf, sizeof(buf), c == 0 ? "document_%03d.txt" : c == 1 ? "%d KB" : c == 2 ? "Text file %d" : "2026-12-%02d 10:00", c == 3 ? r % 28 + 1 : r * 7 + c);
      p.text(232 + c * 260, y + 16, kFont11, buf, 0xFF202020u); n++;
    }
    p.restore();
  }

  // Two buttons and a status bar.
  for (int b = 0; b < 2; b++) {
    p.fill_round_rect_gradient(1060.5 + b * 104, 740.5, 96, 26, 4, kGradButton); n++;
    p.stroke_round_rect(1060.5 + b * 104, 740.5, 96, 26, 4, 0xFF8A9AAAu); n++;
    p.text(1088 + b * 104, 758, kFont14, b ? "Cancel" : "OK", 0xFF202020u); n++;
  }
  p.fill_rect(0, 776, 1280, 24, 0xFF2B5797u); n++;
  p.text(10, 793, kFont11, "Ready - 30 items", 0xFFFFFFFFu); n++;
  return n;
}

static uint32_t draw_ui_frame(Painter& p) {
  return draw_ui(p);
}

static uint32_t draw_ui_frame_cleared(Painter& p) {
  p.clear_all();
  return 1u + draw_ui(p);
}

static uint32_t draw_ui_dirty_rect(Painter& p) {
  p.save_clip(221, 76 + 5 * 23, 1059, 23);
  const uint32_t n = draw_ui(p);
  p.restore();
  return n;
}

static uint32_t draw_large_paths(Painter& p) {
  p.fill_all(0xFFFFFFFFu);
  uint32_t n = 1;
  for (int i = 0; i < 20; i++, n++)
    p.fill_star(960, 540, i * 0.157, 1000 - i * 30, 0x30000000u | (i * 2654435761u & 0xFFFFFFu));
  return n;
}

static const Workload kWorkloads[] = {
  { "rects-aligned"   , "1000 pixel-aligned 24x16 rects"                    , 1280,  800, draw_rects_aligned    },
  { "text-labels"     , "400 labels, 11px"                                  , 1280,  800, draw_text_labels      },
  { "icons-32"        , "400 blit_image of a 32x32 icon"                    , 1280,  800, draw_icons_small      },
  { "ui-frame"        , "newui-like window: toolbar, tree, list, buttons"   , 1280,  800, draw_ui_frame         },
  { "ui-frame-cleared", "clear_all() then ui-frame, as newui paints"        , 1280,  800, draw_ui_frame_cleared },
  { "ui-dirty-row"    , "same frame clipped to one list row (dirty rect)"   , 1280,  800, draw_ui_dirty_rect    },
  { "large-paths"     , "20 full-screen 128-curve paths, alpha"             , 1920, 1080, draw_large_paths      },
};

// Bench - Shared Resources
// ========================

//! The pixels and paths both painters draw, made with Blend2D exactly like `bl_bench_d3d12`'s resources.
struct Resources {
  BLFontFace face;
  BLFont fonts[kFontCount];
  BLImage icons[kIconCount];
  BLPath star;

  BLResult init() noexcept {
    BLFontData data;
    BL_PROPAGATE(data.create_from_data(resource_abeezee_regular_ttf, sizeof(resource_abeezee_regular_ttf)));
    BL_PROPAGATE(face.create_from_data(data, 0));
    for (uint32_t i = 0; i < kFontCount; i++)
      BL_PROPAGATE(fonts[i].create_from_face(face, kFontSizes[i]));

    BL_PROPAGATE(make_icon(icons[kIcon16], 16));
    BL_PROPAGATE(make_icon(icons[kIcon32], 32));

    for (int i = 0; i < 64; i++) {
      const double a0 = 6.283185307179586 * i / 64.0;
      const double a1 = 6.283185307179586 * (i + 0.5) / 64.0;
      const double r0 = (i & 1) ? 0.45 : 0.30;
      if (i == 0)
        star.move_to(0.5 + r0 * cos(a0), 0.5 + r0 * sin(a0));
      else
        star.line_to(0.5 + r0 * cos(a0), 0.5 + r0 * sin(a0));
      star.quad_to(0.5 + 0.48 * cos(a1), 0.5 + 0.48 * sin(a1), 0.5 + r0 * cos(a1 + 0.05), 0.5 + r0 * sin(a1 + 0.05));
    }
    star.close();
    return BL_SUCCESS;
  }

  static BLResult make_icon(BLImage& img, int size) noexcept {
    BL_PROPAGATE(img.create(size, size, BL_FORMAT_PRGB32));
    BLContext c(img);
    c.clear_all();
    BLGradient g(BLLinearGradientValues(0, 0, size, size));
    g.add_stop(0.0, BLRgba32(0xFF3060E0u));
    g.add_stop(1.0, BLRgba32(0xFFE06030u));
    c.fill_round_rect(BLRoundRect(1, 1, size - 2, size - 2, size * 0.2), g);
    c.fill_circle(BLCircle(size * 0.5, size * 0.5, size * 0.25), BLRgba32(0xC0FFFFFFu));
    return c.end();
  }
};

// Bench - Blend2D Painter (the reference frame)
// =============================================

struct BLPainter final : Painter {
  BLContext& ctx;
  const Resources& res;

  BLPainter(BLContext& ctx, const Resources& res) noexcept : ctx(ctx), res(res) {}

  static BLGradient gradient(GradientId id) {
    const GradientDef& d = kGradients[id];
    BLGradient g(BLLinearGradientValues(0, d.y0, 0, d.y1));
    g.add_stop(0.0, BLRgba32(d.c0));
    g.add_stop(1.0, BLRgba32(d.c1));
    return g;
  }

  void clear_all() override { ctx.clear_all(); }
  void fill_all(uint32_t argb) override { ctx.fill_all(BLRgba32(argb)); }
  void fill_rect(double x, double y, double w, double h, uint32_t argb) override { ctx.fill_rect(BLRect(x, y, w, h), BLRgba32(argb)); }
  void fill_rect_gradient(double x, double y, double w, double h, GradientId g) override { ctx.fill_rect(BLRect(x, y, w, h), gradient(g)); }
  void fill_round_rect(double x, double y, double w, double h, double r, uint32_t argb) override { ctx.fill_round_rect(BLRoundRect(x, y, w, h, r), BLRgba32(argb)); }
  void fill_round_rect_gradient(double x, double y, double w, double h, double r, GradientId g) override { ctx.fill_round_rect(BLRoundRect(x, y, w, h, r), gradient(g)); }
  void stroke_round_rect(double x, double y, double w, double h, double r, uint32_t argb) override { ctx.stroke_round_rect(BLRoundRect(x, y, w, h, r), BLRgba32(argb)); }
  void stroke_line(double x0, double y0, double x1, double y1, uint32_t argb) override { ctx.stroke_line(BLPoint(x0, y0), BLPoint(x1, y1), BLRgba32(argb)); }
  void blit(int x, int y, IconId icon) override { ctx.blit_image(BLPointI(x, y), res.icons[icon]); }
  void text(double x, double y, FontId font, const char* s, uint32_t argb) override { ctx.fill_utf8_text(BLPoint(x, y), res.fonts[font], s, SIZE_MAX, BLRgba32(argb)); }
  void save_clip(int x, int y, int w, int h) override { ctx.save(); ctx.clip_to_rect(BLRectI(x, y, w, h)); }
  void restore() override { ctx.restore(); }
  void fill_star(double cx, double cy, double angle, double scale, uint32_t argb) override {
    ctx.save();
    ctx.translate(cx, cy);
    ctx.rotate(angle);
    ctx.scale(scale);
    ctx.translate(-0.5, -0.5);
    ctx.fill_path(res.star, BLRgba32(argb));
    ctx.restore();
  }
};

// Bench - Direct2D
// ================

static D2D1_COLOR_F d2d_color(uint32_t argb) noexcept {
  return D2D1::ColorF(float((argb >> 16) & 0xFFu) / 255.0f, float((argb >> 8) & 0xFFu) / 255.0f,
                      float(argb & 0xFFu) / 255.0f, float(argb >> 24) / 255.0f);
}

//! Device, target and the resources of the workloads, created once.
struct D2DState {
  ComPtr<ID3D11Device5> d3d;
  ComPtr<ID3D11DeviceContext4> d3d_ctx;
  ComPtr<ID3D11Fence> fence;
  HANDLE fence_event = nullptr;
  uint64_t fence_value = 0;
  ComPtr<ID3D11Query> q_disjoint, q_begin, q_end;

  ComPtr<ID2D1Factory1> factory;
  ComPtr<ID2D1Device> device;
  ComPtr<ID2D1DeviceContext> dc;
  ComPtr<ID2D1Bitmap1> target;
  uint32_t width = 0, height = 0;

  ComPtr<IDWriteFactory5> dwrite;
  ComPtr<IDWriteInMemoryFontFileLoader> font_loader;
  ComPtr<IDWriteTextFormat> formats[kFontCount];
  float ascent[kFontCount] {};
  const char* font_name = "";
  //! `--text=cached`: one `IDWriteTextLayout` per font + string, made on first use and kept (a D2D UI keeps the
  //! layouts of its labels); otherwise every text draw is a `DrawText()`, which lays the string out again.
  bool cached_text = false;
  std::unordered_map<std::string, ComPtr<IDWriteTextLayout>> layouts;

  ComPtr<ID2D1SolidColorBrush> brush;
  ComPtr<ID2D1LinearGradientBrush> gradients[kGradCount];
  ComPtr<ID2D1Bitmap1> icons[kIconCount];
  ComPtr<ID2D1PathGeometry> star;
  wchar_t adapter_name[128] {};

  ~D2DState() noexcept {
    if (dwrite && font_loader)
      dwrite->UnregisterFontFileLoader(font_loader.Get());
    if (fence_event)
      CloseHandle(fence_event);
  }
};

#define CHECK_HR(expr) do { HRESULT hr_ = (expr); if (FAILED(hr_)) { printf("%s failed (0x%08X)\n", #expr, unsigned(hr_)); return false; } } while (0)

//! D3D11 device on the adapter `bl_d3d12_device_create()` picks: the first non-software adapter by high performance
//! preference.
static bool create_device(D2DState& s) {
  ComPtr<IDXGIFactory6> dxgi;
  CHECK_HR(CreateDXGIFactory1(IID_PPV_ARGS(&dxgi)));
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT i = 0; ; i++) {
    ComPtr<IDXGIAdapter1> a;
    if (FAILED(dxgi->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a))))
      break;
    DXGI_ADAPTER_DESC1 desc;
    if (FAILED(a->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
      continue;
    adapter = a;
    wcsncpy_s(s.adapter_name, desc.Description, _TRUNCATE);
    break;
  }
  if (!adapter) {
    printf("No hardware adapter\n");
    return false;
  }

  ComPtr<ID3D11Device> d3d;
  ComPtr<ID3D11DeviceContext> ctx;
  const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
  CHECK_HR(D3D11CreateDevice(adapter.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                             levels, UINT(sizeof(levels) / sizeof(levels[0])), D3D11_SDK_VERSION, &d3d, nullptr, &ctx));
  CHECK_HR(d3d.As(&s.d3d));
  CHECK_HR(ctx.As(&s.d3d_ctx));
  CHECK_HR(s.d3d->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&s.fence)));
  s.fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!s.fence_event)
    return false;

  D3D11_QUERY_DESC qd {};
  qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
  CHECK_HR(s.d3d->CreateQuery(&qd, &s.q_disjoint));
  qd.Query = D3D11_QUERY_TIMESTAMP;
  CHECK_HR(s.d3d->CreateQuery(&qd, &s.q_begin));
  CHECK_HR(s.d3d->CreateQuery(&qd, &s.q_end));

  D2D1_FACTORY_OPTIONS fo {};
  CHECK_HR(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &fo, reinterpret_cast<void**>(s.factory.GetAddressOf())));
  ComPtr<IDXGIDevice> dxgi_device;
  CHECK_HR(s.d3d.As(&dxgi_device));
  CHECK_HR(s.factory->CreateDevice(dxgi_device.Get(), &s.device));
  CHECK_HR(s.device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &s.dc));
  s.dc->SetUnitMode(D2D1_UNIT_MODE_PIXELS);
  s.dc->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  CHECK_HR(s.dc->CreateSolidColorBrush(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f), &s.brush));
  return true;
}

//! ABeeZee from memory (the font file `bl_bench_d3d12` uses). Falls back to Segoe UI when that fails.
static bool create_fonts(D2DState& s) {
  CHECK_HR(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory5), reinterpret_cast<IUnknown**>(s.dwrite.GetAddressOf())));

  ComPtr<IDWriteFontCollection1> collection;
  const wchar_t* family_name = L"ABeeZee";
  s.font_name = "ABeeZee (in memory)";
  bool ok = SUCCEEDED(s.dwrite->CreateInMemoryFontFileLoader(&s.font_loader)) &&
            SUCCEEDED(s.dwrite->RegisterFontFileLoader(s.font_loader.Get()));
  if (ok) {
    ComPtr<IDWriteFontFile> file;
    ComPtr<IDWriteFontSetBuilder1> builder;
    ComPtr<IDWriteFontSet> set;
    ok = SUCCEEDED(s.font_loader->CreateInMemoryFontFileReference(s.dwrite.Get(), resource_abeezee_regular_ttf, UINT32(sizeof(resource_abeezee_regular_ttf)), nullptr, &file)) &&
         SUCCEEDED(s.dwrite->CreateFontSetBuilder(&builder)) &&
         SUCCEEDED(builder->AddFontFile(file.Get())) &&
         SUCCEEDED(builder->CreateFontSet(&set)) &&
         SUCCEEDED(s.dwrite->CreateFontCollectionFromFontSet(set.Get(), &collection));
  }
  else {
    s.font_loader.Reset();
  }

  UINT32 index = 0;
  BOOL exists = FALSE;
  if (!ok || FAILED(collection->FindFamilyName(family_name, &index, &exists)) || !exists) {
    collection.Reset();
    ComPtr<IDWriteFontCollection> system;
    CHECK_HR(s.dwrite->GetSystemFontCollection(&system));
    CHECK_HR(system.As(&collection));
    family_name = L"Segoe UI";
    s.font_name = "Segoe UI (system, ABeeZee failed)";
    CHECK_HR(collection->FindFamilyName(family_name, &index, &exists));
    if (!exists)
      return false;
  }

  ComPtr<IDWriteFontFamily> family;
  ComPtr<IDWriteFont> font;
  CHECK_HR(collection->GetFontFamily(index, &family));
  CHECK_HR(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font));
  DWRITE_FONT_METRICS m {};
  font->GetMetrics(&m);

  for (uint32_t i = 0; i < kFontCount; i++) {
    const float size = kFontSizes[i];
    s.ascent[i] = float(m.ascent) * size / float(m.designUnitsPerEm);
    CHECK_HR(s.dwrite->CreateTextFormat(family_name, collection.Get(), DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                        DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &s.formats[i]));
    CHECK_HR(s.formats[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP));
    // Uniform spacing puts the first baseline exactly `ascent` below the layout box's top.
    CHECK_HR(s.formats[i]->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, size * 1.25f, s.ascent[i]));
  }
  return true;
}

//! Converts a Blend2D path (moves, lines, quads, cubics, closes) into a filled, non-zero Direct2D geometry.
static bool create_geometry(D2DState& s, const BLPath& path, ComPtr<ID2D1PathGeometry>& out) {
  CHECK_HR(s.factory->CreatePathGeometry(&out));
  ComPtr<ID2D1GeometrySink> sink;
  CHECK_HR(out->Open(&sink));
  sink->SetFillMode(D2D1_FILL_MODE_WINDING);

  const uint8_t* cmd = path.command_data();
  const BLPoint* v = path.vertex_data();
  const size_t n = path.size();
  bool open = false;
  for (size_t i = 0; i < n; ) {
    switch (cmd[i]) {
      case BL_PATH_CMD_MOVE:
        if (open)
          sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->BeginFigure(D2D1::Point2F(float(v[i].x), float(v[i].y)), D2D1_FIGURE_BEGIN_FILLED);
        open = true;
        i++;
        break;
      case BL_PATH_CMD_ON:
        sink->AddLine(D2D1::Point2F(float(v[i].x), float(v[i].y)));
        i++;
        break;
      case BL_PATH_CMD_QUAD:
        if (i + 1 >= n)
          return false;
        sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(float(v[i].x), float(v[i].y)), D2D1::Point2F(float(v[i + 1].x), float(v[i + 1].y))));
        i += 2;
        break;
      case BL_PATH_CMD_CUBIC:
        if (i + 2 >= n)
          return false;
        sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(float(v[i].x), float(v[i].y)), D2D1::Point2F(float(v[i + 1].x), float(v[i + 1].y)),
                                            D2D1::Point2F(float(v[i + 2].x), float(v[i + 2].y))));
        i += 3;
        break;
      case BL_PATH_CMD_CLOSE:
        if (open)
          sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        open = false;
        i++;
        break;
      default:
        printf("Unsupported path command %u\n", unsigned(cmd[i]));
        return false;
    }
  }
  if (open)
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
  CHECK_HR(sink->Close());
  return true;
}

static bool create_resources(D2DState& s, const Resources& res) {
  for (uint32_t i = 0; i < kGradCount; i++) {
    const GradientDef& d = kGradients[i];
    const D2D1_GRADIENT_STOP stops[2] = { { 0.0f, d2d_color(d.c0) }, { 1.0f, d2d_color(d.c1) } };
    ComPtr<ID2D1GradientStopCollection> collection;
    CHECK_HR(s.dc->CreateGradientStopCollection(stops, 2, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &collection));
    CHECK_HR(s.dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, float(d.y0)), D2D1::Point2F(0.0f, float(d.y1))),
                                             collection.Get(), &s.gradients[i]));
  }

  // PRGB32 is premultiplied B8G8R8A8 in memory.
  const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
  for (uint32_t i = 0; i < kIconCount; i++) {
    BLImageData data;
    if (res.icons[i].get_data(&data) != BL_SUCCESS)
      return false;
    CHECK_HR(s.dc->CreateBitmap(D2D1::SizeU(UINT32(data.size.w), UINT32(data.size.h)), data.pixel_data, UINT32(data.stride), &props, &s.icons[i]));
  }
  return create_geometry(s, res.star, s.star);
}

static bool create_target(D2DState& s, uint32_t w, uint32_t h) {
  const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
  s.dc->SetTarget(nullptr);
  s.target.Reset();
  CHECK_HR(s.dc->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, &props, &s.target));
  s.dc->SetTarget(s.target.Get());
  s.width = w;
  s.height = h;

  // Start transparent like the bench's images.
  s.dc->BeginDraw();
  s.dc->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
  CHECK_HR(s.dc->EndDraw());
  return true;
}

//! Signals the fence after everything submitted so far, flushes and waits for it.
static bool wait_gpu(D2DState& s) {
  const uint64_t value = ++s.fence_value;
  CHECK_HR(s.d3d_ctx->Signal(s.fence.Get(), value));
  s.d3d_ctx->Flush();
  if (s.fence->GetCompletedValue() < value) {
    CHECK_HR(s.fence->SetEventOnCompletion(value, s.fence_event));
    WaitForSingleObject(s.fence_event, INFINITE);
  }
  return true;
}

//! Copies the target into a PRGB32 image (outside of BeginDraw / EndDraw).
static bool read_target(D2DState& s, BLImage& out) {
  const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
  ComPtr<ID2D1Bitmap1> cpu;
  CHECK_HR(s.dc->CreateBitmap(D2D1::SizeU(s.width, s.height), nullptr, 0, &props, &cpu));
  CHECK_HR(cpu->CopyFromBitmap(nullptr, s.target.Get(), nullptr));
  D2D1_MAPPED_RECT mapped {};
  CHECK_HR(cpu->Map(D2D1_MAP_OPTIONS_READ, &mapped));

  bool ok = out.create(int(s.width), int(s.height), BL_FORMAT_PRGB32) == BL_SUCCESS;
  BLImageData data;
  if (ok && out.make_mutable(&data) == BL_SUCCESS) {
    for (uint32_t y = 0; y < s.height; y++)
      memcpy(static_cast<uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride, mapped.bits + size_t(y) * mapped.pitch, size_t(s.width) * 4u);
  }
  else {
    ok = false;
  }
  cpu->Unmap();
  return ok;
}

struct D2DPainter final : Painter {
  D2DState& s;
  ID2D1DeviceContext* dc;
  ID2D1SolidColorBrush* brush;
  uint32_t clip_depth = 0;

  explicit D2DPainter(D2DState& s) noexcept : s(s), dc(s.dc.Get()), brush(s.brush.Get()) {}

  ID2D1Brush* solid(uint32_t argb) { brush->SetColor(d2d_color(argb)); return brush; }
  static D2D1_RECT_F rect(double x, double y, double w, double h) { return D2D1::RectF(float(x), float(y), float(x + w), float(y + h)); }

  void clear_all() override { dc->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f)); }
  void fill_all(uint32_t argb) override { dc->FillRectangle(D2D1::RectF(0.0f, 0.0f, float(s.width), float(s.height)), solid(argb)); }
  void fill_rect(double x, double y, double w, double h, uint32_t argb) override { dc->FillRectangle(rect(x, y, w, h), solid(argb)); }
  void fill_rect_gradient(double x, double y, double w, double h, GradientId g) override { dc->FillRectangle(rect(x, y, w, h), s.gradients[g].Get()); }
  void fill_round_rect(double x, double y, double w, double h, double r, uint32_t argb) override {
    dc->FillRoundedRectangle(D2D1::RoundedRect(rect(x, y, w, h), float(r), float(r)), solid(argb));
  }
  void fill_round_rect_gradient(double x, double y, double w, double h, double r, GradientId g) override {
    dc->FillRoundedRectangle(D2D1::RoundedRect(rect(x, y, w, h), float(r), float(r)), s.gradients[g].Get());
  }
  void stroke_round_rect(double x, double y, double w, double h, double r, uint32_t argb) override {
    dc->DrawRoundedRectangle(D2D1::RoundedRect(rect(x, y, w, h), float(r), float(r)), solid(argb), 1.0f);
  }
  void stroke_line(double x0, double y0, double x1, double y1, uint32_t argb) override {
    dc->DrawLine(D2D1::Point2F(float(x0), float(y0)), D2D1::Point2F(float(x1), float(y1)), solid(argb), 1.0f);
  }
  void blit(int x, int y, IconId icon) override {
    ID2D1Bitmap1* bmp = s.icons[icon].Get();
    const D2D1_SIZE_U size = bmp->GetPixelSize();
    dc->DrawBitmap(bmp, D2D1::RectF(float(x), float(y), float(x + int(size.width)), float(y + int(size.height))), 1.0f,
                   D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr);
  }
  void text(double x, double y, FontId font, const char* str, uint32_t argb) override {
    wchar_t buf[64];
    UINT32 n = 0;
    while (str[n] && n < 63) {
      buf[n] = wchar_t(static_cast<unsigned char>(str[n]));
      n++;
    }
    const float top = float(y) - s.ascent[font];
    if (s.cached_text) {
      std::string key(1, char('0' + font));
      key += str;
      ComPtr<IDWriteTextLayout>& layout = s.layouts[key];
      if (!layout && FAILED(s.dwrite->CreateTextLayout(buf, n, s.formats[font].Get(), 4096.0f, kFontSizes[font] * 2.0f, &layout)))
        return;
      dc->DrawTextLayout(D2D1::Point2F(float(x), top), layout.Get(), solid(argb));
      return;
    }
    dc->DrawText(buf, n, s.formats[font].Get(), D2D1::RectF(float(x), top, float(x) + 4096.0f, top + kFontSizes[font] * 2.0f), solid(argb));
  }
  void save_clip(int x, int y, int w, int h) override {
    dc->PushAxisAlignedClip(D2D1::RectF(float(x), float(y), float(x + w), float(y + h)), D2D1_ANTIALIAS_MODE_ALIASED);
    clip_depth++;
  }
  void restore() override {
    if (clip_depth) {
      dc->PopAxisAlignedClip();
      clip_depth--;
    }
  }
  void fill_star(double cx, double cy, double angle, double scale, uint32_t argb) override {
    // Row vectors: the first transform applied is the leftmost. Blend2D's translate, rotate, scale, translate chain.
    const D2D1::Matrix3x2F m = D2D1::Matrix3x2F::Translation(-0.5f, -0.5f) *
                               D2D1::Matrix3x2F::Scale(float(scale), float(scale)) *
                               D2D1::Matrix3x2F::Rotation(float(angle * 57.29577951308232)) *
                               D2D1::Matrix3x2F::Translation(float(cx), float(cy));
    dc->SetTransform(m);
    dc->FillGeometry(s.star.Get(), solid(argb));
    dc->SetTransform(D2D1::Matrix3x2F::Identity());
  }
};

// Bench - Timing
// ==============

using Clock = std::chrono::steady_clock;

static double ms_since(Clock::time_point t0, Clock::time_point t1) noexcept {
  return std::chrono::duration<double, std::milli>(t1 - t0).count();
}

struct Series {
  std::vector<double> v;
  void add(double x) { v.push_back(x); }
  double median() const {
    if (v.empty()) return 0.0;
    std::vector<double> s(v);
    std::sort(s.begin(), s.end());
    return s.size() & 1 ? s[s.size() / 2] : 0.5 * (s[s.size() / 2 - 1] + s[s.size() / 2]);
  }
  double min() const { return v.empty() ? 0.0 : *std::min_element(v.begin(), v.end()); }
};

struct Options {
  const char* workload = "all";
  uint32_t frames = 30;
  uint32_t warmup = 5;
  uint32_t interval_ms = 0;
  const char* csv = nullptr;
  const char* save = nullptr;
  //! `--text=draw` (default): DrawText per label; `--text=cached`: cached text layouts.
  bool cached_text = false;
};

struct Result {
  uint32_t draw_calls = 0;
  Series rec;
  Series wait;
  Series frame;
  Series frame_profiled;
  Series gpu;
  uint32_t disjoint_frames = 0;
  uint32_t max_diff = 0;
  uint32_t diff_pixels = 0;
  bool ok = true;
};

//! Max channel difference and the pixels where a channel differs by more than 32.
static void image_diff(const BLImage& a, const BLImage& b, uint32_t& max_diff, uint32_t& pixels) noexcept {
  max_diff = 256;
  pixels = 0;
  BLImageData da, db;
  if (a.get_data(&da) != BL_SUCCESS || b.get_data(&db) != BL_SUCCESS || da.size != db.size)
    return;
  max_diff = 0;
  for (int y = 0; y < da.size.h; y++) {
    const uint32_t* pa = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(da.pixel_data) + y * da.stride);
    const uint32_t* pb = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(db.pixel_data) + y * db.stride);
    for (int x = 0; x < da.size.w; x++) {
      uint32_t m = 0;
      for (uint32_t sh = 0; sh < 32; sh += 8) {
        const int ca = int((pa[x] >> sh) & 0xFFu), cb = int((pb[x] >> sh) & 0xFFu);
        m = std::max<uint32_t>(m, uint32_t(ca > cb ? ca - cb : cb - ca));
      }
      max_diff = std::max(max_diff, m);
      pixels += m > 32u;
    }
  }
}

static bool run_workload(const Workload& w, const Resources& res, D2DState& s, const Options& opt, Result& r) {
  if (!create_target(s, uint32_t(w.width), uint32_t(w.height)))
    return false;

  const uint32_t total = opt.warmup + opt.frames;
  for (int pass = 0; pass < 2; pass++) {
    const bool profiled = pass == 1;
    for (uint32_t f = 0; f < total; f++) {
      if (opt.interval_ms)
        std::this_thread::sleep_for(std::chrono::milliseconds(opt.interval_ms));

      Clock::time_point t0 = Clock::now();
      if (profiled) {
        s.d3d_ctx->Begin(s.q_disjoint.Get());
        s.d3d_ctx->End(s.q_begin.Get());
      }
      s.dc->BeginDraw();
      s.dc->SetTransform(D2D1::Matrix3x2F::Identity());
      D2DPainter painter(s);
      r.draw_calls = w.draw(painter);
      HRESULT hr = s.dc->EndDraw();
      Clock::time_point t1 = Clock::now();
      if (profiled) {
        s.d3d_ctx->End(s.q_end.Get());
        s.d3d_ctx->End(s.q_disjoint.Get());
      }
      if (FAILED(hr)) {
        printf("EndDraw failed (0x%08X)\n", unsigned(hr));
        return false;
      }
      if (!wait_gpu(s))
        return false;
      Clock::time_point t2 = Clock::now();

      if (f < opt.warmup)
        continue;

      if (profiled) {
        r.frame_profiled.add(ms_since(t0, t2));
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj {};
        UINT64 ts0 = 0, ts1 = 0;
        while (s.d3d_ctx->GetData(s.q_disjoint.Get(), &dj, sizeof(dj), 0) == S_FALSE) {}
        while (s.d3d_ctx->GetData(s.q_begin.Get(), &ts0, sizeof(ts0), 0) == S_FALSE) {}
        while (s.d3d_ctx->GetData(s.q_end.Get(), &ts1, sizeof(ts1), 0) == S_FALSE) {}
        if (dj.Disjoint || dj.Frequency == 0)
          r.disjoint_frames++;
        else
          r.gpu.add(double(ts1 - ts0) * 1000.0 / double(dj.Frequency));
      }
      else {
        r.rec.add(ms_since(t0, t1));
        r.wait.add(ms_since(t1, t2));
        r.frame.add(ms_since(t0, t2));
      }
    }
  }

  // The reference frame: Blend2D's raster context into a cleared image, one frame.
  BLImage ref(w.width, w.height, BL_FORMAT_PRGB32);
  {
    BLContext ctx(ref);
    ctx.clear_all();
    BLPainter painter(ctx, res);
    w.draw(painter);
    ctx.end();
  }
  BLImage d2d;
  if (!read_target(s, d2d))
    return false;
  image_diff(ref, d2d, r.max_diff, r.diff_pixels);

  if (opt.save) {
    const std::string base = std::string(opt.save) + "/" + w.name;
    ref.write_to_file((base + "-ref.png").c_str());
    d2d.write_to_file((base + "-d2d.png").c_str());
  }
  return true;
}

static bool parse_uint(const char* arg, const char* key, uint32_t* out) {
  const size_t n = strlen(key);
  if (strncmp(arg, key, n) != 0)
    return false;
  *out = uint32_t(strtoul(arg + n, nullptr, 10));
  return true;
}

} // {anonymous}

int main(int argc, char** argv) {
  Options opt;
  for (int i = 1; i < argc; i++) {
    const char* a = argv[i];
    if (strncmp(a, "--workload=", 11) == 0)
      opt.workload = a + 11;
    else if (strncmp(a, "--csv=", 6) == 0)
      opt.csv = a + 6;
    else if (strncmp(a, "--save=", 7) == 0)
      opt.save = a + 7;
    else if (strcmp(a, "--text=cached") == 0 || strcmp(a, "--text=draw") == 0)
      opt.cached_text = a[7] == 'c';
    else if (parse_uint(a, "--frames=", &opt.frames) || parse_uint(a, "--warmup=", &opt.warmup) || parse_uint(a, "--interval=", &opt.interval_ms))
      continue;
    else if (strcmp(a, "--list") == 0) {
      for (const Workload& w : kWorkloads)
        printf("%-18s %4dx%-4d  %s\n", w.name, w.width, w.height, w.description);
      return 0;
    }
    else {
      printf("Usage: bl_bench_d2d [--workload=<name>|all] [--frames=N] [--warmup=N] [--interval=<ms>] [--csv=<file>] [--save=<dir>]\n"
             "                    [--text=draw|cached] [--list]\n");
      return strcmp(a, "--help") == 0 ? 0 : 1;
    }
  }
  if (opt.frames == 0)
    opt.frames = 1;

  Resources res;
  if (res.init() != BL_SUCCESS) {
    printf("Failed to create the benchmark resources\n");
    return 1;
  }

  D2DState s;
  if (!create_device(s)) {
    printf("SKIPPED: no usable D3D11 / Direct2D device\n");
    return 0;
  }
  if (!create_fonts(s) || !create_resources(s, res)) {
    printf("Failed to create the Direct2D resources\n");
    return 1;
  }

  s.cached_text = opt.cached_text;
  const char* text_mode = opt.cached_text ? "cached" : "draw";

  FILE* csv = nullptr;
  if (opt.csv && fopen_s(&csv, opt.csv, "w") != 0)
    csv = nullptr;
  if (csv)
    fprintf(csv, "workload,width,height,draw_calls,gpu_rec_ms,gpu_wait_ms,gpu_frame_ms,gpu_frame_min_ms,gpu_frame_profiled_ms,"
                 "gpu_batch_ms,max_diff,diff_pixels,interval_ms,renderer,text\n");

  printf("Direct2D on %ls, font %s, text %s. Frames: %u (+%u warm-up), interval %u ms. Times are medians per frame in ms;\n"
         "GPU time from D3D11 timestamps (profiled run).\n\n", s.adapter_name, s.font_name, text_mode, opt.frames, opt.warmup, opt.interval_ms);
  printf("%-17s %6s | %7s %7s %7s %7s | %7s | %4s %7s\n", "workload", "draws", "rec", "wait", "frame", "min", "GPU", "diff", "dpx");

  int failures = 0;
  for (const Workload& w : kWorkloads) {
    if (strcmp(opt.workload, "all") != 0 && strcmp(opt.workload, w.name) != 0)
      continue;

    Result r;
    if (!run_workload(w, res, s, opt, r)) {
      printf("%-17s FAILED\n", w.name);
      failures++;
      continue;
    }

    const double gpu = r.gpu.median();
    printf("%-17s %6u | %7.3f %7.3f %7.3f %7.3f | %7.3f | %4u %7u%s\n",
           w.name, r.draw_calls, r.rec.median(), r.wait.median(), r.frame.median(), r.frame.min(), gpu, r.max_diff, r.diff_pixels,
           r.disjoint_frames ? " (disjoint frames dropped)" : "");
    if (csv)
      fprintf(csv, "%s,%d,%d,%u,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%u,%u,%u,d2d,%s\n",
              w.name, w.width, w.height, r.draw_calls, r.rec.median(), r.wait.median(), r.frame.median(), r.frame.min(),
              r.frame_profiled.median(), gpu, r.max_diff, r.diff_pixels, opt.interval_ms, text_mode);
  }

  printf("\nrec = BeginDraw + draws + EndDraw; wait = fence signal + flush + wait; frame = rec + wait (wall time); min = fastest frame;\n"
         "GPU = GPU time per frame from timestamps; diff / dpx = max channel difference / pixels off by more than 32 vs\n"
         "Blend2D's raster context (a sanity check, antialiasing and text differ by design).\n");

  if (csv)
    fclose(csv);
  return failures ? 1 : 0;
}
