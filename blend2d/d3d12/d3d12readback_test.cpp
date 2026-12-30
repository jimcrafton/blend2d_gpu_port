// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_test_p.h>
#if defined(BL_TEST) && defined(BL_BUILD_OPT_GPU_D3D12)

#include <blend2d/d3d12/d3d12readback_p.h>
#include <blend2d/d3d12/d3d12shaders_p.h>

#include <string.h>

namespace bl {
namespace Tests {

using Microsoft::WRL::ComPtr;

// Root signature of `fill_test.hlsl`: two root constants (width, height) and a descriptor table with one UAV.
static bool create_fill_test_pipeline(ID3D12Device* d3d, ComPtr<ID3D12RootSignature>& root_signature, ComPtr<ID3D12PipelineState>& pso) {
  D3D12_DESCRIPTOR_RANGE range {};
  range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
  range.NumDescriptors = 1;

  D3D12_ROOT_PARAMETER params[2] {};
  params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  params[0].Constants.Num32BitValues = 2;
  params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  params[1].DescriptorTable.NumDescriptorRanges = 1;
  params[1].DescriptorTable.pDescriptorRanges = &range;

  D3D12_ROOT_SIGNATURE_DESC desc {};
  desc.NumParameters = 2;
  desc.pParameters = params;

  ComPtr<ID3DBlob> blob, error;
  if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1_0, &blob, &error)))
    return false;
  if (FAILED(d3d->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root_signature))))
    return false;

  D3D12_COMPUTE_PIPELINE_STATE_DESC pso_desc {};
  pso_desc.pRootSignature = root_signature.Get();
  pso_desc.CS.pShaderBytecode = g_fill_test_cs;
  pso_desc.CS.BytecodeLength = sizeof(g_fill_test_cs);
  return SUCCEEDED(d3d->CreateComputePipelineState(&pso_desc, IID_PPV_ARGS(&pso)));
}

// Runs `fill_test.hlsl` on the target and reads it back into `image`.
static BLResult run_fill_test(BLD3D12Device& device, BLD3D12RenderTarget& target, ID3D12RootSignature* root_signature, ID3D12PipelineState* pso, BLImageCore* image) {
  // The target's command list is private to the read-back, so the fill uses its own.
  ComPtr<ID3D12CommandAllocator> allocator;
  ComPtr<ID3D12GraphicsCommandList> list;
  if (FAILED(device.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
    return bl_make_error(BL_ERROR_INVALID_STATE);
  if (FAILED(device.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), pso, IID_PPV_ARGS(&list))))
    return bl_make_error(BL_ERROR_INVALID_STATE);

  ID3D12DescriptorHeap* heaps[] = { target.uav_heap.Get() };
  list->SetDescriptorHeaps(1, heaps);
  list->SetComputeRootSignature(root_signature);
  uint32_t constants[2] = { target.width, target.height };
  list->SetComputeRoot32BitConstants(0, 2, constants, 0);
  list->SetComputeRootDescriptorTable(1, target.uav_heap->GetGPUDescriptorHandleForHeapStart());
  list->Dispatch((target.width + 7) / 8, (target.height + 7) / 8, 1);
  if (FAILED(list->Close()))
    return bl_make_error(BL_ERROR_INVALID_STATE);

  ID3D12CommandList* lists[] = { list.Get() };
  device.command_queue->ExecuteCommandLists(1, lists);

  // Same queue, so the read-back's copy is ordered after the dispatch.
  return bl_d3d12_render_target_read_back(&target, image);
}

static bool verify_pattern(const BLImageCore* image) {
  BLImageData data;
  if (bl_image_get_data(image, &data) != BL_SUCCESS)
    return false;

  for (int y = 0; y < data.size.h; y++) {
    const uint32_t* row = reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(data.pixel_data) + intptr_t(y) * data.stride);
    for (int x = 0; x < data.size.w; x++) {
      uint32_t expected = 0xFF000000u | (uint32_t(x & 255) << 16) | (uint32_t(y & 255) << 8) | uint32_t((x + y) & 255);
      if (row[x] != expected)
        return false;
    }
  }
  return true;
}

UNIT(d3d12_readback, BL_TEST_GROUP_RENDERING_CONTEXT) {
  BLD3D12Device device;
  BLResult dr = bl_d3d12_device_create(&device);
  if (dr != BL_SUCCESS) {
    INFO("Skipped, no usable D3D12 hardware adapter (error 0x%08X)", unsigned(dr));
    return;
  }

  ComPtr<ID3D12RootSignature> root_signature;
  ComPtr<ID3D12PipelineState> pso;
  EXPECT_TRUE(create_fill_test_pipeline(device.device.Get(), root_signature, pso));

  INFO("Compute shader output is read back exactly (row pitch handling)");
  {
    // Widths whose row size is and is not a multiple of the 256 byte pitch alignment.
    static const int sizes[][2] = { {1, 1}, {33, 17}, {64, 3}, {257, 5}, {300, 260} };
    for (const auto& s : sizes) {
      BLImageCore image;
      EXPECT_SUCCESS(bl_image_init_as(&image, s[0], s[1], BL_FORMAT_PRGB32));

      BLD3D12RenderTarget target;
      EXPECT_SUCCESS(bl_d3d12_render_target_init(&target, &device, uint32_t(s[0]), uint32_t(s[1]), BL_FORMAT_PRGB32));
      EXPECT_EQ(target.row_pitch % 256u, 0u);
      EXPECT_SUCCESS(run_fill_test(device, target, root_signature.Get(), pso.Get(), &image));
      EXPECT_TRUE(verify_pattern(&image));

      // A second read-back after another dispatch reuses the allocator and the list.
      EXPECT_SUCCESS(run_fill_test(device, target, root_signature.Get(), pso.Get(), &image));
      EXPECT_TRUE(verify_pattern(&image));
      bl_image_destroy(&image);
    }
  }

  INFO("XRGB32 is supported");
  {
    BLImageCore image;
    EXPECT_SUCCESS(bl_image_init_as(&image, 40, 9, BL_FORMAT_XRGB32));
    BLD3D12RenderTarget target;
    EXPECT_SUCCESS(bl_d3d12_render_target_init(&target, &device, 40, 9, BL_FORMAT_XRGB32));
    EXPECT_SUCCESS(run_fill_test(device, target, root_signature.Get(), pso.Get(), &image));
    EXPECT_TRUE(verify_pattern(&image));
    bl_image_destroy(&image);
  }

  INFO("A8 is converted when it is uploaded and read back (Task 6.19)");
  {
    // Every alpha value goes through the 32-bit texture unchanged, the bytes around the pixels are not written.
    static constexpr uint32_t kW = 301, kH = 7, kStride = 320;
    static uint8_t in[kStride * kH], out[kStride * kH];
    for (uint32_t i = 0; i < kStride * kH; i++)
      in[i] = uint8_t(i * 7u + i / kStride);

    BLD3D12RenderTarget target;
    EXPECT_SUCCESS(bl_d3d12_render_target_init(&target, &device, kW, kH, BL_FORMAT_A8));
    EXPECT_SUCCESS(bl_d3d12_render_target_upload_raw(&target, in, kStride));

    memset(out, 0xCD, sizeof(out));
    EXPECT_SUCCESS(bl_d3d12_render_target_read_back_raw(&target, out, kStride));
    for (uint32_t y = 0; y < kH; y++)
      for (uint32_t x = 0; x < kStride; x++)
        EXPECT_EQ(out[y * kStride + x], x < kW ? in[y * kStride + x] : uint8_t(0xCD));

    memset(out, 0xCD, sizeof(out));
    EXPECT_SUCCESS(bl_d3d12_render_target_read_back_rect(&target, 13, 2, 70, 3, out, kStride));
    for (uint32_t y = 0; y < kH; y++)
      for (uint32_t x = 0; x < kStride; x++)
        EXPECT_EQ(out[y * kStride + x], x < 70u && y < 3u ? in[(y + 2u) * kStride + x + 13u] : uint8_t(0xCD));
  }

  INFO("Invalid arguments are rejected");
  {
    BLD3D12RenderTarget target;
    EXPECT_EQ(bl_d3d12_render_target_init(&target, &device, 0, 8, BL_FORMAT_PRGB32), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(bl_d3d12_render_target_init(&target, &device, 8, 8, BL_FORMAT_NONE), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(bl_d3d12_render_target_init(&target, &device, 16385, 8, BL_FORMAT_PRGB32), bl_make_error(BL_ERROR_INVALID_VALUE));

    EXPECT_SUCCESS(bl_d3d12_render_target_init(&target, &device, 8, 8, BL_FORMAT_PRGB32));
    BLImageCore wrong_size, wrong_format;
    EXPECT_SUCCESS(bl_image_init_as(&wrong_size, 9, 8, BL_FORMAT_PRGB32));
    EXPECT_SUCCESS(bl_image_init_as(&wrong_format, 8, 8, BL_FORMAT_XRGB32));
    EXPECT_EQ(bl_d3d12_render_target_read_back(&target, &wrong_size), bl_make_error(BL_ERROR_INVALID_VALUE));
    EXPECT_EQ(bl_d3d12_render_target_read_back(&target, &wrong_format), bl_make_error(BL_ERROR_INVALID_VALUE));
    bl_image_destroy(&wrong_size);
    bl_image_destroy(&wrong_format);
  }
}

} // {Tests}
} // {bl}

#endif // BL_TEST && BL_BUILD_OPT_GPU_D3D12
