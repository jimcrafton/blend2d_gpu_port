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
    switch (s.comp_op()) {
      case CompOpExt::kSrcOver: fill_func = get_fill_func_f32<Float::CompOp_SrcOver>(s.fill_type()); break;
      case CompOpExt::kSrcCopy: fill_func = get_fill_func_f32<Float::CompOp_SrcCopy>(s.fill_type()); break;
      default: break;
    }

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
