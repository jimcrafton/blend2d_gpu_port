// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12transient_p.h>

#include <string.h>

namespace bl {
namespace Tests {

UNIT(d3d12_transient, BL_TEST_GROUP_RENDERING_CONTEXT) {
  BLD3D12Device device;
  BLResult dr = bl_d3d12_device_create(&device);
  if (dr != BL_SUCCESS) {
    INFO("Skipped, no usable D3D12 hardware adapter (error 0x%08X)", unsigned(dr));
    return;
  }

  // Small rings so that exhaustion and wrap-around are cheap to reach.
  constexpr uint64_t kSize = 64 * 1024;
  BLD3D12TransientMemory mem;

  INFO("Default (128MB) rings can be created");
  {
    BLD3D12TransientMemory big;
    EXPECT_SUCCESS(bl_d3d12_transient_init(&big, &device, 0, 0));
    BLD3D12TransientBlock b;
    EXPECT_SUCCESS(bl_d3d12_transient_alloc_upload(&big, &b, 100, 0));
    EXPECT_EQ(b.offset, 0u);
    EXPECT_SUCCESS(bl_d3d12_transient_alloc_scratch(&big, &b, 100, 0));
    EXPECT_NOT_NULL(big.upload.resource.Get());
    EXPECT_EQ(big.upload.size, BL_D3D12_TRANSIENT_DEFAULT_SIZE);
    EXPECT_EQ(big.scratch.size, BL_D3D12_TRANSIENT_DEFAULT_SIZE);
  }

  EXPECT_SUCCESS(bl_d3d12_transient_init(&mem, &device, kSize, kSize));

  INFO("Alignment, sizes and error cases");
  {
    BLD3D12TransientBlock a, b;
    EXPECT_SUCCESS(bl_d3d12_transient_alloc_upload(&mem, &a, 10, 0));
    EXPECT_EQ(a.offset, 0u);
    EXPECT_NOT_NULL(a.cpu_ptr);
    EXPECT_SUCCESS(bl_d3d12_transient_alloc_upload(&mem, &b, 10, 256));
    EXPECT_EQ(b.offset, 256u);
    EXPECT_EQ(b.gpu_address, a.gpu_address + 256u);
    EXPECT_EQ(uintptr_t(b.cpu_ptr), uintptr_t(a.cpu_ptr) + 256u);
    EXPECT_SUCCESS(bl_d3d12_transient_alloc_upload(&mem, &b, 1, 4096));
    EXPECT_EQ(b.offset, 4096u);

    EXPECT_SUCCESS(bl_d3d12_transient_alloc_scratch(&mem, &b, 64, 16));
    EXPECT_NULL(b.cpu_ptr);

    EXPECT_EQ(bl_d3d12_transient_alloc_upload(&mem, &b, 0, 0), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(bl_d3d12_transient_alloc_upload(&mem, &b, 16, 3), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(bl_d3d12_transient_alloc_upload(&mem, &b, kSize + 1, 0), bl_make_error(BL_ERROR_OUT_OF_MEMORY));
  }

  EXPECT_SUCCESS(bl_d3d12_transient_end_frame(&mem, nullptr));
  EXPECT_SUCCESS(bl_d3d12_device_wait_idle(&device));

  INFO("Exhaustion without in-flight frames returns OOM");
  {
    BLD3D12TransientMemory fresh;
    EXPECT_SUCCESS(bl_d3d12_transient_init(&fresh, &device, kSize, kSize));
    BLD3D12TransientBlock b;
    EXPECT_SUCCESS(bl_d3d12_transient_alloc_upload(&fresh, &b, kSize / 2, 0));
    EXPECT_SUCCESS(bl_d3d12_transient_alloc_upload(&fresh, &b, kSize / 2, 0));
    EXPECT_EQ(bl_d3d12_transient_alloc_upload(&fresh, &b, 256, 0), bl_make_error(BL_ERROR_OUT_OF_MEMORY));
  }

  INFO("Fence driven reclaim and wrap-around");
  {
    BLD3D12TransientMemory fresh;
    EXPECT_SUCCESS(bl_d3d12_transient_init(&fresh, &device, kSize, kSize));
    BLD3D12TransientBlock b;
    EXPECT_SUCCESS(bl_d3d12_transient_alloc_upload(&fresh, &b, kSize, 0));
    EXPECT_SUCCESS(bl_d3d12_transient_end_frame(&fresh, nullptr));

    // The ring is full of an in-flight frame, this must wait for the fence and then restart at offset 0.
    EXPECT_SUCCESS(bl_d3d12_transient_alloc_upload(&fresh, &b, 1000, 0));
    EXPECT_EQ(b.offset, 0u);

    // Many frames: more than kMaxFrames, each leaving a small allocation behind.
    for (uint32_t i = 0; i < 100; i++) {
      EXPECT_SUCCESS(bl_d3d12_transient_alloc_upload(&mem, &b, kSize / 4 + 1, 0));
      EXPECT_SUCCESS(bl_d3d12_transient_alloc_scratch(&mem, &b, kSize / 4 + 1, 0));
      EXPECT_SUCCESS(bl_d3d12_transient_end_frame(&mem, nullptr));
    }
    EXPECT_SUCCESS(bl_d3d12_device_wait_idle(&device));
  }

  INFO("CPU write -> GPU copy -> CPU readback");
  {
    using Microsoft::WRL::ComPtr;
    constexpr uint32_t kCount = 1024;

    ComPtr<ID3D12Resource> readback;
    D3D12_HEAP_PROPERTIES heap {};
    heap.Type = D3D12_HEAP_TYPE_READBACK;
    D3D12_RESOURCE_DESC desc {};
    desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    desc.Width = kCount * 4;
    desc.Height = 1;
    desc.DepthOrArraySize = 1;
    desc.MipLevels = 1;
    desc.SampleDesc.Count = 1;
    desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    EXPECT_TRUE(SUCCEEDED(device.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback))));

    ComPtr<ID3D12CommandAllocator> allocator;
    ComPtr<ID3D12GraphicsCommandList> list;
    EXPECT_TRUE(SUCCEEDED(device.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))));
    EXPECT_TRUE(SUCCEEDED(device.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list))));

    BLD3D12TransientBlock b;
    EXPECT_SUCCESS(bl_d3d12_transient_alloc_upload(&mem, &b, kCount * 4, 0));
    uint32_t* src = static_cast<uint32_t*>(b.cpu_ptr);
    for (uint32_t i = 0; i < kCount; i++)
      src[i] = 0xC0DE0000u + i;

    list->CopyBufferRegion(readback.Get(), 0, mem.upload.resource.Get(), b.offset, kCount * 4);
    EXPECT_TRUE(SUCCEEDED(list->Close()));
    ID3D12CommandList* lists[] = { list.Get() };
    device.command_queue->ExecuteCommandLists(1, lists);

    uint64_t fence_value = 0;
    EXPECT_SUCCESS(bl_d3d12_transient_end_frame(&mem, &fence_value));
    EXPECT_SUCCESS(bl_d3d12_device_wait_value(&device, fence_value));

    void* mapped = nullptr;
    D3D12_RANGE read_range {0, kCount * 4};
    EXPECT_TRUE(SUCCEEDED(readback->Map(0, &read_range, &mapped)));
    const uint32_t* dst = static_cast<const uint32_t*>(mapped);
    bool match = true;
    for (uint32_t i = 0; i < kCount; i++)
      match = match && dst[i] == 0xC0DE0000u + i;
    EXPECT_TRUE(match);
    D3D12_RANGE no_write {0, 0};
    readback->Unmap(0, &no_write);
  }

  mem.reset();
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
