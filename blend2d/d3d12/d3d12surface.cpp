// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12context_p.h>
#include <blend2d/d3d12/d3d12surface_p.h>

#include <string.h>

using Microsoft::WRL::ComPtr;

namespace bl::D3D12Engine {

// bl::D3D12Engine - Surface - Utilities
// =====================================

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

static BL_INLINE BLD3D12SurfaceImpl* surface_of(const BLD3D12SurfaceCore* core) noexcept {
  return static_cast<BLD3D12SurfaceImpl*>(core->impl);
}

//! Upload ring alignment required for the source of a texture copy.
static constexpr uint32_t kTexturePlacementAlignment = D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;

// bl::D3D12Engine - Surface - Batches
// ===================================
//
// Draw calls are recorded into one command list (a batch) and executed without waiting for the GPU. Consecutive draws
// are ordered by the UAV barriers the passes end with, and every draw takes its own scratch memory, because the ring
// keeps everything of a batch alive until the batch has completed. A batch is submitted by `flush()`, when it holds
// `BL_D3D12_CONTEXT_MAX_BATCH_DRAWS` draws, or when the transient memory is exhausted. Counter overflows can only be
// detected once the GPU has finished, so they are reported by the next `flush()`.

static BL_INLINE bool slot_has_work(const BLD3D12BatchSlot* slot) noexcept {
  return slot->draw_count != 0 || slot->upload_count != 0;
}

//! Adds the timestamps of a completed, profiled batch with `count` draws to `s->profiler.data`.
static BLResult collect_timestamps(BLD3D12SurfaceImpl* s, BLD3D12BatchSlot* slot, uint32_t count) noexcept {
  BLD3D12Profiler& pr = s->profiler;
  if (!pr.readback)
    return BL_SUCCESS;

  const uint32_t slot_index = uint32_t(slot - s->batch);
  const SIZE_T base = SIZE_T(slot_index) * BL_D3D12_PROFILE_SLOT_STAMPS * sizeof(uint64_t);

  void* mapped = nullptr;
  D3D12_RANGE read_range { base, base + SIZE_T(BL_D3D12_PROFILE_SLOT_STAMPS) * sizeof(uint64_t) };
  HRESULT hr = pr.readback->Map(0, &read_range, &mapped);
  if (FAILED(hr))
    return result_from_hresult(hr);

  const uint64_t* t = reinterpret_cast<const uint64_t*>(static_cast<const uint8_t*>(mapped) + base);
  uint64_t flatten = 0, bin_count = 0, bin_scan = 0, bin_fill = 0, raster = 0;
  for (uint32_t i = 0; i < count; i++) {
    const uint64_t* d = t + i * BL_D3D12_PROFILE_DRAW_STAMPS;
    // Timestamps are monotonic on one queue; a reordered pair (seen with some drivers across power state changes)
    // is counted as zero rather than wrapping around.
    flatten += d[1] > d[0] ? d[1] - d[0] : 0u;
    bin_count += d[2] > d[1] ? d[2] - d[1] : 0u;
    bin_scan += d[3] > d[2] ? d[3] - d[2] : 0u;
    bin_fill += d[4] > d[3] ? d[4] - d[3] : 0u;
    raster += d[5] > d[4] ? d[5] - d[4] : 0u;
  }
  const uint64_t bin = bin_count + bin_scan + bin_fill;
  const uint64_t* b = t + BL_D3D12_PROFILE_BATCH_STAMP;
  const uint64_t batch = b[1] > b[0] ? b[1] - b[0] : 0u;

  D3D12_RANGE no_write { 0, 0 };
  pr.readback->Unmap(0, &no_write);

  BLD3D12SurfaceProfile& p = pr.data;
  p.gpu_batch_ms += double(batch) * pr.ms_per_tick;
  p.gpu_flatten_ms += double(flatten) * pr.ms_per_tick;
  p.gpu_bin_ms += double(bin) * pr.ms_per_tick;
  p.gpu_raster_ms += double(raster) * pr.ms_per_tick;
  p.gpu_bin_count_ms += double(bin_count) * pr.ms_per_tick;
  p.gpu_bin_scan_ms += double(bin_scan) * pr.ms_per_tick;
  p.gpu_bin_fill_ms += double(bin_fill) * pr.ms_per_tick;
  return BL_SUCCESS;
}

//! Waits for the batch to complete (if it was submitted) and inspects the counters of its draws. An overflow sets
//! `s->deferred_result` unless it already holds a failure.
static BLResult retire_batch(BLD3D12SurfaceImpl* s, BLD3D12BatchSlot* slot) noexcept {
  if (!slot->submitted)
    return BL_SUCCESS;

  slot->submitted = false;
  BL_PROPAGATE(bl_d3d12_device_wait_value(&s->d3d, slot->fence_value));

  const uint32_t count = slot->check_count;
  const bool profiled = slot->profiled;
  slot->draw_count = 0;
  slot->check_count = 0;
  slot->upload_count = 0;
  slot->profiled = false;

  if (profiled)
    BL_PROPAGATE(collect_timestamps(s, slot, count));

  if (count == 0)
    return BL_SUCCESS;

  void* mapped = nullptr;
  D3D12_RANGE read_range { 0, SIZE_T(count) * 2u * sizeof(uint32_t) };
  HRESULT hr = slot->check_buffer->Map(0, &read_range, &mapped);
  if (FAILED(hr))
    return result_from_hresult(hr);

  const uint32_t* counters = static_cast<const uint32_t*>(mapped);
  for (uint32_t i = 0; i < count; i++) {
    if (counters[i * 2u] > slot->draws[i].segment_capacity || counters[i * 2u + 1u] > slot->draws[i].entry_capacity) {
      if (s->deferred_result == BL_SUCCESS)
        s->deferred_result = bl_make_error(BL_ERROR_OUT_OF_MEMORY);
      if (!profiled)
        break;
    }

    if (profiled) {
      BLD3D12SurfaceProfile& p = s->profiler.data;
      p.segments_reserved += slot->draws[i].segment_capacity;
      p.segments_used += counters[i * 2u];
      p.entries_reserved += slot->draws[i].entry_capacity;
      p.entries_used += counters[i * 2u + 1u];
    }
  }

  D3D12_RANGE no_write { 0, 0 };
  slot->check_buffer->Unmap(0, &no_write);
  return BL_SUCCESS;
}

} // {bl::D3D12Engine}

BLResult bl_d3d12_surface_open_batch(BLD3D12SurfaceImpl* s) noexcept {
  using namespace bl::D3D12Engine;

  if (s->batch_open)
    return BL_SUCCESS;

  BLD3D12BatchSlot* slot = &s->batch[s->batch_current];
  BL_PROPAGATE(retire_batch(s, slot));

  if (FAILED(slot->allocator->Reset()) || FAILED(s->list->Reset(slot->allocator.Get(), nullptr)))
    return bl_make_error(BL_ERROR_INVALID_STATE);

  slot->draw_count = 0;
  slot->check_count = 0;
  slot->upload_count = 0;
  bl_d3d12_merge_discard_group(&s->merge_group);
  s->merge_group.table = BLD3D12TransientBlock{};
  bl_d3d12_image_cache_discard_group(&s->image_cache);
  bl_d3d12_image_cache_begin_batch(&s->image_cache, s->d3d.fence->GetCompletedValue());
  s->batch_open = true;
  bl_d3d12_surface_timestamp(s, BL_D3D12_PROFILE_BATCH_STAMP);
  return BL_SUCCESS;
}

bool bl_d3d12_surface_batch_has_work(const BLD3D12SurfaceImpl* s) noexcept {
  return s->batch_open && bl::D3D12Engine::slot_has_work(&s->batch[s->batch_current]);
}

BLResult bl_d3d12_surface_submit_batch(BLD3D12SurfaceImpl* s) noexcept {
  using namespace bl::D3D12Engine;

  if (!s->batch_open)
    return BL_SUCCESS;

  // Merged draws that are not recorded yet go first (Task 6.9b). If that fails they are lost, the rest of the batch
  // is still executed and the failure is returned at the end.
  const BLResult close_result = bl_d3d12_merge_close_group(s);

  s->batch_open = false;
  BLD3D12BatchSlot* slot = &s->batch[s->batch_current];
  ID3D12GraphicsCommandList* list = s->list.Get();
  const bool has_work = slot_has_work(slot);

  // The counters of all draws and groups are copied at the end, scratch memory of a batch is not reused before it
  // completed.
  if (slot->check_count) {
    ID3D12Resource* scratch = s->transient.scratch.resource.Get();
    D3D12_RESOURCE_BARRIER to_copy = transition_barrier(scratch, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list->ResourceBarrier(1, &to_copy);
    for (uint32_t i = 0; i < slot->check_count; i++) {
      const uint64_t dst = uint64_t(i) * 2u * sizeof(uint32_t);
      list->CopyBufferRegion(slot->check_buffer.Get(), dst, scratch, slot->draws[i].counter_offset, sizeof(uint32_t));
      list->CopyBufferRegion(slot->check_buffer.Get(), dst + sizeof(uint32_t), scratch, slot->draws[i].total_offset, sizeof(uint32_t));
    }
    D3D12_RESOURCE_BARRIER to_uav = transition_barrier(scratch, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list->ResourceBarrier(1, &to_uav);
  }

  // Profiling: the batch end timestamp, then the used timestamps of the slot are resolved into the read-back buffer
  // (the draws' four each and the batch pair), see `collect_timestamps()`.
  const bool profiled = s->profiler.enabled && has_work;
  if (profiled) {
    BLD3D12Profiler& pr = s->profiler;
    const uint32_t base = s->batch_current * BL_D3D12_PROFILE_SLOT_STAMPS;
    bl_d3d12_surface_timestamp(s, BL_D3D12_PROFILE_BATCH_STAMP + 1u);
    if (slot->check_count)
      list->ResolveQueryData(pr.heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, base, slot->check_count * BL_D3D12_PROFILE_DRAW_STAMPS, pr.readback.Get(), uint64_t(base) * sizeof(uint64_t));
    list->ResolveQueryData(pr.heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, base + BL_D3D12_PROFILE_BATCH_STAMP, 2u, pr.readback.Get(), uint64_t(base + BL_D3D12_PROFILE_BATCH_STAMP) * sizeof(uint64_t));

    BLD3D12SurfaceProfile& p = pr.data;
    p.batches++;
    p.draws += slot->draw_count;
    p.uploads += slot->upload_count;
    p.upload_bytes += s->transient.upload.frame_bytes;
    p.scratch_bytes += s->transient.scratch.frame_bytes;
  }

  if (FAILED(list->Close())) {
    slot->draw_count = 0;
    slot->check_count = 0;
    slot->upload_count = 0;
    return bl_make_error(BL_ERROR_INVALID_STATE);
  }

  // Memory allocated by a dropped batch (failed draws only) is tagged and retired like any other frame.
  if (has_work) {
    ID3D12CommandList* lists[] = { list };
    s->d3d.command_queue->ExecuteCommandLists(1, lists);
  }

  uint64_t fence_value = 0;
  BL_PROPAGATE(bl_d3d12_transient_end_frame(&s->transient, &fence_value));
  bl_d3d12_image_cache_end_batch(&s->image_cache, fence_value);

  if (has_work) {
    slot->fence_value = fence_value;
    slot->submitted = true;
    slot->profiled = profiled;
    s->dirty = true;
    s->batch_current = (s->batch_current + 1u) % BL_D3D12_CONTEXT_BATCH_SLOTS;
  }
  return close_result;
}

BLResult bl_d3d12_surface_drain_batches(BLD3D12SurfaceImpl* s) noexcept {
  using namespace bl::D3D12Engine;

  BLResult result = bl_d3d12_surface_submit_batch(s);

  for (uint32_t i = 0; i < BL_D3D12_CONTEXT_BATCH_SLOTS; i++) {
    BLResult r = retire_batch(s, &s->batch[i]);
    if (result == BL_SUCCESS)
      result = r;
  }

  if (result == BL_SUCCESS)
    result = s->deferred_result;
  s->deferred_result = BL_SUCCESS;
  return result;
}

// bl::D3D12Engine - Surface - Init & Reset
// ========================================

void BLD3D12SurfaceImpl::reset() noexcept {
  // Wait for the GPU first, nothing may still be using the target when it is released. The transient buffers are
  // released before the device, as they wait on its fence.
  target.reset();
  copy_buffer.Reset();
  copy_buffer_size = 0;
  transient.reset();
  list.Reset();
  for (BLD3D12BatchSlot& slot : batch) {
    slot.check_buffer.Reset();
    slot.allocator.Reset();
    slot.submitted = false;
    slot.profiled = false;
    slot.draw_count = 0;
    slot.check_count = 0;
    slot.upload_count = 0;
  }
  profiler.readback.Reset();
  profiler.heap.Reset();
  profiler.enabled = false;
  profiler.data = BLD3D12SurfaceProfile{};
  merge_group = BLD3D12MergeGroup{};
  merge_pipeline.reset();
  group_draw_limit = BL_D3D12_MERGE_MAX_DRAWS;
  glyph_cache.reset();
  image_cache.reset();
  d3d.reset();

  batch_current = 0;
  batch_open = false;
  deferred_result = BL_SUCCESS;
  dirty = false;
}

BLD3D12SurfaceImpl* bl_d3d12_surface_new() noexcept {
  void* p = HeapAlloc(GetProcessHeap(), 0, sizeof(BLD3D12SurfaceImpl));
  if (!p)
    return nullptr;
  return new(BLInternal::PlacementNew{p}) BLD3D12SurfaceImpl();
}

void bl_d3d12_surface_delete(BLD3D12SurfaceImpl* self) noexcept {
  if (!self)
    return;
  self->~BLD3D12SurfaceImpl();
  HeapFree(GetProcessHeap(), 0, self);
}

BLResult bl_d3d12_surface_init(BLD3D12SurfaceImpl* self, void* device, void* command_queue, uint32_t width, uint32_t height, BLFormat format) noexcept {
  using namespace bl::D3D12Engine;

  BLResult result;
  if (device)
    result = bl_d3d12_device_adopt(&self->d3d, device, command_queue);
  else if (command_queue)
    result = bl_make_error(BL_ERROR_INVALID_VALUE); // A queue without its device cannot be adopted.
  else
    result = bl_d3d12_device_create(&self->d3d);

  // The 128MB upload and scratch buffers are allocated up front so that creation fails cleanly when VRAM is short.
  if (result == BL_SUCCESS)
    result = bl_d3d12_transient_init(&self->transient, &self->d3d, 0, 0);

  if (result == BL_SUCCESS)
    result = bl_d3d12_render_target_init(&self->target, &self->d3d, width, height, format);

  if (result == BL_SUCCESS)
    result = bl_d3d12_merge_pipeline_init(&self->merge_pipeline, &self->d3d);

  // The glyph cache's memory (8 MB of records and the table) is allocated once here as well.
  if (result == BL_SUCCESS)
    result = bl_d3d12_glyph_cache_init(&self->glyph_cache, 0);

  // And the image cache's 64 MB of video memory.
  if (result == BL_SUCCESS)
    result = bl_d3d12_image_cache_init(&self->image_cache, &self->d3d);

  if (result == BL_SUCCESS) {
    ID3D12Device* d3d_device = self->d3d.device.Get();
    HRESULT hr = S_OK;

    D3D12_HEAP_PROPERTIES readback_heap {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    // Two counters per draw of a batch.
    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = uint64_t(BL_D3D12_CONTEXT_MAX_BATCH_DRAWS) * 2u * sizeof(uint32_t);
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    for (BLD3D12BatchSlot& slot : self->batch) {
      hr = d3d_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&slot.allocator));
      if (SUCCEEDED(hr))
        hr = d3d_device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&slot.check_buffer));
      if (FAILED(hr))
        break;
    }

    if (SUCCEEDED(hr))
      hr = d3d_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, self->batch[0].allocator.Get(), nullptr, IID_PPV_ARGS(&self->list));

    if (SUCCEEDED(hr))
      hr = self->list->Close(); // Lists are created open, a batch resets it.

    if (FAILED(hr))
      result = result_from_hresult(hr);
  }

  return result;
}

// bl::D3D12Engine - Surface - Public API Implementation
// =====================================================

BLResult bl_d3d12_surface_create_impl(BLD3D12SurfaceCore* self, const BLD3D12SurfaceCreateInfo* info) noexcept {
  if (!self || !info)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (self->impl)
    return bl_make_error(BL_ERROR_INVALID_STATE);
  if (info->flags != 0 || info->width == 0 || info->height == 0)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLD3D12SurfaceImpl* s = bl_d3d12_surface_new();
  if (!s)
    return bl_make_error(BL_ERROR_OUT_OF_MEMORY);

  BLResult result = bl_d3d12_surface_init(s, info->device, info->command_queue, info->width, info->height, BL_FORMAT_PRGB32);
  if (result != BL_SUCCESS) {
    bl_d3d12_surface_delete(s);
    return result;
  }

  self->impl = s;
  return BL_SUCCESS;
}

BLResult bl_d3d12_surface_destroy_impl(BLD3D12SurfaceCore* self) noexcept {
  using namespace bl::D3D12Engine;

  if (!self)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLD3D12SurfaceImpl* s = surface_of(self);
  if (!s)
    return BL_SUCCESS;

  // A context still draws into the surface, destroying it would leave the context with dangling objects.
  if (s->context_active)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  self->impl = nullptr;
  bl_d3d12_surface_delete(s);
  return BL_SUCCESS;
}

BLResult bl_d3d12_surface_resize_impl(BLD3D12SurfaceCore* self, uint32_t width, uint32_t height) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = self ? surface_of(self) : nullptr;
  if (!s || width == 0 || height == 0)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (s->context_active)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  if (width == s->target.width && height == s->target.height)
    return BL_SUCCESS;

  // Everything recorded so far targets the old texture. A failure of a pending draw is irrelevant now, the contents
  // are undefined after the resize anyway.
  bl_d3d12_surface_drain_batches(s);

  // The GPU is idle now; the copy buffer of the old size is created again by the next copy.
  s->copy_buffer.Reset();
  s->copy_buffer_size = 0;

  BLFormat format = s->target.format;
  BLResult result = bl_d3d12_render_target_init(&s->target, &s->d3d, width, height, format);
  s->dirty = false;
  return result;
}

BLResult bl_d3d12_surface_get_resource_impl(const BLD3D12SurfaceCore* self, void** resource_out) noexcept {
  using namespace bl::D3D12Engine;

  if (!resource_out)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  *resource_out = nullptr;

  const BLD3D12SurfaceImpl* s = self ? surface_of(self) : nullptr;
  if (!s || !s->target.texture)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  *resource_out = s->target.texture.Get();
  return BL_SUCCESS;
}

BLResult bl_d3d12_surface_upload_rect_impl(BLD3D12SurfaceCore* self, const BLRectI* rect, const BLImageCore* image) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = self ? surface_of(self) : nullptr;
  if (!s || !rect || !image)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  const int64_t sw = s->target.width;
  const int64_t sh = s->target.height;
  if (rect->w <= 0 || rect->h <= 0 || rect->x < 0 || rect->y < 0 || int64_t(rect->x) + rect->w > sw || int64_t(rect->y) + rect->h > sh)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  BLImageData data;
  BL_PROPAGATE(bl_image_get_data(image, &data));
  if ((data.format != BL_FORMAT_PRGB32 && data.format != BL_FORMAT_XRGB32) || data.size.w < rect->w || data.size.h < rect->h)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  const uint32_t w = uint32_t(rect->w);
  const uint32_t h = uint32_t(rect->h);
  const uint32_t pitch = (w * 4u + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u) & ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1u);
  const uint64_t size = uint64_t(pitch) * h;

  BL_PROPAGATE(bl_d3d12_surface_open_batch(s));

  // Merged draws recorded so far must be drawn before the upload overwrites the target (Task 6.9b).
  BL_PROPAGATE(bl_d3d12_merge_close_group(s));

  // The transient memory is held by the whole batch. When it runs out, submit what was recorded so far and allocate
  // again: the ring then waits for the oldest batch to complete.
  BLD3D12TransientBlock block {};
  BLResult result = bl_d3d12_transient_alloc_upload(&s->transient, &block, size, kTexturePlacementAlignment);
  if (result == bl_make_error(BL_ERROR_OUT_OF_MEMORY) && bl_d3d12_surface_batch_has_work(s)) {
    BL_PROPAGATE(bl_d3d12_surface_submit_batch(s));
    BL_PROPAGATE(bl_d3d12_surface_open_batch(s));
    result = bl_d3d12_transient_alloc_upload(&s->transient, &block, size, kTexturePlacementAlignment);
  }
  BL_PROPAGATE(result);

  const uint8_t* src_row = static_cast<const uint8_t*>(data.pixel_data);
  uint8_t* dst_row = static_cast<uint8_t*>(block.cpu_ptr);
  for (uint32_t y = 0; y < h; y++) {
    memcpy(dst_row, src_row, size_t(w) * 4u);
    src_row += data.stride;
    dst_row += pitch;
  }

  ID3D12GraphicsCommandList* list = s->list.Get();
  ID3D12Resource* texture = s->target.texture.Get();

  D3D12_RESOURCE_BARRIER to_copy = transition_barrier(texture, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_DEST);
  list->ResourceBarrier(1, &to_copy);

  D3D12_TEXTURE_COPY_LOCATION dst {};
  dst.pResource = texture;
  dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
  dst.SubresourceIndex = 0;

  D3D12_TEXTURE_COPY_LOCATION src {};
  src.pResource = s->transient.upload.resource.Get();
  src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
  src.PlacedFootprint.Offset = block.offset;
  src.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R32_UINT;
  src.PlacedFootprint.Footprint.Width = w;
  src.PlacedFootprint.Footprint.Height = h;
  src.PlacedFootprint.Footprint.Depth = 1;
  src.PlacedFootprint.Footprint.RowPitch = pitch;

  list->CopyTextureRegion(&dst, uint32_t(rect->x), uint32_t(rect->y), 0, &src, nullptr);

  D3D12_RESOURCE_BARRIER to_uav = transition_barrier(texture, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
  list->ResourceBarrier(1, &to_uav);

  s->batch[s->batch_current].upload_count++;
  return BL_SUCCESS;
}

// bl::D3D12Engine - Surface - Copy & Read (Task 6.16)
// ===================================================

BLResult bl_d3d12_surface_copy_to_resource_impl(BLD3D12SurfaceCore* self, void* resource, uint32_t state_before, uint32_t state_after) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = self ? surface_of(self) : nullptr;
  if (!s || !resource)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // A context records into the open batch, which this call submits.
  if (s->context_active)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  // This call doesn't wait, so nothing else would notice a removed device here: commands submitted to it are dropped.
  // Checked on every call (once per presented frame), so the caller can recreate the device and redraw.
  if (FAILED(s->d3d.device->GetDeviceRemovedReason()))
    return bl_make_error(BL_ERROR_NO_DEVICE);

  ID3D12Resource* dst_resource = static_cast<ID3D12Resource*>(resource);
  const D3D12_RESOURCE_DESC desc = dst_resource->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || desc.SampleDesc.Count != 1u ||
      desc.Width != s->target.width || desc.Height != s->target.height ||
      (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_B8G8R8A8_TYPELESS))
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // The destination must belong to the surface's device (commands can't reference another device's resources).
  ComPtr<ID3D12Device> dst_device;
  if (FAILED(dst_resource->GetDevice(IID_PPV_ARGS(&dst_device))) || dst_device.Get() != s->d3d.device.Get())
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  const uint32_t w = s->target.width;
  const uint32_t h = s->target.height;
  const uint32_t pitch = s->target.row_pitch;
  const uint64_t size = uint64_t(pitch) * h;

  // Created once per target size, like the target itself (not on every frame).
  if (!s->copy_buffer || s->copy_buffer_size < size) {
    s->copy_buffer.Reset();
    s->copy_buffer_size = 0;

    D3D12_HEAP_PROPERTIES default_heap {};
    default_heap.Type = D3D12_HEAP_TYPE_DEFAULT;

    D3D12_RESOURCE_DESC buf_desc {};
    buf_desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    buf_desc.Width = size;
    buf_desc.Height = 1;
    buf_desc.DepthOrArraySize = 1;
    buf_desc.MipLevels = 1;
    buf_desc.SampleDesc.Count = 1;
    buf_desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    HRESULT hr = s->d3d.device->CreateCommittedResource(&default_heap, D3D12_HEAP_FLAG_NONE, &buf_desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&s->copy_buffer));
    if (FAILED(hr))
      return result_from_hresult(hr);
    s->copy_buffer_size = size;
  }

  BL_PROPAGATE(bl_d3d12_surface_open_batch(s));

  // Merged draws recorded so far must be drawn before the target is copied (Task 6.9b).
  BL_PROPAGATE(bl_d3d12_merge_close_group(s));

  ID3D12GraphicsCommandList* list = s->list.Get();
  ID3D12Resource* texture = s->target.texture.Get();
  ID3D12Resource* buffer = s->copy_buffer.Get();
  const D3D12_RESOURCE_STATES dst_before = D3D12_RESOURCE_STATES(state_before);
  const D3D12_RESOURCE_STATES dst_after = D3D12_RESOURCE_STATES(state_after);

  D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint {};
  footprint.Offset = 0;
  footprint.Footprint.Format = DXGI_FORMAT_R32_UINT;
  footprint.Footprint.Width = w;
  footprint.Footprint.Height = h;
  footprint.Footprint.Depth = 1;
  footprint.Footprint.RowPitch = pitch;

  // Target -> buffer.
  {
    D3D12_RESOURCE_BARRIER barriers[2] = {
      transition_barrier(texture, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE),
      transition_barrier(buffer, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST)
    };
    list->ResourceBarrier(2, barriers);

    D3D12_TEXTURE_COPY_LOCATION dst {};
    dst.pResource = buffer;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dst.PlacedFootprint = footprint;

    D3D12_TEXTURE_COPY_LOCATION src {};
    src.pResource = texture;
    src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    src.SubresourceIndex = 0;

    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  }

  // Buffer -> destination: the same rows, read as the destination's format (both are 4 bytes per pixel in memory
  // order B, G, R, A).
  {
    D3D12_RESOURCE_BARRIER barriers[3];
    uint32_t count = 0;
    barriers[count++] = transition_barrier(texture, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    barriers[count++] = transition_barrier(buffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (dst_before != D3D12_RESOURCE_STATE_COPY_DEST)
      barriers[count++] = transition_barrier(dst_resource, dst_before, D3D12_RESOURCE_STATE_COPY_DEST);
    list->ResourceBarrier(count, barriers);

    D3D12_TEXTURE_COPY_LOCATION dst {};
    dst.pResource = dst_resource;
    dst.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dst.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION src {};
    src.pResource = buffer;
    src.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    src.PlacedFootprint = footprint;
    src.PlacedFootprint.Footprint.Format = desc.Format;

    list->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
  }

  {
    D3D12_RESOURCE_BARRIER barriers[2];
    uint32_t count = 0;
    barriers[count++] = transition_barrier(buffer, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    if (dst_after != D3D12_RESOURCE_STATE_COPY_DEST)
      barriers[count++] = transition_barrier(dst_resource, D3D12_RESOURCE_STATE_COPY_DEST, dst_after);
    list->ResourceBarrier(count, barriers);
  }

  // Counted as an upload, so the batch executes even when it holds no draws.
  s->batch[s->batch_current].upload_count++;
  return bl_d3d12_surface_submit_batch(s);
}

BLResult bl_d3d12_surface_read_rect_impl(BLD3D12SurfaceCore* self, const BLRectI* rect, BLImageCore* image) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = self ? surface_of(self) : nullptr;
  if (!s || !image)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // Reading would submit the batch a context is recording into.
  if (s->context_active)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  const int64_t sw = s->target.width;
  const int64_t sh = s->target.height;
  BLRectI r = rect ? *rect : BLRectI(0, 0, int(sw), int(sh));
  if (r.w <= 0 || r.h <= 0 || r.x < 0 || r.y < 0 || int64_t(r.x) + r.w > sw || int64_t(r.y) + r.h > sh)
    return bl_make_error(BL_ERROR_INVALID_VALUE);

  // Everything recorded so far must have reached the target. The batches are retired without taking the deferred
  // result: a counter overflow is still reported by the next `flush()`, as without this call.
  BLResult result = bl_d3d12_surface_submit_batch(s);
  for (uint32_t i = 0; i < BL_D3D12_CONTEXT_BATCH_SLOTS; i++) {
    BLResult r_retire = retire_batch(s, &s->batch[i]);
    if (result == BL_SUCCESS)
      result = r_retire;
  }
  BL_PROPAGATE(result);

  // The image is reused when it already has the size and format, so repeated snapshots don't allocate.
  BLImageData data;
  BL_PROPAGATE(bl_image_get_data(image, &data));
  if (data.size.w != r.w || data.size.h != r.h || data.format != BL_FORMAT_PRGB32)
    BL_PROPAGATE(bl_image_create(image, r.w, r.h, BL_FORMAT_PRGB32));
  BL_PROPAGATE(bl_image_make_mutable(image, &data));

  return bl_d3d12_render_target_read_back_rect(&s->target, uint32_t(r.x), uint32_t(r.y), uint32_t(r.w), uint32_t(r.h), data.pixel_data, data.stride);
}

// bl::D3D12Engine - Surface - Profiling (debug interface, see d3d12profile_p.h)
// ============================================================================

BLResult bl_d3d12_surface_set_profiling_impl(BLD3D12SurfaceCore* self, bool enabled) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = self ? surface_of(self) : nullptr;
  if (!s)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (s->context_active)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  // Nothing recorded before the switch may be collected after it: finish all batches first. A failure they found stays
  // pending for the next `flush()`.
  BLResult pending = bl_d3d12_surface_drain_batches(s);
  if (s->deferred_result == BL_SUCCESS)
    s->deferred_result = pending;

  BLD3D12Profiler& pr = s->profiler;
  pr.data = BLD3D12SurfaceProfile{};
  pr.enabled = false;
  s->glyph_cache.stats = BLD3D12GlyphCacheStats{};
  s->image_cache.stats = BLD3D12ImageCacheStats{};
  if (!enabled)
    return BL_SUCCESS;

  if (!pr.heap) {
    // Creation of the query heap and its read-back buffer happens once, outside of any rendering.
    uint64_t frequency = 0;
    if (FAILED(s->d3d.command_queue->GetTimestampFrequency(&frequency)) || frequency == 0)
      return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

    ID3D12Device* device = s->d3d.device.Get();
    const uint32_t stamps = BL_D3D12_CONTEXT_BATCH_SLOTS * BL_D3D12_PROFILE_SLOT_STAMPS;

    D3D12_QUERY_HEAP_DESC heap_desc {};
    heap_desc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
    heap_desc.Count = stamps;

    D3D12_HEAP_PROPERTIES readback_heap {};
    readback_heap.Type = D3D12_HEAP_TYPE_READBACK;

    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = uint64_t(stamps) * sizeof(uint64_t);
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    HRESULT hr = device->CreateQueryHeap(&heap_desc, IID_PPV_ARGS(&pr.heap));
    if (SUCCEEDED(hr))
      hr = device->CreateCommittedResource(&readback_heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&pr.readback));
    if (FAILED(hr)) {
      pr.heap.Reset();
      pr.readback.Reset();
      return result_from_hresult(hr);
    }
    pr.ms_per_tick = 1000.0 / double(frequency);
  }

  pr.enabled = true;
  return BL_SUCCESS;
}

BLResult bl_d3d12_surface_get_profile_impl(BLD3D12SurfaceCore* self, BLD3D12SurfaceProfile* out, bool reset) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = self ? surface_of(self) : nullptr;
  if (!s || !out)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (s->context_active || !s->profiler.enabled)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  // Collect every submitted batch (an open batch only exists after an upload without a context, submit it too). The
  // overflow check keeps its result in `deferred_result` for the next `flush()`.
  BL_PROPAGATE(bl_d3d12_surface_submit_batch(s));
  for (uint32_t i = 0; i < BL_D3D12_CONTEXT_BATCH_SLOTS; i++)
    BL_PROPAGATE(retire_batch(s, &s->batch[i]));

  *out = s->profiler.data;
  const BLD3D12GlyphCacheStats& gs = s->glyph_cache.stats;
  out->glyph_hits = gs.hits;
  out->glyph_misses = gs.misses;
  out->glyph_cache_clears = gs.clears;
  out->glyph_uncached_runs = gs.uncached_runs;
  const BLD3D12ImageCacheStats& is = s->image_cache.stats;
  out->image_hits = is.hits;
  out->image_misses = is.misses;
  out->image_inserts = is.inserts;
  out->image_cache_clears = is.clears;
  out->image_verify_failures = is.verify_failures;

  if (reset) {
    s->profiler.data = BLD3D12SurfaceProfile{};
    s->glyph_cache.stats = BLD3D12GlyphCacheStats{};
    s->image_cache.stats = BLD3D12ImageCacheStats{};
  }
  return BL_SUCCESS;
}

BLResult bl_d3d12_surface_set_group_draw_limit_impl(BLD3D12SurfaceCore* self, uint32_t limit) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = self ? surface_of(self) : nullptr;
  if (!s)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (s->context_active)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  // Like the profiling switch: finish everything recorded before, a failure stays pending for the next `flush()`.
  BLResult pending = bl_d3d12_surface_drain_batches(s);
  if (s->deferred_result == BL_SUCCESS)
    s->deferred_result = pending;

  s->group_draw_limit = (limit == 0u || limit > BL_D3D12_MERGE_MAX_DRAWS) ? BL_D3D12_MERGE_MAX_DRAWS : limit;
  return BL_SUCCESS;
}

BL_API_IMPL BLResult bl_d3d12_surface_set_group_draw_limit(BLD3D12SurfaceCore* surface, uint32_t limit) noexcept {
  return bl_d3d12_surface_set_group_draw_limit_impl(surface, limit);
}

BLResult bl_d3d12_surface_set_glyph_cache_limit_impl(BLD3D12SurfaceCore* self, uint32_t record_limit, uint32_t entry_limit) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = self ? surface_of(self) : nullptr;
  if (!s)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (s->context_active)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  // Batches still in flight only hold copies of cached records (in the upload ring), clearing the cache is safe; wait
  // anyway, like the other switches, so a test starts from an idle surface.
  BLResult pending = bl_d3d12_surface_drain_batches(s);
  if (s->deferred_result == BL_SUCCESS)
    s->deferred_result = pending;

  bl_d3d12_glyph_cache_set_limit(&s->glyph_cache, record_limit, entry_limit);
  return BL_SUCCESS;
}

BL_API_IMPL BLResult bl_d3d12_surface_set_glyph_cache_limit(BLD3D12SurfaceCore* surface, uint32_t record_limit, uint32_t entry_limit) noexcept {
  return bl_d3d12_surface_set_glyph_cache_limit_impl(surface, record_limit, entry_limit);
}

BLResult bl_d3d12_surface_set_image_cache_limit_impl(BLD3D12SurfaceCore* self, uint64_t byte_limit, uint32_t entry_limit) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = self ? surface_of(self) : nullptr;
  if (!s)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (s->context_active)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  // The batches in flight may read the cache: it's cleared only once the GPU is done with them.
  BLResult pending = bl_d3d12_surface_drain_batches(s);
  if (s->deferred_result == BL_SUCCESS)
    s->deferred_result = pending;

  bl_d3d12_image_cache_set_limit(&s->image_cache, byte_limit, entry_limit);
  return BL_SUCCESS;
}

BL_API_IMPL BLResult bl_d3d12_surface_set_image_cache_limit(BLD3D12SurfaceCore* surface, uint64_t byte_limit, uint32_t entry_limit) noexcept {
  return bl_d3d12_surface_set_image_cache_limit_impl(surface, byte_limit, entry_limit);
}

BL_API_IMPL BLResult bl_d3d12_surface_set_image_cache_match(BLD3D12SurfaceCore* surface, uint32_t match) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = surface ? surface_of(surface) : nullptr;
  if (!s)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  if (s->context_active)
    return bl_make_error(BL_ERROR_INVALID_STATE);

  // Clears the cache: like the limit, only once the GPU is done with the batches that may read it.
  BLResult pending = bl_d3d12_surface_drain_batches(s);
  if (s->deferred_result == BL_SUCCESS)
    s->deferred_result = pending;

  return bl_d3d12_image_cache_set_match(&s->image_cache, match);
}

// bl::D3D12Engine - Surface - Tracked Images (public API, `bl_d3d12_surface_track_image()` in context.h)
// ======================================================================================================

BLResult bl_d3d12_surface_track_image_impl(BLD3D12SurfaceCore* surface, const BLImageCore* image, bool tracked) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = surface ? surface_of(surface) : nullptr;
  if (!s || !image)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  return bl_d3d12_image_cache_track(&s->image_cache, image->_d.impl, tracked);
}

BLResult bl_d3d12_surface_image_changed_impl(BLD3D12SurfaceCore* surface, const BLImageCore* image) noexcept {
  using namespace bl::D3D12Engine;

  BLD3D12SurfaceImpl* s = surface ? surface_of(surface) : nullptr;
  if (!s || !image)
    return bl_make_error(BL_ERROR_INVALID_VALUE);
  return bl_d3d12_image_cache_changed(&s->image_cache, image->_d.impl);
}

BL_API_IMPL BLResult bl_d3d12_surface_set_profiling(BLD3D12SurfaceCore* surface, bool enabled) noexcept {
  return bl_d3d12_surface_set_profiling_impl(surface, enabled);
}

BL_API_IMPL BLResult bl_d3d12_surface_get_profile(BLD3D12SurfaceCore* surface, BLD3D12SurfaceProfile* out, bool reset) noexcept {
  return bl_d3d12_surface_get_profile_impl(surface, out, reset);
}

#endif // BL_BUILD_OPT_GPU_D3D12
