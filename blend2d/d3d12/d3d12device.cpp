// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12device_p.h>
#include <blend2d/d3d12/d3d12shaders_p.h>

// Build-time check that dxc-generated shader headers are generated and reachable.
static_assert(sizeof(g_smoke_cs) > 0, "dxc must produce a non-empty DXIL blob");

using Microsoft::WRL::ComPtr;

namespace bl::D3D12Engine {

// bl::D3D12Engine - Device - Utilities
// ====================================

static BLResult result_from_hresult(HRESULT hr) noexcept {
  switch (hr) {
    case E_OUTOFMEMORY:
      return bl_make_error(BL_ERROR_OUT_OF_MEMORY);
    case E_INVALIDARG:
      return bl_make_error(BL_ERROR_INVALID_VALUE);
    case DXGI_ERROR_UNSUPPORTED:
    case DXGI_ERROR_NOT_FOUND:
    case DXGI_ERROR_DEVICE_REMOVED:
    case DXGI_ERROR_DEVICE_RESET:
    case DXGI_ERROR_DEVICE_HUNG:
      return bl_make_error(BL_ERROR_NO_DEVICE);
    default:
      return bl_make_error(BL_ERROR_INVALID_STATE);
  }
}

// Verifies Shader Model 6.0 and wave operations (flatten.hlsl relies on wave intrinsics) and records wave lane counts.
static BLResult query_capabilities(BLD3D12Device* self) noexcept {
  D3D12_FEATURE_DATA_SHADER_MODEL shader_model {};
  shader_model.HighestShaderModel = D3D_SHADER_MODEL_6_0;
  HRESULT hr = self->device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &shader_model, sizeof(shader_model));
  if (FAILED(hr) || shader_model.HighestShaderModel < D3D_SHADER_MODEL_6_0)
    return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

  D3D12_FEATURE_DATA_D3D12_OPTIONS1 options1 {};
  hr = self->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &options1, sizeof(options1));
  if (FAILED(hr) || !options1.WaveOps)
    return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

  self->wave_lane_count_min = options1.WaveLaneCountMin;
  self->wave_lane_count_max = options1.WaveLaneCountMax;
  return BL_SUCCESS;
}

static BLResult create_fence(BLD3D12Device* self) noexcept {
  HRESULT hr = self->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&self->fence));
  if (FAILED(hr))
    return result_from_hresult(hr);

  self->fence_event = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!self->fence_event)
    return bl_make_error(BL_ERROR_OUT_OF_MEMORY);

  self->fence_value = 0;
  return BL_SUCCESS;
}

static BLResult create_queue(BLD3D12Device* self) noexcept {
  D3D12_COMMAND_QUEUE_DESC desc {};
  desc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  desc.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL;
  desc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;

  HRESULT hr = self->device->CreateCommandQueue(&desc, IID_PPV_ARGS(&self->command_queue));
  return FAILED(hr) ? result_from_hresult(hr) : BL_SUCCESS;
}

} // {bl::D3D12Engine}

// bl::D3D12Engine - Device - API
// ==============================

void BLD3D12Device::reset() noexcept {
  if (fence && command_queue)
    bl_d3d12_device_wait_idle(this);

  if (fence_event) {
    ::CloseHandle(fence_event);
    fence_event = nullptr;
  }

  fence.Reset();
  command_queue.Reset();
  device.Reset();
  fence_value = 0;
  wave_lane_count_min = 0;
  wave_lane_count_max = 0;
}

BLResult bl_d3d12_device_create(BLD3D12Device* self) noexcept {
  self->reset();

  ComPtr<IDXGIFactory6> factory;
  HRESULT hr = ::CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
  if (FAILED(hr))
    return bl::D3D12Engine::result_from_hresult(hr);

  // Adapters are enumerated from the most to the least powerful one, software adapters (WARP) are skipped.
  for (UINT index = 0;; index++) {
    ComPtr<IDXGIAdapter1> adapter;
    if (FAILED(factory->EnumAdapterByGpuPreference(index, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter))))
      break;

    DXGI_ADAPTER_DESC1 desc {};
    if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
      continue;

    if (SUCCEEDED(::D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&self->device))))
      break;
  }

  if (!self->device)
    return bl_make_error(BL_ERROR_NO_DEVICE);

  BLResult result = bl::D3D12Engine::query_capabilities(self);
  if (result == BL_SUCCESS)
    result = bl::D3D12Engine::create_queue(self);
  if (result == BL_SUCCESS)
    result = bl::D3D12Engine::create_fence(self);

  if (result != BL_SUCCESS)
    self->reset();
  return result;
}

BLResult bl_d3d12_device_adopt(BLD3D12Device* self, void* device, void* command_queue) noexcept {
  self->reset();

  if (!device)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // QueryInterface validates the type of the object and AddRefs it.
  HRESULT hr = static_cast<IUnknown*>(device)->QueryInterface(IID_PPV_ARGS(&self->device));
  if (FAILED(hr))
    return bl::D3D12Engine::result_from_hresult(hr);

  BLResult result = bl::D3D12Engine::query_capabilities(self);

  if (result == BL_SUCCESS) {
    if (command_queue) {
      hr = static_cast<IUnknown*>(command_queue)->QueryInterface(IID_PPV_ARGS(&self->command_queue));
      if (FAILED(hr)) {
        result = bl::D3D12Engine::result_from_hresult(hr);
      }
      else if (self->command_queue->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
        result = bl_make_error(BL_ERROR_INVALID_VALUE);
      }
      else {
        // The queue must belong to the adopted device.
        ComPtr<ID3D12Device> queue_device;
        if (FAILED(self->command_queue->GetDevice(IID_PPV_ARGS(&queue_device))) || queue_device.Get() != self->device.Get())
          result = bl_make_error(BL_ERROR_INVALID_VALUE);
      }
    }
    else {
      result = bl::D3D12Engine::create_queue(self);
    }
  }

  if (result == BL_SUCCESS)
    result = bl::D3D12Engine::create_fence(self);

  if (result != BL_SUCCESS)
    self->reset();
  return result;
}

BLResult bl_d3d12_device_signal(BLD3D12Device* self, uint64_t* value_out) noexcept {
  if (!self->fence || !self->command_queue || !self->fence_event)
    return bl_make_error(BL_ERROR_NOT_INITIALIZED);

  const uint64_t value = self->fence_value + 1;
  HRESULT hr = self->command_queue->Signal(self->fence.Get(), value);
  if (FAILED(hr))
    return bl::D3D12Engine::result_from_hresult(hr);

  self->fence_value = value;
  if (value_out)
    *value_out = value;
  return BL_SUCCESS;
}

BLResult bl_d3d12_device_wait_value(BLD3D12Device* self, uint64_t value) noexcept {
  if (!self->fence || !self->fence_event)
    return bl_make_error(BL_ERROR_NOT_INITIALIZED);

  if (self->fence->GetCompletedValue() < value) {
    // The event is also signaled when the device is removed (the fence completes with UINT64_MAX).
    HRESULT hr = self->fence->SetEventOnCompletion(value, self->fence_event);
    if (FAILED(hr))
      return bl::D3D12Engine::result_from_hresult(hr);
    ::WaitForSingleObject(self->fence_event, INFINITE);
  }

  // A removed device completes every fence value at once, so the wait above succeeds although the work was never done
  // (Task 6.16). Reported as `BL_ERROR_NO_DEVICE`, so the owner knows to recreate the device and redraw.
  if (self->fence->GetCompletedValue() == UINT64_MAX && self->device && FAILED(self->device->GetDeviceRemovedReason()))
    return bl_make_error(BL_ERROR_NO_DEVICE);

  return BL_SUCCESS;
}

BLResult bl_d3d12_device_wait_idle(BLD3D12Device* self) noexcept {
  uint64_t value;
  BL_PROPAGATE(bl_d3d12_device_signal(self, &value));
  return bl_d3d12_device_wait_value(self, value);
}

#endif // BL_BUILD_OPT_GPU_D3D12
