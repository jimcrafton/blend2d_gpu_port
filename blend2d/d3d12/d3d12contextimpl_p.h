// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_D3D12_D3D12CONTEXTIMPL_P_H_INCLUDED
#define BLEND2D_D3D12_D3D12CONTEXTIMPL_P_H_INCLUDED

#include <blend2d/core/api-internal_p.h>
#include <blend2d/core/context_p.h>
#include <blend2d/core/font.h>
#include <blend2d/core/glyphbuffer.h>
#include <blend2d/core/gradient.h>
#include <blend2d/core/image.h>
#include <blend2d/core/path.h>
#include <blend2d/core/pattern.h>
#include <blend2d/d3d12/d3d12surface_p.h>

#if defined(BL_BUILD_OPT_GPU_D3D12)

//! \cond INTERNAL
//! \addtogroup blend2d_d3d12_impl
//! \{

//! Maximum number of states `save()` can stack.
static constexpr uint32_t BL_D3D12_CONTEXT_MAX_SAVED_STATES = 128u;

//! Capacity (segments) of the flatten pass of one draw call, 16 bytes each. The capacity of a draw is the exact upper
//! bound of its path (`lines + 256 * curves`) when that is smaller.
static constexpr uint32_t BL_D3D12_CONTEXT_MAX_SEGMENTS = 1u << 20;

//! Capacity (segment indexes) of the binning pass of one draw call, 4 bytes each.
static constexpr uint32_t BL_D3D12_CONTEXT_MAX_BIN_ENTRIES = 1u << 23;

//! Solid style as set by the user (kept for `get_style()`) and its premultiplied form used by the shader.
struct BLD3D12Style {
  //! Premultiplied `0xAARRGGBB`, global and style alpha are not applied.
  uint32_t prgb32;
  //! Original value, which member is valid depends on the style type (`RGBA32`, `RGBA64` or `RGBA`).
  uint32_t rgba32;
  uint64_t rgba64;
  float rgba[4];
  //! Valid when the style type is `BL_OBJECT_TYPE_PATTERN` (a strong reference, copying the style shares it).
  BLPattern pattern;
  //! Valid when the style type is `BL_OBJECT_TYPE_GRADIENT` (a strong reference, copying the style shares it).
  BLGradient gradient;
  //! `BLContextStyleTransformMode` the pattern or gradient was set with.
  uint8_t transform_mode;
};

//! State stored by `save()`.
struct BLD3D12SavedState {
  //! `UINT64_MAX` unless `save()` was given a cookie.
  uint64_t state_id;
  BLContextHints hints;
  uint8_t comp_op;
  uint8_t fill_rule;
  uint8_t style_type[2];
  double global_alpha;
  double style_alpha[2];
  BLApproximationOptions approximation_options;
  BLMatrix2D meta_transform;
  BLMatrix2D user_transform;
  BLD3D12Style style[2];
  //! Clip box in device pixels, its exact device-space box and edge fractions (see `BLD3D12ContextImpl`).
  BLBoxI clip_box;
  BLBox clip_box_d;
  uint32_t clip_frac;
  //! Initialized weakly (shares the dash array) by `save()`, destroyed when the state is discarded.
  BLStrokeOptionsCore stroke_options;
};

//! Direct3D 12 compute rendering context implementation (GPU accelerated).
class BLD3D12ContextImpl : public BLContextImpl {
public:
  BL_NONCOPYABLE(BLD3D12ContextImpl)

  //! \name Members
  //! \{

  //! The current state of the rendering context, the `BLContextState` part is public.
  BLContextState internal_state;

  //! Destination image, referenced like the raster context does: it is not reference counted, but `writer_count` of
  //! the image is incremented, so the image stays mutable and the pixels stay valid until the context is destroyed.
  BLImageCore dst_image;

  //! Pixel data of `dst_image`, valid while `dst_image` is attached.
  BLImageData dst_data;

  //! Device, queue, transient memory, pipelines, render target and batches. Borrowed from the user's surface, or a
  //! private one (`owns_surface`) when the context was created for an image.
  BLD3D12SurfaceImpl* surface;

  //! True when `surface` was created by this context and is deleted with it.
  bool owns_surface;

  //! Reused path storage, so a draw doesn't allocate once the paths reached their working size.
  BLPath device_path;
  BLPath stroke_path;

  //! Reused by text operations to shape text into a glyph run (does not allocate once it reached its working size).
  BLGlyphBuffer glyph_buffer;

  //! Fill and stroke styles indexed by `BLContextStyleSlot`.
  BLD3D12Style style[2];

  //! Current clip box in device pixels, within the target. An empty box (all zero) clips everything away. With
  //! fractional edges it is the box of the pixels the clip touches (Task 6.14).
  BLBoxI clip_box;

  //! The clip in device space as the CPU context keeps it (`final_clip_box_d`): intersections are made with it, and
  //! `clip_box` / `clip_frac` are derived from it with the CPU's 24.8 fixed point truncation.
  BLBox clip_box_d;

  //! Fractions of the edges of `clip_box_d` in 1/256 px (`BLD3D12RasterParams::clip_frac`), zero when aligned.
  uint32_t clip_frac;

  //! Stack of saved states, `internal_state.saved_state_count` of them are in use.
  BLD3D12SavedState saved_states[BL_D3D12_CONTEXT_MAX_SAVED_STATES];
  uint64_t next_state_id;
  uint64_t origin_id;

  //! `BLContextErrorFlags` of every draw, clear and flush that failed since the context began (`accumulated_error_flags`
  //! property, Task 6.16). Unlike the raster context, which only accumulates failures found while rendering
  //! asynchronously, this also records failures the calls returned, so a caller that ignores results can still tell.
  uint32_t accumulated_error_flags;

  //! \}

  //! \name Construction & Destruction
  //! \{

  BL_INLINE BLD3D12ContextImpl(BLContextVirt* virt_in) noexcept
    : internal_state {},
      dst_image {},
      dst_data {},
      surface(nullptr),
      owns_surface(false),
      style {},
      clip_box {},
      next_state_id(0),
      origin_id(0),
      accumulated_error_flags(0) {

    virt = virt_in;
    context_type = BL_CONTEXT_TYPE_D3D12;
    state = &internal_state;

    bl::ContextInternal::init_state(&internal_state);
    internal_state.final_transform.reset();
  }

  BL_INLINE ~BLD3D12ContextImpl() noexcept {}

  //! \}
};

//! \}
//! \endcond

#endif // BL_BUILD_OPT_GPU_D3D12

#endif // BLEND2D_D3D12_D3D12CONTEXTIMPL_P_H_INCLUDED
