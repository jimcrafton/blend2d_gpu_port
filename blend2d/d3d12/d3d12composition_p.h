// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12COMPOSITION_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12COMPOSITION_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/context.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! Last `BLCompOp` the D3D12 backend composites. `composition.hlsl` implements the Porter-Duff operators
//! `BL_COMP_OP_SRC_OVER` .. `BL_COMP_OP_PLUS` (the numeric values are shared with the shader), the separable blend
//! modes after `BL_COMP_OP_PLUS` are not implemented yet.
static constexpr uint32_t BL_D3D12_COMP_OP_LAST_SUPPORTED = BL_COMP_OP_PLUS;

//! Returns true when `comp_op` can be composited by `composition.hlsl`.
static BL_INLINE bool bl_d3d12_comp_op_supported(uint32_t comp_op) noexcept {
  return comp_op <= BL_D3D12_COMP_OP_LAST_SUPPORTED;
}

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12COMPOSITION_P_H_INCLUDED
