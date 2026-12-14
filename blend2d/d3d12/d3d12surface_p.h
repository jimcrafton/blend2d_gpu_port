// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12SURFACE_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12SURFACE_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/image.h>
#include <blend2d/d3d12/d3d12binning_p.h>
#include <blend2d/d3d12/d3d12device_p.h>
#include <blend2d/d3d12/d3d12flatten_p.h>
#include <blend2d/d3d12/d3d12glyphcache_p.h>
#include <blend2d/d3d12/d3d12imagecache_p.h>
#include <blend2d/d3d12/d3d12merge_p.h>
#include <blend2d/d3d12/d3d12profile_p.h>
#include <blend2d/d3d12/d3d12raster_p.h>
#include <blend2d/d3d12/d3d12readback_p.h>
#include <blend2d/d3d12/d3d12transient_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! Maximum number of draw calls recorded into one command list (one batch), a full batch is submitted.
static constexpr uint32_t BL_D3D12_CONTEXT_MAX_BATCH_DRAWS = 256u;

//! Number of batches that can be in flight at once, each owns a command allocator and a read-back buffer.
static constexpr uint32_t BL_D3D12_CONTEXT_BATCH_SLOTS = 3u;

static_assert(BL_D3D12_MERGE_MAX_DRAWS == BL_D3D12_CONTEXT_MAX_BATCH_DRAWS, "A full group must be a full batch");

//! What a group of merged draws (Task 6.9b) needs checked once the GPU is done: the segment counter and the bin entry
//! total are compared with the capacities it was recorded with (`counter > capacity` means the pass overflowed).
struct BLD3D12DrawCheck {
  uint64_t counter_offset;
  uint64_t total_offset;
  uint32_t segment_capacity;
  uint32_t entry_capacity;
};

//! One batch: a command allocator, the READBACK buffer that receives the counters of its draws (two `uint32_t` each)
//! and the fence value its submission signals.
struct BLD3D12BatchSlot {
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
  Microsoft::WRL::ComPtr<ID3D12Resource> check_buffer;
  //! Fence value signaled by the submission, only meaningful while `submitted` is set.
  uint64_t fence_value = 0;
  //! Number of draws added to the batch.
  uint32_t draw_count = 0;
  //! Number of valid entries in `draws`: one per closed group (a group has at least one draw, so there are never more
  //! than `BL_D3D12_CONTEXT_MAX_BATCH_DRAWS`). Each also owns the six timestamps at `check index *
  //! BL_D3D12_PROFILE_DRAW_STAMPS` when profiling.
  uint32_t check_count = 0;
  //! Number of texture uploads (`bl_d3d12_surface_upload_rect()`) recorded into the batch.
  uint32_t upload_count = 0;
  //! True when the batch was executed and its counters were not yet inspected.
  bool submitted = false;
  //! True when the batch was recorded with profiling enabled (its timestamps are resolved into the profiler's buffer).
  bool profiled = false;
  BLD3D12DrawCheck draws[BL_D3D12_CONTEXT_MAX_BATCH_DRAWS] {};
};

//! Timestamps a batch slot can hold: six per group and two for the batch itself (start, end). Per group: before the
//! clear, after the flatten, after the bin counts and backdrop deltas, after the scans, after the bin fill, after the
//! fine pass.
static constexpr uint32_t BL_D3D12_PROFILE_DRAW_STAMPS = 6u;
static constexpr uint32_t BL_D3D12_PROFILE_BATCH_STAMP = BL_D3D12_CONTEXT_MAX_BATCH_DRAWS * BL_D3D12_PROFILE_DRAW_STAMPS;
static constexpr uint32_t BL_D3D12_PROFILE_SLOT_STAMPS = BL_D3D12_PROFILE_BATCH_STAMP + 2u;

//! Optional GPU timestamp profiling (Task 6.9, see `d3d12profile_p.h`). Off by default; while off the only cost is a
//! flag test per timestamp point. The query heap and its read-back buffer are created when profiling is first enabled.
struct BLD3D12Profiler {
  bool enabled = false;
  //! Milliseconds per timestamp tick of the queue.
  double ms_per_tick = 0.0;
  //! `BL_D3D12_CONTEXT_BATCH_SLOTS * BL_D3D12_PROFILE_SLOT_STAMPS` timestamps, a region per batch slot.
  Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap;
  //! READBACK buffer with the same layout (8 bytes per timestamp).
  Microsoft::WRL::ComPtr<ID3D12Resource> readback;
  BLD3D12SurfaceProfile data {};
};

//! Everything that is expensive to create and survives from one rendering context to the next: the device, the queue,
//! the transient rings, the compute pipelines, the render target and the batches. A `BLD3D12ContextImpl` borrows it;
//! the image based `bl_context_begin_d3d12()` creates a private one for the lifetime of the context.
struct BLD3D12SurfaceImpl {
  //! Device, direct queue and fence (created or adopted).
  BLD3D12Device d3d;

  //! Upload and scratch ring buffers (128MB each by default), allocated once at creation.
  BLD3D12TransientMemory transient;

  //! GPU render target (`R32_UINT`, packed `0xAARRGGBB`), plus its read-back and upload staging buffers.
  BLD3D12RenderTarget target;

  //! Compute pipelines (merged.hlsl).
  BLD3D12MergePipeline merge_pipeline;

  //! Draws of the open batch that were not yet recorded into the command list (Task 6.9b).
  BLD3D12MergeGroup merge_group {};

  //! Maximum number of draws of a group, `BL_D3D12_MERGE_MAX_DRAWS` by default. Lower values only exist for the tests,
  //! which compare a scene drawn with one draw per group against the same scene with full groups (set by
  //! `bl_d3d12_surface_set_group_draw_limit()`, see d3d12profile_p.h).
  uint32_t group_draw_limit = BL_D3D12_MERGE_MAX_DRAWS;

  //! Command list shared by all batches (it is reset against the allocator of the batch being recorded).
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;

  //! Batches, used round robin. Draw calls are recorded into `batch[batch_current]` without waiting for the GPU, the
  //! batch is submitted by `flush()`, when it is full or when the transient memory runs out.
  BLD3D12BatchSlot batch[BL_D3D12_CONTEXT_BATCH_SLOTS];
  uint32_t batch_current = 0;
  //! True while `list` is open (recording into `batch[batch_current]`).
  bool batch_open = false;

  //! First failure found after the fact (a counter overflow), reported by the next `flush()`.
  BLResult deferred_result = BL_SUCCESS;

  //! True when the GPU target has drawing that is not yet copied to a destination image.
  bool dirty = false;

  //! True while a rendering context uses the surface (only one at a time).
  bool context_active = false;

  //! Optional GPU timestamp profiling, disabled by default.
  BLD3D12Profiler profiler;

  //! Curve records of the glyphs drawn before (Task 6.10, see d3d12glyphcache_p.h). In the surface, so it survives
  //! from one rendering context to the next.
  BLD3D12GlyphCache glyph_cache;

  //! Pixels of the images drawn before, in video memory (Task 6.11, see d3d12imagecache_p.h).
  BLD3D12ImageCache image_cache;

  //! DEFAULT heap buffer that `bl_d3d12_surface_copy_to_resource()` copies the target through (Task 6.16): `R32_UINT`
  //! can't be copied into a `B8G8R8A8` texture directly, but both can be copied to and from the same placed footprint.
  //! Created by the first copy, released by a resize. Kept in the `COMMON` state between copies.
  Microsoft::WRL::ComPtr<ID3D12Resource> copy_buffer;
  uint64_t copy_buffer_size = 0;

  BLD3D12SurfaceImpl() noexcept = default;
  BL_NONCOPYABLE(BLD3D12SurfaceImpl)

  ~BLD3D12SurfaceImpl() noexcept { reset(); }

  //! Waits for the GPU and releases everything, in the order the objects depend on each other.
  void reset() noexcept;
};

//! Creates the device (or adopts `device` / `command_queue` when `device` is not null), the transient memory, the
//! pipelines, the batches and a `width x height` target of `format`. `self` must be freshly constructed.
BL_HIDDEN BLResult bl_d3d12_surface_init(BLD3D12SurfaceImpl* self, void* device, void* command_queue, uint32_t width, uint32_t height, BLFormat format) noexcept;

//! Allocates and constructs a surface on the process heap (creation time only, never on a rendering path).
BL_HIDDEN BLD3D12SurfaceImpl* bl_d3d12_surface_new() noexcept;

//! Destroys a surface created by `bl_d3d12_surface_new()`.
BL_HIDDEN void bl_d3d12_surface_delete(BLD3D12SurfaceImpl* self) noexcept;

//! Opens the command list on the current batch, waiting for the batch to complete first if the GPU still owns it.
BL_HIDDEN BLResult bl_d3d12_surface_open_batch(BLD3D12SurfaceImpl* self) noexcept;

//! Closes the open batch and executes it, without waiting. A batch without work is dropped.
BL_HIDDEN BLResult bl_d3d12_surface_submit_batch(BLD3D12SurfaceImpl* self) noexcept;

//! Submits the open batch and waits until the GPU finished all of them. Returns (and clears) the first failure found,
//! either while doing so or deferred from earlier batches.
BL_HIDDEN BLResult bl_d3d12_surface_drain_batches(BLD3D12SurfaceImpl* self) noexcept;

//! True when the open batch holds recorded work (draws or uploads).
BL_HIDDEN bool bl_d3d12_surface_batch_has_work(const BLD3D12SurfaceImpl* self) noexcept;

//! Writes timestamp `index` of the open batch's region when profiling is enabled (no-op otherwise).
static BL_INLINE void bl_d3d12_surface_timestamp(BLD3D12SurfaceImpl* self, uint32_t index) noexcept {
  if (self->profiler.enabled)
    self->list->EndQuery(self->profiler.heap.Get(), D3D12_QUERY_TYPE_TIMESTAMP, self->batch_current * BL_D3D12_PROFILE_SLOT_STAMPS + index);
}

BL_HIDDEN BLResult bl_d3d12_surface_set_profiling_impl(BLD3D12SurfaceCore* self, bool enabled) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_get_profile_impl(BLD3D12SurfaceCore* self, BLD3D12SurfaceProfile* out, bool reset) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_set_group_draw_limit_impl(BLD3D12SurfaceCore* self, uint32_t limit) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_set_image_cache_limit_impl(BLD3D12SurfaceCore* self, uint64_t byte_limit, uint32_t entry_limit) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_set_glyph_cache_limit_impl(BLD3D12SurfaceCore* self, uint32_t record_limit, uint32_t entry_limit) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12SURFACE_P_H_INCLUDED
