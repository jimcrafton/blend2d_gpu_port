// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12CONTEXT_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12CONTEXT_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/context_p.h>
#include <blend2d/core/runtime_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

// NOTE: This header intentionally doesn't include any Direct3D headers so it can be included by core files. The
// implementation class is in `d3d12contextimpl_p.h`.

//! Creates a Direct3D 12 context targeting `image`. If `d3d12_cci` is null (or has null device) a device is created.
BL_HIDDEN BLResult bl_d3d12_context_init_impl(BLContextCore* self, BLImageCore* image, const BLD3D12ContextCreateInfo* d3d12_cci) noexcept;
BL_HIDDEN void bl_d3d12_context_on_init(BLRuntimeContext* rt) noexcept;

//! Creates a Direct3D 12 context that borrows `surface` (it must be created and not used by another context).
BL_HIDDEN BLResult bl_d3d12_context_init_surface_impl(BLContextCore* self, BLD3D12SurfaceCore* surface) noexcept;

// Implementation of the surface API (`bl_d3d12_surface_*()` in `context.h`), see `d3d12surface.cpp`.
BL_HIDDEN BLResult bl_d3d12_surface_create_impl(BLD3D12SurfaceCore* self, const BLD3D12SurfaceCreateInfo* info) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_destroy_impl(BLD3D12SurfaceCore* self) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_resize_impl(BLD3D12SurfaceCore* self, uint32_t width, uint32_t height) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_get_resource_impl(const BLD3D12SurfaceCore* self, void** resource_out) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_upload_rect_impl(BLD3D12SurfaceCore* self, const BLRectI* rect, const BLImageCore* image) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_copy_to_resource_impl(BLD3D12SurfaceCore* self, void* resource, uint32_t state_before, uint32_t state_after) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_read_rect_impl(BLD3D12SurfaceCore* self, const BLRectI* rect, BLImageCore* image) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_track_image_impl(BLD3D12SurfaceCore* self, const BLImageCore* image, bool tracked) noexcept;
BL_HIDDEN BLResult bl_d3d12_surface_image_changed_impl(BLD3D12SurfaceCore* self, const BLImageCore* image) noexcept;

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12CONTEXT_P_H_INCLUDED
