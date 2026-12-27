// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32PIPEFUNCS_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32PIPEFUNCS_P_H_INCLUDED

#include <blend2d/pipeline/float/f32compop_p.h>
#include <blend2d/pipeline/float/f32fetch_p.h>
#include <blend2d/pipeline/float/f32fill_p.h>
#include <blend2d/pipeline/float/f32fill8bpc_p.h>
#include <blend2d/pipeline/float/f32piperuntime_p.h>

//! \cond INTERNAL
//! \addtogroup blend2d_pipeline_float
//! \{

namespace bl::Pipeline::Float {
namespace {

// NOTE: This file instantiates all floating point pipelines, so it must only be included by source files that provide
// them. There is one for each optimization level as the level is given by compiler options. Everything is in anonymous
// namespace, so the linker cannot use a function compiled for one level in place of a function compiled for another.

template<typename CompOp>
static BL_INLINE FillFunc select_fill_func(FillType fill_type, bool is_8bpc) noexcept {
  switch (fill_type) {
    case FillType::kBoxA    : return is_8bpc ? fill_func_8bpc<FillBoxA, CompOp> : fill_func_f32<FillBoxA, CompOp>;
    case FillType::kMask    : return is_8bpc ? fill_func_8bpc<FillMask, CompOp> : fill_func_f32<FillMask, CompOp>;
    case FillType::kAnalytic: return is_8bpc ? fill_func_8bpc<FillAnalytic, CompOp> : fill_func_f32<FillAnalytic, CompOp>;
    default                 : return nullptr;
  }
}

static BL_INLINE FillFunc select_comp_op_fill_func(CompOpExt comp_op, FillType fill_type, bool is_8bpc) noexcept {
  // The type of each operator must match `comp_op_info_table`. DST_COPY and CLEAR are always simplified.
  switch (comp_op) {
    case CompOpExt::kSrcOver     : return select_fill_func<CompOp_SrcOver>(fill_type, is_8bpc);
    case CompOpExt::kSrcCopy     : return select_fill_func<CompOp_SrcCopy>(fill_type, is_8bpc);
    case CompOpExt::kSrcIn       : return select_fill_func<CompOp_TypeB<Formula_SrcIn>>(fill_type, is_8bpc);
    case CompOpExt::kSrcOut      : return select_fill_func<CompOp_TypeB<Formula_SrcOut>>(fill_type, is_8bpc);
    case CompOpExt::kSrcAtop     : return select_fill_func<CompOp_TypeA<Formula_SrcAtop>>(fill_type, is_8bpc);
    case CompOpExt::kDstOver     : return select_fill_func<CompOp_TypeA<Formula_DstOver>>(fill_type, is_8bpc);
    case CompOpExt::kDstIn       : return select_fill_func<CompOp_TypeB<Formula_DstIn>>(fill_type, is_8bpc);
    case CompOpExt::kDstOut      : return select_fill_func<CompOp_TypeA<Formula_DstOut>>(fill_type, is_8bpc);
    case CompOpExt::kDstAtop     : return select_fill_func<CompOp_TypeB<Formula_DstAtop>>(fill_type, is_8bpc);
    case CompOpExt::kXor         : return select_fill_func<CompOp_TypeA<Formula_Xor>>(fill_type, is_8bpc);
    case CompOpExt::kPlus        : return select_fill_func<CompOp_TypeA<Formula_Plus>>(fill_type, is_8bpc);
    case CompOpExt::kMinus       : return select_fill_func<CompOp_TypeB<Formula_Minus>>(fill_type, is_8bpc);
    case CompOpExt::kModulate    : return select_fill_func<CompOp_TypeB<Formula_Modulate>>(fill_type, is_8bpc);
    case CompOpExt::kMultiply    : return select_fill_func<CompOp_TypeA<Formula_Multiply>>(fill_type, is_8bpc);
    case CompOpExt::kScreen      : return select_fill_func<CompOp_TypeA<Formula_Screen>>(fill_type, is_8bpc);
    case CompOpExt::kOverlay     : return select_fill_func<CompOp_TypeA<Formula_Overlay>>(fill_type, is_8bpc);
    case CompOpExt::kDarken      : return select_fill_func<CompOp_TypeA<Formula_Darken>>(fill_type, is_8bpc);
    case CompOpExt::kLighten     : return select_fill_func<CompOp_TypeA<Formula_Lighten>>(fill_type, is_8bpc);
    case CompOpExt::kColorDodge  : return select_fill_func<CompOp_TypeA<Formula_ColorDodge>>(fill_type, is_8bpc);
    case CompOpExt::kColorBurn   : return select_fill_func<CompOp_TypeA<Formula_ColorBurn>>(fill_type, is_8bpc);
    case CompOpExt::kLinearBurn  : return select_fill_func<CompOp_TypeA<Formula_LinearBurn>>(fill_type, is_8bpc);
    case CompOpExt::kLinearLight : return select_fill_func<CompOp_TypeA<Formula_LinearLight>>(fill_type, is_8bpc);
    case CompOpExt::kPinLight    : return select_fill_func<CompOp_TypeB<Formula_PinLight>>(fill_type, is_8bpc);
    case CompOpExt::kHardLight   : return select_fill_func<CompOp_TypeA<Formula_HardLight>>(fill_type, is_8bpc);
    case CompOpExt::kSoftLight   : return select_fill_func<CompOp_TypeA<Formula_SoftLight>>(fill_type, is_8bpc);
    case CompOpExt::kDifference  : return select_fill_func<CompOp_TypeA<Formula_Difference>>(fill_type, is_8bpc);
    case CompOpExt::kExclusion   : return select_fill_func<CompOp_TypeA<Formula_Exclusion>>(fill_type, is_8bpc);
    default                      : return nullptr;
  }
}

template<FormatExt kFormat>
static BL_INLINE FetchFunc select_fetch_pattern_func(FetchType fetch_type) noexcept {
  switch (fetch_type) {
    case FetchType::kPatternAlignedBlit: return fetch_pattern_blit<kFormat>;
    case FetchType::kPatternAlignedPad : return fetch_pattern_aligned<kFormat>;
    case FetchType::kPatternAffineNNAny: return fetch_pattern_nearest<kFormat>;
    case FetchType::kPatternAffineBIAny: return fetch_pattern_bilinear<kFormat>;
    default                            : return nullptr;
  }
}

static BL_INLINE FetchFunc select_fetch_func(FetchType fetch_type, FormatExt src_format) noexcept {
  switch (fetch_type) {
    case FetchType::kSolid              : return fetch_solid;
    case FetchType::kGradientLinearNNPad: return fetch_gradient_linear;
    case FetchType::kGradientRadialNNPad: return fetch_gradient_radial;
    case FetchType::kGradientConicNN    : return fetch_gradient_conic;
    default                             : break;
  }

  switch (src_format) {
    case FormatExt::kPRGB128F: return select_fetch_pattern_func<FormatExt::kPRGB128F>(fetch_type);
    case FormatExt::kPRGB32  : return select_fetch_pattern_func<FormatExt::kPRGB32>(fetch_type);
    case FormatExt::kXRGB32  : return select_fetch_pattern_func<FormatExt::kXRGB32>(fetch_type);
    case FormatExt::kA8      : return select_fetch_pattern_func<FormatExt::kA8>(fetch_type);
    default                  : return nullptr;
  }
}

static BL_INLINE PipeFuncs select_pipe_funcs(Signature signature) noexcept {
  FormatExt dst_format = signature.dst_format();
  FormatExt src_format = signature.src_format();

  bool is_8bpc = dst_format == FormatExt::kPRGB32 || dst_format == FormatExt::kXRGB32 || dst_format == FormatExt::kA8;

  // Either the target or the source must be floating point, other pipelines handle everything else.
  if (dst_format != FormatExt::kPRGB128F && !(is_8bpc && src_format == FormatExt::kPRGB128F))
    return PipeFuncs{};

  return PipeFuncs{
    select_comp_op_fill_func(signature.comp_op(), signature.fill_type(), is_8bpc),
    select_fetch_func(signature.fetch_type(), src_format)
  };
}

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32PIPEFUNCS_P_H_INCLUDED
