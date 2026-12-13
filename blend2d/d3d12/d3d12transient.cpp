// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12transient_p.h>

using Microsoft::WRL::ComPtr;

namespace bl::D3D12Engine {

// bl::D3D12Engine - Transient - Ring
// ==================================

static BLResult ring_create(BLD3D12TransientRing* ring, BLD3D12Device* device, D3D12_HEAP_TYPE heap_type, uint64_t size) noexcept {
  D3D12_HEAP_PROPERTIES heap {};
  heap.Type = heap_type;

  D3D12_RESOURCE_DESC desc {};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = size;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.Format = DXGI_FORMAT_UNKNOWN;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

  const bool is_upload = heap_type == D3D12_HEAP_TYPE_UPLOAD;
  D3D12_RESOURCE_STATES initial_state = D3D12_RESOURCE_STATE_GENERIC_READ;
  if (!is_upload) {
    desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    initial_state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  }

  HRESULT hr = device->device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initial_state, nullptr, IID_PPV_ARGS(&ring->resource));
  if (FAILED(hr))
    return hr == E_OUTOFMEMORY ? bl_make_error(BL_ERROR_OUT_OF_MEMORY) : bl_make_error(BL_ERROR_INVALID_STATE);

  if (is_upload) {
    // Persistently mapped, the CPU never reads from it (empty read range).
    D3D12_RANGE no_read {0, 0};
    void* mapped = nullptr;
    if (FAILED(ring->resource->Map(0, &no_read, &mapped)))
      return bl_make_error(BL_ERROR_OUT_OF_MEMORY);
    ring->mapped = static_cast<uint8_t*>(mapped);
  }

  ring->device = device;
  ring->gpu_base = ring->resource->GetGPUVirtualAddress();
  ring->size = size;
  return BL_SUCCESS;
}

static void ring_destroy(BLD3D12TransientRing* ring) noexcept {
  if (ring->resource && ring->mapped)
    ring->resource->Unmap(0, nullptr);

  ring->resource.Reset();
  ring->mapped = nullptr;
  ring->device = nullptr;
  ring->gpu_base = 0;
  ring->size = 0;
  ring->head = 0;
  ring->used = 0;
  ring->frame_bytes = 0;
  ring->frame_first = 0;
  ring->frame_count = 0;
}

// Retires all frames the GPU has finished with.
static void ring_reclaim(BLD3D12TransientRing* ring) noexcept {
  const uint64_t completed = ring->device->fence->GetCompletedValue();

  while (ring->frame_count && ring->frames[ring->frame_first].fence_value <= completed) {
    ring->used -= ring->frames[ring->frame_first].bytes;
    ring->frame_first = (ring->frame_first + 1) % BLD3D12TransientRing::kMaxFrames;
    ring->frame_count--;
  }

  // Nothing is in flight - restart from the beginning to avoid a needless wrap.
  if (!ring->used)
    ring->head = 0;
}

// Blocks until the oldest in-flight frame is retired, returns false if there is no such frame.
static bool ring_release_oldest(BLD3D12TransientRing* ring) noexcept {
  if (!ring->frame_count)
    return false;

  if (bl_d3d12_device_wait_value(ring->device, ring->frames[ring->frame_first].fence_value) != BL_SUCCESS)
    return false;

  ring_reclaim(ring);
  return true;
}

static BLResult ring_alloc(BLD3D12TransientRing* ring, BLD3D12TransientBlock* out, uint64_t size, uint32_t alignment) noexcept {
  if (!ring->resource)
    return bl_make_error(BL_ERROR_NOT_INITIALIZED);

  if (!alignment)
    alignment = BL_D3D12_TRANSIENT_DEFAULT_ALIGNMENT;

  if (!size || (alignment & (alignment - 1u)) != 0)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // Padding makes the block fit the alignment; a block never straddles the end of the ring.
  if (size > ring->size)
    return bl_make_error(BL_ERROR_OUT_OF_MEMORY);

  for (;;) {
    uint64_t offset = (ring->head + alignment - 1u) & ~uint64_t(alignment - 1u);
    uint64_t padding;

    if (offset + size > ring->size) {
      offset = 0;
      padding = ring->size - ring->head;
    }
    else {
      padding = offset - ring->head;
    }

    const uint64_t needed = padding + size;
    if (ring->size - ring->used >= needed) {
      ring->head = offset + size;
      ring->used += needed;
      ring->frame_bytes += needed;

      out->offset = offset;
      out->gpu_address = ring->gpu_base + offset;
      out->cpu_ptr = ring->mapped ? ring->mapped + offset : nullptr;
      out->size = size;
      return BL_SUCCESS;
    }

    // Out of space - retire the oldest frame and retry. Everything left belongs to the current frame.
    if (!ring_release_oldest(ring))
      return bl_make_error(BL_ERROR_OUT_OF_MEMORY);
  }
}

static BLResult ring_end_frame(BLD3D12TransientRing* ring, uint64_t fence_value) noexcept {
  if (!ring->frame_bytes)
    return BL_SUCCESS;

  if (ring->frame_count == BLD3D12TransientRing::kMaxFrames && !ring_release_oldest(ring))
    return bl_make_error(BL_ERROR_INVALID_STATE);

  const uint32_t index = (ring->frame_first + ring->frame_count) % BLD3D12TransientRing::kMaxFrames;
  ring->frames[index].fence_value = fence_value;
  ring->frames[index].bytes = ring->frame_bytes;
  ring->frame_count++;
  ring->frame_bytes = 0;
  return BL_SUCCESS;
}

} // {bl::D3D12Engine}

// bl::D3D12Engine - Transient - API
// =================================

void BLD3D12TransientMemory::reset() noexcept {
  // The GPU may still be reading from the buffers, wait while the device is alive.
  BLD3D12Device* device = upload.device ? upload.device : scratch.device;
  if (device)
    bl_d3d12_device_wait_idle(device);

  bl::D3D12Engine::ring_destroy(&upload);
  bl::D3D12Engine::ring_destroy(&scratch);
}

BLResult bl_d3d12_transient_init(BLD3D12TransientMemory* self, BLD3D12Device* device, uint64_t upload_size, uint64_t scratch_size) noexcept {
  self->reset();

  if (!device || !device->device)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  if (!upload_size)
    upload_size = BL_D3D12_TRANSIENT_DEFAULT_SIZE;
  if (!scratch_size)
    scratch_size = BL_D3D12_TRANSIENT_DEFAULT_SIZE;

  BLResult result = bl::D3D12Engine::ring_create(&self->upload, device, D3D12_HEAP_TYPE_UPLOAD, upload_size);
  if (result == BL_SUCCESS)
    result = bl::D3D12Engine::ring_create(&self->scratch, device, D3D12_HEAP_TYPE_DEFAULT, scratch_size);

  if (result != BL_SUCCESS)
    self->reset();
  return result;
}

BLResult bl_d3d12_transient_alloc_upload(BLD3D12TransientMemory* self, BLD3D12TransientBlock* out, uint64_t size, uint32_t alignment) noexcept {
  return bl::D3D12Engine::ring_alloc(&self->upload, out, size, alignment);
}

BLResult bl_d3d12_transient_alloc_scratch(BLD3D12TransientMemory* self, BLD3D12TransientBlock* out, uint64_t size, uint32_t alignment) noexcept {
  return bl::D3D12Engine::ring_alloc(&self->scratch, out, size, alignment);
}

BLResult bl_d3d12_transient_end_frame(BLD3D12TransientMemory* self, uint64_t* fence_value_out) noexcept {
  BLD3D12Device* device = self->upload.device;
  if (!device)
    return bl_make_error(BL_ERROR_NOT_INITIALIZED);

  uint64_t value;
  BL_PROPAGATE(bl_d3d12_device_signal(device, &value));
  BL_PROPAGATE(bl::D3D12Engine::ring_end_frame(&self->upload, value));
  BL_PROPAGATE(bl::D3D12Engine::ring_end_frame(&self->scratch, value));

  if (fence_value_out)
    *fence_value_out = value;
  return BL_SUCCESS;
}

#endif // BL_BUILD_OPT_GPU_D3D12
