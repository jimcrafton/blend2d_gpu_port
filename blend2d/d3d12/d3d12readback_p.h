// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12READBACK_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12READBACK_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/image.h>
#include <blend2d/d3d12/d3d12device_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! GPU render target and the CPU read-back path that copies it into a `BLImage`.
//!
//! The texture is an `R32_UINT` UAV holding packed pixels (`0xAARRGGBB`, the memory layout of `BL_FORMAT_PRGB32` and
//! `BL_FORMAT_XRGB32`), so the read-back is a plain row copy with no channel swizzle (`BL_FORMAT_A8` takes the alpha
//! of each pixel). Shaders pack the pixel themselves. Everything is allocated up front, so reading back never allocates.
struct BLD3D12RenderTarget {
  BLD3D12Device* device = nullptr;
  //! DEFAULT heap texture, always left in the `UNORDERED_ACCESS` state outside of a read-back.
  Microsoft::WRL::ComPtr<ID3D12Resource> texture;
  //! READBACK heap buffer large enough for `row_pitch * height` bytes.
  Microsoft::WRL::ComPtr<ID3D12Resource> readback;
  //! UPLOAD heap buffer of the same size as `readback`, stages the pixels of `bl_d3d12_render_target_upload_raw()`.
  Microsoft::WRL::ComPtr<ID3D12Resource> upload;
  //! Shader visible heap with a single UAV descriptor of `texture` (descriptor 0).
  Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> uav_heap;
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> command_list;
  uint32_t width = 0;
  uint32_t height = 0;
  BLFormat format = BL_FORMAT_NONE;
  //! Row pitch of the read-back buffer, aligned to `D3D12_TEXTURE_DATA_PITCH_ALIGNMENT`.
  uint32_t row_pitch = 0;

  BLD3D12RenderTarget() noexcept = default;
  BL_NONCOPYABLE(BLD3D12RenderTarget)

  ~BLD3D12RenderTarget() noexcept { reset(); }

  //! Waits for the GPU (if the device is still alive) and releases everything.
  void reset() noexcept;
};

//! Creates a `width x height` target for `format` (`BL_FORMAT_PRGB32`, `BL_FORMAT_XRGB32` or `BL_FORMAT_A8`). The
//! device must outlive `self`.
//!
//! The texture always has 32-bit pixels. The pixels of an A8 target (Task 6.19) are converted when they are uploaded
//! and read back, only the alpha of the texture is meaningful then.
BL_HIDDEN BLResult bl_d3d12_render_target_init(BLD3D12RenderTarget* self, BLD3D12Device* device, uint32_t width, uint32_t height, BLFormat format) noexcept;

//! Copies the target into `image` and blocks until done. The image must match the target's size and format. The image
//! is made mutable first, so a shared image is detached (copy-on-write) like any other writer would do.
BL_HIDDEN BLResult bl_d3d12_render_target_read_back(BLD3D12RenderTarget* self, BLImageCore* image) noexcept;

//! Copies the target into the `width x height` pixels of the target's format at `pixels` (rows `stride` bytes apart)
//! and blocks until done. Unlike `bl_d3d12_render_target_read_back()` it doesn't touch image objects, so a rendering
//! context that holds the image as a writer can use it without triggering copy-on-write.
BL_HIDDEN BLResult bl_d3d12_render_target_read_back_raw(BLD3D12RenderTarget* self, void* pixels, intptr_t stride) noexcept;

//! Copies the `w x h` pixels at `x, y` of the target into `pixels` (rows `stride` bytes apart) and blocks until done.
//! The rect must lie inside the target (`BL_ERROR_INVALID_VALUE`). Used by `bl_d3d12_surface_read_rect()` (Task 6.16).
BL_HIDDEN BLResult bl_d3d12_render_target_read_back_rect(BLD3D12RenderTarget* self, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* pixels, intptr_t stride) noexcept;

//! Copies `width x height` pixels of the target's format at `pixels` (rows `stride` bytes apart) into the target and
//! blocks until done.
BL_HIDDEN BLResult bl_d3d12_render_target_upload_raw(BLD3D12RenderTarget* self, const void* pixels, intptr_t stride) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12READBACK_P_H_INCLUDED
