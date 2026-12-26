// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_RASTER_RENDERTARGETINFO_P_H_INCLUDED
#define BLEND2D_RASTER_RENDERTARGETINFO_P_H_INCLUDED

#include <blend2d/raster/rasterdefs_p.h>
#include <blend2d/support/math_p.h>

//! \cond INTERNAL
//! \addtogroup blend2d_raster_engine_impl
//! \{

namespace bl::RasterEngine {

//! Rendering target information
//! Describes precision used for pixel blending and fixed point calculations of
//! a target pixel format.
struct RenderTargetInfo {
  //! Type of a pixel component.
  enum PixelComponentType : uint8_t {
    kPixelComponentUInt8 = 0,
    kPixelComponentUInt16 = 1,
    kPixelComponentFloat32 = 2,
    kPixelComponentCount = 3
  };

  //! Pixel component type, see \ref PixelComponentType.
  uint8_t pixel_component_type;
  //! Reserved for future use.
  uint8_t reserved[3];
  //! Full alpha value encoded the same way as alpha passed to pipelines (255, 65535, or bits representing 1.0f).
  uint32_t full_alpha_bits;
  //! Fixed point shift (able to multiply / divide by fp_scale).
  int fpShiftI;
  //! Fixed point scale as int (either 256, 4096, or 65536).
  int fpScaleI;
  //! Fixed point mask calculated as `fpScaleI - 1`.
  int fpMaskI;

  //! Full alpha (255, 65535, or 1.0) stored as `double`.
  double full_alpha_d;
  //! Fixed point scale as double (either 256.0, 4096.0, or 65536.0).
  double fp_scale_d;

  //! \name Accessors
  //! \{

  BL_INLINE_NODEBUG bool is_float() const noexcept { return pixel_component_type == kPixelComponentFloat32; }

  //! Encodes `alpha`, which must be in [0, full_alpha_d] range, to a representation used by pipelines.
  //!
  //! The encoded value is always zero if the alpha is zero (or too small to be representable).
  BL_INLINE uint32_t encode_alpha(double alpha) const noexcept {
    // NOTE: Adding a positive zero turns a negative zero, which has a non-zero representation, into a positive one.
    if (is_float())
      return bl_bit_cast<uint32_t>(float(alpha) + 0.0f);
    else
      return uint32_t(Math::round_to_int(alpha));
  }

  //! \}
};

extern const RenderTargetInfo render_target_info_by_component_type[RenderTargetInfo::kPixelComponentCount];

} // {bl::RasterEngine}

//! \}
//! \endcond

#endif // BLEND2D_RASTER_RENDERTARGETINFO_P_H_INCLUDED
