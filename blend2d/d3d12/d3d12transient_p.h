// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12TRANSIENT_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12TRANSIENT_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/d3d12/d3d12device_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! Default size of each transient buffer (128MB).
static constexpr uint64_t BL_D3D12_TRANSIENT_DEFAULT_SIZE = 128u * 1024u * 1024u;

//! Default alignment of a transient allocation, satisfies constant and structured buffer offset rules.
static constexpr uint32_t BL_D3D12_TRANSIENT_DEFAULT_ALIGNMENT = 256u;

//! A sub-range of a transient buffer.
struct BLD3D12TransientBlock {
  //! Byte offset within the transient buffer.
  uint64_t offset;
  //! GPU virtual address of the block (buffer address + offset).
  uint64_t gpu_address;
  //! CPU pointer to the block, only valid for blocks allocated from the upload buffer (null otherwise).
  void* cpu_ptr;
  //! Size of the block in bytes, as requested.
  uint64_t size;
};

//! A ring buffer over one `ID3D12Resource`.
//!
//! Allocations are bump allocated and tagged per frame. `end_frame()` attaches a fence value to everything allocated
//! since the previous `end_frame()`, the memory is reclaimed (in FIFO order) once the fence has been reached.
struct BLD3D12TransientRing {
  //! Maximum number of frames in flight, `end_frame()` blocks on the oldest one when exceeded.
  static constexpr uint32_t kMaxFrames = 8;

  struct Frame {
    uint64_t fence_value;
    uint64_t bytes;
  };

  BLD3D12Device* device = nullptr;
  Microsoft::WRL::ComPtr<ID3D12Resource> resource;
  //! Persistently mapped base pointer (upload heap only).
  uint8_t* mapped = nullptr;
  uint64_t gpu_base = 0;
  uint64_t size = 0;
  //! Next allocation offset.
  uint64_t head = 0;
  //! Bytes in use, including alignment and wrap padding, in-flight frames and the current frame.
  uint64_t used = 0;
  //! Bytes allocated by the current (not yet ended) frame.
  uint64_t frame_bytes = 0;
  Frame frames[kMaxFrames] {};
  uint32_t frame_first = 0;
  uint32_t frame_count = 0;
};

//! Transient memory manager: an upload ring (CPU written, GPU read staging data) and a scratch ring (GPU only, UAV
//! buffer for intermediate compute data). Both are allocated once and never resized, so there is no VRAM churn.
struct BLD3D12TransientMemory {
  BLD3D12TransientRing upload;
  BLD3D12TransientRing scratch;

  BLD3D12TransientMemory() noexcept = default;
  BL_NONCOPYABLE(BLD3D12TransientMemory)

  ~BLD3D12TransientMemory() noexcept { reset(); }

  //! Waits for the GPU (if the device is still alive) and releases both buffers.
  void reset() noexcept;
};

//! Creates both buffers. A size of zero selects `BL_D3D12_TRANSIENT_DEFAULT_SIZE`. The device must outlive `self`.
BL_HIDDEN BLResult bl_d3d12_transient_init(BLD3D12TransientMemory* self, BLD3D12Device* device, uint64_t upload_size, uint64_t scratch_size) noexcept;

//! Allocates `size` bytes from the upload ring, `alignment` must be a power of two (0 selects the default).
//!
//! Returns `BL_ERROR_OUT_OF_MEMORY` when the request cannot fit even after all in-flight frames are retired.
BL_HIDDEN BLResult bl_d3d12_transient_alloc_upload(BLD3D12TransientMemory* self, BLD3D12TransientBlock* out, uint64_t size, uint32_t alignment) noexcept;

//! Allocates `size` bytes from the scratch ring, see `bl_d3d12_transient_alloc_upload()`.
BL_HIDDEN BLResult bl_d3d12_transient_alloc_scratch(BLD3D12TransientMemory* self, BLD3D12TransientBlock* out, uint64_t size, uint32_t alignment) noexcept;

//! Signals the device fence on the queue and tags everything allocated since the last call with the signaled value
//! (optionally returned in `fence_value_out`). Call it right after submitting the command lists that use the memory.
BL_HIDDEN BLResult bl_d3d12_transient_end_frame(BLD3D12TransientMemory* self, uint64_t* fence_value_out) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12TRANSIENT_P_H_INCLUDED
