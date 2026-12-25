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

//! Floating point pipeline runtime.
//!
//! Provides two-stage pipelines that render into \ref BL_FORMAT_PRGB128F targets. It's always used by rendering contexts
//! that have a floating point target regardless of whether JIT is enabled or not.
class PipeFloatRuntime : public PipeRuntime {
public:
  PipeFloatRuntime() noexcept;
  ~PipeFloatRuntime() noexcept;

  static Wrap<PipeFloatRuntime> _global;
};

} // {bl::Pipeline}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32PIPERUNTIME_P_H_INCLUDED
