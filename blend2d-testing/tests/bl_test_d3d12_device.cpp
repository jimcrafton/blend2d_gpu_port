// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

// Smoke test of the Direct3D 12 context: device creation, adopting an existing device, error paths. Skips (exit 0)
// when the machine has no D3D12 capable hardware adapter.

#include <blend2d/blend2d.h>

#include <stdio.h>

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

using Microsoft::WRL::ComPtr;

static int failures = 0;

#define CHECK(cond) \
  do { if (!(cond)) { printf("FAILED: %s (line %d)\n", #cond, __LINE__); failures++; } } while (0)

int main() {
  BLImage img(64, 64, BL_FORMAT_PRGB32);

  // 1. Create flag path: own device.
  {
    BLContextCreateInfo cci {};
    cci.flags = BL_CONTEXT_CREATE_FLAG_GPU_D3D12;
    BLContext ctx;
    BLResult r = ctx.begin(img, cci);
    if (r == BL_ERROR_NO_DEVICE || r == BL_ERROR_NOT_IMPLEMENTED) {
      printf("SKIPPED: no usable D3D12 hardware adapter (error 0x%08X)\n", unsigned(r));
      return 0;
    }
    CHECK(r == BL_SUCCESS);
    CHECK(ctx.context_type() == BL_CONTEXT_TYPE_D3D12);
    CHECK(ctx.flush(BL_CONTEXT_FLUSH_SYNC) == BL_SUCCESS);
    CHECK(ctx.fill_all() == BL_SUCCESS);                                  // Drawing is implemented since Task 4.1...
    CHECK(ctx.clip_to_rect(0, 0, 8, 8) == BL_SUCCESS);                    // ...pixel aligned clipping since Task 6.5...
    CHECK(ctx.clip_to_rect(0.5, 0.0, 4.0, 4.0) == BL_ERROR_NOT_IMPLEMENTED); // ...fractional clip edges are still planned work.
    CHECK(ctx.end() == BL_SUCCESS);
  }

  // 2. Adopt an existing device + queue.
  {
    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGIFactory6> factory;
    CHECK(SUCCEEDED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))));
    ComPtr<IDXGIAdapter1> adapter;
    CHECK(SUCCEEDED(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))));
    CHECK(SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))));

    D3D12_COMMAND_QUEUE_DESC qd {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    CHECK(SUCCEEDED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue))));

    BLD3D12ContextCreateInfo info {};
    info.device = device.Get();
    info.command_queue = queue.Get();

    // Reference counts are compared (not absolute), as child objects like the queue hold references to the device.
    device->AddRef();
    const ULONG device_rc_before = device->Release();
    queue->AddRef();
    const ULONG queue_rc_before = queue->Release();

    {
      BLContext ctx;
      CHECK(bl_context_begin_d3d12(&ctx, &img, &info) == BL_SUCCESS);
      CHECK(ctx.context_type() == BL_CONTEXT_TYPE_D3D12);

      // The context must have AddRef'd the adopted objects.
      device->AddRef();
      CHECK(device->Release() > device_rc_before);
      queue->AddRef();
      CHECK(queue->Release() > queue_rc_before);
    }

    // The context released its references, the caller must still own valid objects.
    device->AddRef();
    CHECK(device->Release() == device_rc_before);
    queue->AddRef();
    CHECK(queue->Release() == queue_rc_before);

    // Device only (queue created internally).
    info.command_queue = nullptr;
    {
      BLContext ctx;
      CHECK(bl_context_begin_d3d12(&ctx, &img, &info) == BL_SUCCESS);
    }

    // Queue without device is rejected.
    info.device = nullptr;
    info.command_queue = queue.Get();
    {
      BLContext ctx;
      CHECK(bl_context_begin_d3d12(&ctx, &img, &info) == BL_ERROR_INVALID_VALUE);
    }

    // Garbage object (not a D3D12 device) is rejected.
    info.device = factory.Get();
    info.command_queue = nullptr;
    {
      BLContext ctx;
      CHECK(bl_context_begin_d3d12(&ctx, &img, &info) != BL_SUCCESS);
    }
  }

  // 3. Raster path is unaffected by the new flag handling.
  {
    BLContext ctx(img);
    CHECK(ctx.context_type() == BL_CONTEXT_TYPE_RASTER);
    CHECK(ctx.fill_all() == BL_SUCCESS);
    ctx.end();
  }

  printf(failures ? "d3d12 device test: %d failure(s)\n" : "d3d12 device test: all passed\n", failures);
  return failures ? 1 : 0;
}
