// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12DEVICE_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12DEVICE_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! Direct3D 12 device, direct command queue and the fence used to synchronize with it (single-queue pipeline).
struct BLD3D12Device {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> command_queue;
  Microsoft::WRL::ComPtr<ID3D12Fence> fence;
  //! Event signaled when the fence reaches a waited value.
  HANDLE fence_event = nullptr;
  //! Last value signaled to the fence.
  uint64_t fence_value = 0;
  //! Minimum and maximum wave (SIMD) lane count reported by the device (Wave32 vs Wave64).
  uint32_t wave_lane_count_min = 0;
  uint32_t wave_lane_count_max = 0;

  BLD3D12Device() noexcept = default;
  BL_NONCOPYABLE(BLD3D12Device)

  ~BLD3D12Device() noexcept { reset(); }

  //! Waits for the GPU to become idle and releases everything.
  void reset() noexcept;
};

//! Creates the DXGI factory, picks the best hardware adapter, creates the device, direct queue and fence.
BL_HIDDEN BLResult bl_d3d12_device_create(BLD3D12Device* self) noexcept;

//! Adopts a caller-supplied `ID3D12Device*` (required) and `ID3D12CommandQueue*` (optional, created when null). Both
//! are AddRef'd, only the fence is created. The caller keeps its own references.
BL_HIDDEN BLResult bl_d3d12_device_adopt(BLD3D12Device* self, void* device, void* command_queue) noexcept;

//! Signals the fence on the queue with the next value (returned in `value_out`) without waiting.
BL_HIDDEN BLResult bl_d3d12_device_signal(BLD3D12Device* self, uint64_t* value_out) noexcept;

//! Blocks until the fence reaches `value`. Fails with `BL_ERROR_NO_DEVICE` when the device was removed (its fence then
//! completes every value without doing the work).
BL_HIDDEN BLResult bl_d3d12_device_wait_value(BLD3D12Device* self, uint64_t value) noexcept;

//! Signals the fence on the queue and blocks until the GPU reaches it.
BL_HIDDEN BLResult bl_d3d12_device_wait_idle(BLD3D12Device* self) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12DEVICE_P_H_INCLUDED
