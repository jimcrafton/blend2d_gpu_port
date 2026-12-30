// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12readback_p.h>

#include <string.h>

using Microsoft::WRL::ComPtr;

namespace bl::D3D12Engine {

// bl::D3D12Engine - RenderTarget - Utilities
// ==========================================

static constexpr uint32_t kMaxTextureSize = 16384; // D3D12 2D texture dimension limit.

static BLResult result_from_hresult(HRESULT hr) noexcept {
  if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET || hr == DXGI_ERROR_DEVICE_HUNG)
    return bl_make_error(BL_ERROR_NO_DEVICE);
  return bl_make_error(hr == E_OUTOFMEMORY ? BL_ERROR_OUT_OF_MEMORY : BL_ERROR_INVALID_STATE);
}

static D3D12_RESOURCE_BARRIER transition_barrier(ID3D12Resource* resource, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) noexcept {
  D3D12_RESOURCE_BARRIER barrier {};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = resource;
  barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
  barrier.Transition.StateBefore = before;
  barrier.Transition.StateAfter = after;
  return barrier;
}

} // {bl::D3D12Engine}

// bl::D3D12Engine - RenderTarget - Init & Reset
// =============================================

void BLD3D12RenderTarget::reset() noexcept {
  // The GPU may still be using the resources, wait while the device is alive.
  if (device && device->fence && device->command_queue)
    bl_d3d12_device_wait_idle(device);

  command_list.Reset();
  allocator.Reset();
  uav_heap.Reset();
  upload.Reset();
  readback.Reset();
  texture.Reset();

  device = nullptr;
  width = 0;
  height = 0;
  format = BL_FORMAT_NONE;
  row_pitch = 0;
}

BLResult bl_d3d12_render_target_init(BLD3D12RenderTarget* self, BLD3D12Device* device, uint32_t width, uint32_t height, BLFormat format) noexcept {
  using namespace bl::D3D12Engine;

  self->reset();

  if (!device || !device->device)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (width == 0 || height == 0 || width > kMaxTextureSize || height > kMaxTextureSize)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (format != BL_FORMAT_PRGB32 && format != BL_FORMAT_XRGB32 && format != BL_FORMAT_A8)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  ID3D12Device* d3d = device->device.Get();
  self->device = device;
  self->width = width;
  self->height = height;
  self->format = format;
  self->row_pitch = (width * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);

  HRESULT hr;

  D3D12_HEAP_PROPERTIES default_heap {};
  default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;

  D3D12_RESOURCE_DESC tex_desc {};
  tex_desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
  tex_desc.Width = width;
  tex_desc.Height = height;
  tex_desc.DepthOrArraySize = 1;
  tex_desc.MipLevels = 1;
  tex_desc.Format = DXGI_FORMAT_R32_UINT;
  tex_desc.SampleDesc.Count = 1;
  tex_desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
  tex_desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

  hr = d3d->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &tex_desc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&self->texture));
  if (FAILED(hr)) {
    self->reset();
    return result_from_hresult(hr);
  }

  D3D12_HEAP_PROPERTIES readback_heap {};
  readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

  D3D12_RESOURCE_DESC buf_desc {};
  buf_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  buf_desc.Width = uint64_t(self->row_pitch) * height;
  buf_desc.Height = 1;
  buf_desc.DepthOrArraySize = 1;
  buf_desc.MipLevels = 1;
  buf_desc.SampleDesc.Count = 1;
  buf_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

  hr = d3d->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &buf_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&self->readback));

  if (SUCCEEDED(hr)) {
    D3D12_HEAP_PROPERTIES upload_heap {};
    upload_heap.Type = D3D12_HEAP_TYPE_UPLOAD;
    hr = d3d->CreateCommittedResource(&upload_heap, D3D12_HEAP_FLAG_NONE, &buf_desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&self->upload));
  }

  if (SUCCEEDED(hr)) {
    D3D12_DESCRIPTOR_HEAP_DESC heap_desc {};
    heap_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap_desc.NumDescriptors = 1;
    heap_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    hr = d3d->CreateDescriptorHeap(&heap_desc, IID_PPV_ARGS(&self->uav_heap));
  }

  if (SUCCEEDED(hr))
    hr = d3d->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&self->allocator));

  if (SUCCEEDED(hr))
    hr = d3d->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, self->allocator.Get(), nullptr, IID_PPV_ARGS(&self->command_list));

  if (SUCCEEDED(hr))
    hr = self->command_list->Close(); // Lists are created open, read-back resets it on use.

  if (FAILED(hr)) {
    self->reset();
    return result_from_hresult(hr);
  }

  D3D12_UNORDERED_ACCESS_VIEW_DESC uav_desc {};
  uav_desc.Format = DXGI_FORMAT_R32_UINT;
  uav_desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
  d3d->CreateUnorderedAccessView(self->texture.Get(), nullptr, &uav_desc, self->uav_heap->GetCPUDescriptorHandleForHeapStart());
  return BL_SUCCESS;
}

// bl::D3D12Engine - RenderTarget - Read Back
// ==========================================

BLResult bl_d3d12_render_target_read_back(BLD3D12RenderTarget* self, BLImageCore* image) noexcept {
  using namespace bl::D3D12Engine;

  if (!self->device || !self->texture || !image)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLImageData probe;
  BL_PROPAGATE(bl_image_get_data(image, &probe));
  if (uint32_t(probe.size.w) != self->width || uint32_t(probe.size.h) != self->height || probe.format != uint32_t(self->format))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLImageData data;
  BL_PROPAGATE(bl_image_make_mutable(image, &data));
  return bl_d3d12_render_target_read_back_raw(self, data.pixel_data, data.stride);
}

BLResult bl_d3d12_render_target_read_back_raw(BLD3D12RenderTarget* self, void* pixels, intptr_t stride) noexcept {
  return bl_d3d12_render_target_read_back_rect(self, 0, 0, self->width, self->height, pixels, stride);
}

BLResult bl_d3d12_render_target_read_back_rect(BLD3D12RenderTarget* self, uint32_t x, uint32_t y, uint32_t w, uint32_t h, void* pixels, intptr_t stride) noexcept {
  using namespace bl::D3D12Engine;

  if (!self->device || !self->texture || !pixels)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (w == 0 || h == 0 || x > self->width || y > self->height || w > self->width - x || h > self->height - y)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // A narrower rect uses a smaller pitch, so it always fits the read-back buffer (`row_pitch * height` bytes).
  const uint32_t pitch = (w * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);

  // The previous read-back always waits for completion, so the allocator is idle and can be reset.
  if (FAILED(self->allocator->Reset()) || FAILED(self->command_list->Reset(self->allocator.Get(), nullptr)))
    return bl_make_error(BL_ERROR_INVALID_STATE);

  D3D12_RESOURCE_BARRIER to_copy = transition_barrier(self->texture.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
  self->command_list->ResourceBarrier(1, &to_copy);

  D3D12_TEXTURE_COPY_LOCATION dst {};
  dst.pResource = self->readback.Get();
  dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  dst.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_UINT;
  dst.PlacedFootprint.Footprint.Width = w;
  dst.PlacedFootprint.Footprint.Height = h;
  dst.PlacedFootprint.Footprint.Depth = 1;
  dst.PlacedFootprint.Footprint.RowPitch = pitch;

  D3D12_TEXTURE_COPY_LOCATION src {};
  src.pResource = self->texture.Get();
  src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  src.SubresourceIndex = 0;

  D3D12_BOX box { x, y, 0u, x + w, y + h, 1u };
  self->command_list->CopyTextureRegion(&dst, 0, 0, 0, &src, &box);

  D3D12_RESOURCE_BARRIER to_uav = transition_barrier(self->texture.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  self->command_list->ResourceBarrier(1, &to_uav);

  if (FAILED(self->command_list->Close()))
    return bl_make_error(BL_ERROR_INVALID_STATE);

  ID3D12CommandList* lists[] = { self->command_list.Get() };
  self->device->command_queue->ExecuteCommandLists(1, lists);
  BL_PROPAGATE(bl_d3d12_device_wait_idle(self->device));

  void* mapped = nullptr;
  D3D12_RANGE read_range { 0, size_t(pitch) * h };
  HRESULT hr = self->readback->Map(0, &read_range, &mapped);
  if (FAILED(hr))
    return result_from_hresult(hr);

  const uint8_t* src_row = static_cast<const uint8_t*>(mapped);
  uint8_t* dst_row = static_cast<uint8_t*>(pixels);
  size_t row_bytes = size_t(w) * 4u;
  bool is_a8 = self->format == BL_FORMAT_A8;

  for (uint32_t row = 0; row < h; row++) {
    if (is_a8) {
      // Only the alpha of the 32-bit pixels is used (Task 6.19).
      const uint32_t* src32 = reinterpret_cast<const uint32_t*>(src_row);
      for (uint32_t i = 0; i < w; i++)
        dst_row[i] = uint8_t(src32[i] >> 24);
    }
    else {
      memcpy(dst_row, src_row, row_bytes);
    }
    src_row += pitch;
    dst_row += stride;
  }

  D3D12_RANGE no_write { 0, 0 };
  self->readback->Unmap(0, &no_write);
  return BL_SUCCESS;
}

// bl::D3D12Engine - RenderTarget - Upload
// =======================================

BLResult bl_d3d12_render_target_upload_raw(BLD3D12RenderTarget* self, const void* pixels, intptr_t stride) noexcept {
  using namespace bl::D3D12Engine;

  if (!self->device || !self->texture || !self->upload || !pixels)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // Stage the pixels. The previous upload / read-back always waits for completion, so the buffer is idle.
  void* mapped = nullptr;
  D3D12_RANGE no_read { 0, 0 };
  HRESULT hr = self->upload->Map(0, &no_read, &mapped);
  if (FAILED(hr))
    return result_from_hresult(hr);

  const uint8_t* src_row = static_cast<const uint8_t*>(pixels);
  uint8_t* dst_row = static_cast<uint8_t*>(mapped);
  size_t row_bytes = size_t(self->width) * 4u;
  bool is_a8 = self->format == BL_FORMAT_A8;

  for (uint32_t y = 0; y < self->height; y++) {
    if (is_a8) {
      // Premultiplied white, like an A8 source (Task 6.15).
      uint32_t* dst32 = reinterpret_cast<uint32_t*>(dst_row);
      for (uint32_t i = 0; i < self->width; i++)
        dst32[i] = uint32_t(src_row[i]) * 0x01010101u;
    }
    else {
      memcpy(dst_row, src_row, row_bytes);
    }
    src_row += stride;
    dst_row += self->row_pitch;
  }

  D3D12_RANGE written { 0, size_t(self->row_pitch) * self->height };
  self->upload->Unmap(0, &written);

  if (FAILED(self->allocator->Reset()) || FAILED(self->command_list->Reset(self->allocator.Get(), nullptr)))
    return bl_make_error(BL_ERROR_INVALID_STATE);

  D3D12_RESOURCE_BARRIER to_copy = transition_barrier(self->texture.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
  self->command_list->ResourceBarrier(1, &to_copy);

  D3D12_TEXTURE_COPY_LOCATION dst {};
  dst.pResource = self->texture.Get();
  dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  dst.SubresourceIndex = 0;

  D3D12_TEXTURE_COPY_LOCATION src {};
  src.pResource = self->upload.Get();
  src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  src.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_UINT;
  src.PlacedFootprint.Footprint.Width = self->width;
  src.PlacedFootprint.Footprint.Height = self->height;
  src.PlacedFootprint.Footprint.Depth = 1;
  src.PlacedFootprint.Footprint.RowPitch = self->row_pitch;

  self->command_list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);

  D3D12_RESOURCE_BARRIER to_uav = transition_barrier(self->texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  self->command_list->ResourceBarrier(1, &to_uav);

  if (FAILED(self->command_list->Close()))
    return bl_make_error(BL_ERROR_INVALID_STATE);

  ID3D12CommandList* lists[] = { self->command_list.Get() };
  self->device->command_queue->ExecuteCommandLists(1, lists);
  return bl_d3d12_device_wait_idle(self->device);
}

#endif // BL_BUILD_OPT_GPU_D3D12
