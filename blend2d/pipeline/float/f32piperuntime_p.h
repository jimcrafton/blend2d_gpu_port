// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32PIPERUNTIME_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32PIPERUNTIME_P_H_INCLUDED

#include <blend2d/pipeline/pipedefs_p.h>
#include <blend2d/pipeline/piperuntime_p.h>
#include <blend2d/support/wrap_p.h>

//! \cond INTERNAL
//! \addtogroup blend2d_pipeline_float
//! \{

namespace bl::Pipeline {

namespace Float {

//! Functions of a two-stage pipeline, both are null if the pipeline is not implemented by floating point pipelines.
struct PipeFuncs {
  FillFunc fill_func;
  FetchFunc fetch_func;
};

typedef PipeFuncs (BL_CDECL* GetPipeFuncs)(Signature signature) noexcept;

//! Returns functions of a pipeline described by `signature`.
//!
//! The output of all variants is the same, so it doesn't depend on the CPU.
BL_HIDDEN PipeFuncs BL_CDECL get_pipe_funcs(Signature signature) noexcept;

#ifdef BL_BUILD_OPT_AVX2
BL_HIDDEN PipeFuncs BL_CDECL get_pipe_funcs_avx2(Signature signature) noexcept;
#endif

} // {Float}

//! Floating point pipeline runtime.
//!
//! Provides two-stage pipelines that render into \ref BL_FORMAT_PRGB128F targets. It's always used by rendering contexts
//! that have a floating point target regardless of whether JIT is enabled or not.
//!
//! It also provides pipelines that draw \ref BL_FORMAT_PRGB128F images into 8-bit targets. Rendering contexts that have
//! an 8-bit target only use this runtime for such images.
class PipeFloatRuntime : public PipeRuntime {
public:
  //! Selects functions for a signature, depends on features of the CPU.
  Float::GetPipeFuncs _get_pipe_funcs;

  explicit PipeFloatRuntime(Float::GetPipeFuncs get_pipe_funcs) noexcept;
  ~PipeFloatRuntime() noexcept;

  static Wrap<PipeFloatRuntime> _global;
};

} // {bl::Pipeline}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32PIPERUNTIME_P_H_INCLUDED
