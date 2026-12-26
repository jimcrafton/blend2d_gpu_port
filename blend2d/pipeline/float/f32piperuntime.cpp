// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>
#include <blend2d/core/runtime_p.h>
#include <blend2d/pipeline/float/f32compop_p.h>
#include <blend2d/pipeline/float/f32fetch_p.h>
#include <blend2d/pipeline/float/f32fill_p.h>
#include <blend2d/pipeline/float/f32piperuntime_p.h>

namespace bl::Pipeline {

// FloatPipelineRuntime - Globals
// ==============================

Wrap<PipeFloatRuntime> PipeFloatRuntime::_global;

// FloatPipelineRuntime - Get
// ==========================

template<typename CompOp>
static BL_INLINE FillFunc get_fill_func_f32(FillType fill_type) noexcept {
  switch (fill_type) {
    case FillType::kBoxA    : return Float::FillBoxA_F32<CompOp>::fill_func;
    case FillType::kMask    : return Float::FillMask_F32<CompOp>::fill_func;
    case FillType::kAnalytic: return Float::FillAnalytic_F32<CompOp>::fill_func;
    default                 : return nullptr;
  }
}

static BL_INLINE FillFunc get_comp_op_fill_func_f32(CompOpExt comp_op, FillType fill_type) noexcept {
  // The type of each operator must match `comp_op_info_table`. DST_COPY and CLEAR are always simplified.
  switch (comp_op) {
    case CompOpExt::kSrcOver     : return get_fill_func_f32<Float::CompOp_SrcOver>(fill_type);
    case CompOpExt::kSrcCopy     : return get_fill_func_f32<Float::CompOp_SrcCopy>(fill_type);
    case CompOpExt::kSrcIn       : return get_fill_func_f32<Float::CompOp_TypeB<Float::Formula_SrcIn>>(fill_type);
    case CompOpExt::kSrcOut      : return get_fill_func_f32<Float::CompOp_TypeB<Float::Formula_SrcOut>>(fill_type);
    case CompOpExt::kSrcAtop     : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_SrcAtop>>(fill_type);
    case CompOpExt::kDstOver     : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_DstOver>>(fill_type);
    case CompOpExt::kDstIn       : return get_fill_func_f32<Float::CompOp_TypeB<Float::Formula_DstIn>>(fill_type);
    case CompOpExt::kDstOut      : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_DstOut>>(fill_type);
    case CompOpExt::kDstAtop     : return get_fill_func_f32<Float::CompOp_TypeB<Float::Formula_DstAtop>>(fill_type);
    case CompOpExt::kXor         : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_Xor>>(fill_type);
    case CompOpExt::kPlus        : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_Plus>>(fill_type);
    case CompOpExt::kMinus       : return get_fill_func_f32<Float::CompOp_TypeB<Float::Formula_Minus>>(fill_type);
    case CompOpExt::kModulate    : return get_fill_func_f32<Float::CompOp_TypeB<Float::Formula_Modulate>>(fill_type);
    case CompOpExt::kMultiply    : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_Multiply>>(fill_type);
    case CompOpExt::kScreen      : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_Screen>>(fill_type);
    case CompOpExt::kOverlay     : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_Overlay>>(fill_type);
    case CompOpExt::kDarken      : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_Darken>>(fill_type);
    case CompOpExt::kLighten     : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_Lighten>>(fill_type);
    case CompOpExt::kColorDodge  : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_ColorDodge>>(fill_type);
    case CompOpExt::kColorBurn   : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_ColorBurn>>(fill_type);
    case CompOpExt::kLinearBurn  : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_LinearBurn>>(fill_type);
    case CompOpExt::kLinearLight : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_LinearLight>>(fill_type);
    case CompOpExt::kPinLight    : return get_fill_func_f32<Float::CompOp_TypeB<Float::Formula_PinLight>>(fill_type);
    case CompOpExt::kHardLight   : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_HardLight>>(fill_type);
    case CompOpExt::kSoftLight   : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_SoftLight>>(fill_type);
    case CompOpExt::kDifference  : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_Difference>>(fill_type);
    case CompOpExt::kExclusion   : return get_fill_func_f32<Float::CompOp_TypeA<Float::Formula_Exclusion>>(fill_type);
    default                      : return nullptr;
  }
}

template<FormatExt kFormat>
static BL_INLINE FetchFunc get_fetch_pattern_func_f32(FetchType fetch_type) noexcept {
  switch (fetch_type) {
    case FetchType::kPatternAlignedBlit: return Float::fetch_pattern_blit<kFormat>;
    case FetchType::kPatternAlignedPad : return Float::fetch_pattern_aligned<kFormat>;
    case FetchType::kPatternAffineNNAny: return Float::fetch_pattern_nearest<kFormat>;
    case FetchType::kPatternAffineBIAny: return Float::fetch_pattern_bilinear<kFormat>;
    default                            : return nullptr;
  }
}

static BL_INLINE FetchFunc get_fetch_func_f32(FetchType fetch_type, FormatExt src_format) noexcept {
  switch (fetch_type) {
    case FetchType::kSolid              : return Float::fetch_solid;
    case FetchType::kGradientLinearNNPad: return Float::fetch_gradient_linear;
    case FetchType::kGradientRadialNNPad: return Float::fetch_gradient_radial;
    case FetchType::kGradientConicNN    : return Float::fetch_gradient_conic;
    default                             : break;
  }

  switch (src_format) {
    case FormatExt::kPRGB128F: return get_fetch_pattern_func_f32<FormatExt::kPRGB128F>(fetch_type);
    case FormatExt::kPRGB32  : return get_fetch_pattern_func_f32<FormatExt::kPRGB32>(fetch_type);
    case FormatExt::kXRGB32  : return get_fetch_pattern_func_f32<FormatExt::kXRGB32>(fetch_type);
    case FormatExt::kA8      : return get_fetch_pattern_func_f32<FormatExt::kA8>(fetch_type);
    default                  : return nullptr;
  }
}

static BLResult BL_CDECL bl_pipe_float_runtime_get(PipeRuntime* self_, uint32_t signature, DispatchData* dispatch_data, PipeLookupCache* cache) noexcept {
  bl_unused(self_);

  Signature s{signature};
  FillFunc fill_func = nullptr;
  FetchFunc fetch_func = nullptr;

  if (s.dst_format() == FormatExt::kPRGB128F) {
    fill_func = get_comp_op_fill_func_f32(s.comp_op(), s.fill_type());
    fetch_func = get_fetch_func_f32(s.fetch_type(), s.src_format());
  }

  if (!fill_func || !fetch_func)
    return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

  dispatch_data->init(fill_func, fetch_func);

  if (cache)
    cache->store(signature, dispatch_data);

  return BL_SUCCESS;
}

PipeFloatRuntime::PipeFloatRuntime() noexcept {
  // Setup the `PipeRuntime` base.
  _runtime_type = PipeRuntimeType::kStatic;
  _runtime_flags = PipeRuntimeFlags::kNone;
  _runtime_size = uint16_t(sizeof(PipeFloatRuntime));

  // PipeFloatRuntime destructor - never called.
  _destroy = nullptr;

  // PipeFloatRuntime interface - used by the rendering context and `PipeProvider`.
  _funcs.test = bl_pipe_float_runtime_get;
  _funcs.get = bl_pipe_float_runtime_get;
}

PipeFloatRuntime::~PipeFloatRuntime() noexcept {}

} // {bl::Pipeline}

// FloatPipelineRuntime - Runtime Registration
// ===========================================

void bl_float_pipeline_rt_init(BLRuntimeContext* rt) noexcept {
  bl_unused(rt);

  bl::Pipeline::PipeFloatRuntime::_global.init();
}
