// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>
#include <blend2d/core/runtime_p.h>
#include <blend2d/pipeline/float/f32pipefuncs_p.h>
#include <blend2d/pipeline/float/f32piperuntime_p.h>

namespace bl::Pipeline {

// FloatPipelineRuntime - Globals
// ==============================

Wrap<PipeFloatRuntime> PipeFloatRuntime::_global;

// FloatPipelineRuntime - Get
// ==========================

Float::PipeFuncs BL_CDECL Float::get_pipe_funcs(Signature signature) noexcept {
  return select_pipe_funcs(signature);
}

static BLResult BL_CDECL bl_pipe_float_runtime_get(PipeRuntime* self_, uint32_t signature, DispatchData* dispatch_data, PipeLookupCache* cache) noexcept {
  PipeFloatRuntime* self = static_cast<PipeFloatRuntime*>(self_);
  Float::PipeFuncs funcs = self->_get_pipe_funcs(Signature{signature});

  if (!funcs.fill_func || !funcs.fetch_func)
    return bl_make_error(BL_ERROR_NOT_IMPLEMENTED);

  dispatch_data->init(funcs.fill_func, funcs.fetch_func);

  if (cache)
    cache->store(signature, dispatch_data);

  return BL_SUCCESS;
}

PipeFloatRuntime::PipeFloatRuntime(Float::GetPipeFuncs get_pipe_funcs) noexcept
  : _get_pipe_funcs(get_pipe_funcs) {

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
  // Maybe unused, if no architecture dependent optimizations are available.
  bl_unused(rt);

  bl::Pipeline::Float::GetPipeFuncs get_pipe_funcs = bl::Pipeline::Float::get_pipe_funcs;

#ifdef BL_BUILD_OPT_AVX2
  if (bl_runtime_has_avx2(rt)) {
    get_pipe_funcs = bl::Pipeline::Float::get_pipe_funcs_avx2;
  }
#endif

  bl::Pipeline::PipeFloatRuntime::_global.init(get_pipe_funcs);
}
