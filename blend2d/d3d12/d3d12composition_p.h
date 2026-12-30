// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12COMPOSITION_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12COMPOSITION_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/compopinfo_p.h>
#include <blend2d/core/context.h>
#include <blend2d/core/format_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! Returns true when `comp_op` can be composited by `composition.hlsl`: the Porter-Duff operators `BL_COMP_OP_SRC_OVER`
//! .. `BL_COMP_OP_PLUS` (Task 3.3) and the blend modes after it (Task 6.12), all of `BLCompOp`. The numeric values are
//! shared with the shader.
static BL_INLINE bool bl_d3d12_comp_op_supported(uint32_t comp_op) noexcept {
  return comp_op <= BL_COMP_OP_MAX_VALUE;
}

//! Flags of a resolved operator, bits 24..31 of a draw's raster dword (`kCompFlag*` in composition.hlsl).
enum BLD3D12CompFlags : uint32_t {
  //! The source has an alpha channel (the CPU pipeline's `has_sa()`).
  BL_D3D12_COMP_FLAG_USE_SA = 0x01u,
  //! The destination has an alpha channel (the CPU pipeline's `has_da()`).
  BL_D3D12_COMP_FLAG_USE_DA = 0x02u,
  //! The source is a solid color (the CPU has precomputed paths for constant coverage).
  BL_D3D12_COMP_FLAG_SOLID = 0x04u,
  //! Shift of the 2-bit `bl::CompOpSolidId` that replaces the source with a constant (0 = none).
  BL_D3D12_COMP_FLAG_SOLID_ID_SHIFT = 3u
};

//! Operator a draw runs with, see `bl_d3d12_resolve_comp_op()`.
struct BLD3D12ResolvedCompOp {
  //! `BLCompOp` the shader runs.
  uint32_t comp_op;
  //! `BLD3D12CompFlags`.
  uint32_t flags;
  //! The draw changes nothing (it can be dropped).
  bool nop;
};

//! Resolves `comp_op` of a draw onto a `dst_format` target (`BL_FORMAT_PRGB32`, `BL_FORMAT_XRGB32` or `BL_FORMAT_A8`)
//! from a source of `src_format` (`bl::FormatExt`: PRGB32, XRGB32, A8, FRGB32 for opaque, ZERO32 for transparent), as
//! the CPU context does. All blend modes of A8 targets are rewritten to Porter-Duff operators.
//!
//! The blend modes after `BL_COMP_OP_PLUS` go through Blend2D's simplification table, which may rewrite the operator,
//! replace the source with a constant or turn the draw into a no-op, and decides which variant of the operator the CPU
//! pipeline runs (with or without source / destination alpha). The Porter-Duff operators keep their own path (Task
//! 3.3, verified against the CPU) and are returned unchanged.
static BL_INLINE BLD3D12ResolvedCompOp bl_d3d12_resolve_comp_op(uint32_t comp_op, uint32_t dst_format, bl::FormatExt src_format, bool solid) noexcept {
  using namespace bl;

  BLD3D12ResolvedCompOp out { comp_op, 0u, false };
  if (comp_op <= BL_COMP_OP_PLUS)
    return out;

  const CompOpSimplifyInfo info = comp_op_simplify_info(CompOpExt(comp_op), FormatExt(dst_format), src_format);
  const CompOpSolidId solid_id = info.solid_id();
  const CompOpExt op = info.comp_op();

  if (solid_id == CompOpSolidId::kAlwaysNop || op == CompOpExt::kDstCopy || uint32_t(op) > BL_COMP_OP_MAX_VALUE) {
    out.nop = true;
    return out;
  }

  out.comp_op = uint32_t(op);
  // An A8 source (Task 6.15) is read as premultiplied white with alpha, so it has a source alpha like PRGB32.
  if (info.src_format() == FormatExt::kPRGB32 || info.src_format() == FormatExt::kA8)
    out.flags |= BL_D3D12_COMP_FLAG_USE_SA;
  if (info.dst_format() == FormatExt::kPRGB32)
    out.flags |= BL_D3D12_COMP_FLAG_USE_DA;
  if (solid)
    out.flags |= BL_D3D12_COMP_FLAG_SOLID;
  out.flags |= (uint32_t(solid_id) & 3u) << BL_D3D12_COMP_FLAG_SOLID_ID_SHIFT;
  return out;
}

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12COMPOSITION_P_H_INCLUDED
