// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#ifndef BLEND2D_PIPELINE_FLOAT_F32FILL_P_H_INCLUDED
#define BLEND2D_PIPELINE_FLOAT_F32FILL_P_H_INCLUDED

#include <blend2d/pipeline/pipedefs_p.h>
#include <blend2d/pipeline/float/f32compop_p.h>
#include <blend2d/pipeline/float/f32pixel_p.h>
#include <blend2d/pipeline/float/f32simd_p.h>
#include <blend2d/support/bitops_p.h>
#include <blend2d/support/intops_p.h>
#include <blend2d/support/ptrops_p.h>

//! \cond INTERNAL
//! \addtogroup blend2d_pipeline_float
//! \{

namespace bl::Pipeline::Float {
namespace {

// NOTE: Fillers only depend on geometry, pixels are processed by a compositor. There are two - `SpanCompositor`, which
// is used by floating point targets, and `SpanCompositor8bpc` (see `f32fill8bpc_p.h`).

//! Fetches and composites horizontal spans, at most \ref kMaxSpanSize pixels at a time.
template<typename CompOp>
struct SpanCompositor {
  const ContextData* ctx_data;
  const void* fetch_data;

  //! Converts alpha passed to a pipeline to [0, 1] range.
  static BL_INLINE float alpha_of(const PipeValue32& alpha) noexcept { return alpha.f; }
  //! Converts a constant mask to [0, 1] range.
  static BL_INLINE float mask_of(uint32_t value) noexcept { return bl_bit_cast<float>(value); }

  BL_INLINE void fetch(F32Pixel* out, size_t x, uint32_t y, size_t n) const noexcept {
    ctx_data->fetch_func(ctx_data, fetch_data, out, int(x), int(y), n);
  }

  //! Composites `n` pixels, which share the same mask `m`.
  BL_INLINE void composite_cspan(uint8_t* dst_line, size_t x, uint32_t y, size_t n, float m) const noexcept {
    F32Pixel src[kMaxSpanSize];
    uint8_t* dst = dst_line + x * sizeof(F32Pixel);

    while (n) {
      size_t count = bl_min(n, kMaxSpanSize);
      fetch(src, x, y, count);

      size_t i = 0;
      if (m == 1.0f) {
#if defined(BL_TARGET_OPT_AVX2)
        for (; i + 2u <= count; i += 2, dst += sizeof(F32Pixel) * 2u)
          store_f32x8(dst, CompOp::op(load_f32x8(dst), load_f32x8(&src[i])));
#endif
        for (; i < count; i++, dst += sizeof(F32Pixel))
          store_f32x4(dst, CompOp::op(load_f32x4(dst), load_f32x4(&src[i])));
      }
      else {
#if defined(BL_TARGET_OPT_AVX2)
        for (; i + 2u <= count; i += 2, dst += sizeof(F32Pixel) * 2u)
          store_f32x8(dst, CompOp::op(load_f32x8(dst), load_f32x8(&src[i]), splat<F32x8>(m)));
#endif
        for (; i < count; i++, dst += sizeof(F32Pixel))
          store_f32x4(dst, CompOp::op(load_f32x4(dst), load_f32x4(&src[i]), splat<F32x4>(m)));
      }

      x += count;
      n -= count;
    }
  }

  //! Composites `n` pixels, each having its own mask - `n` cannot be greater than \ref kMaxSpanSize.
  BL_INLINE void composite_vspan(uint8_t* dst_line, size_t x, uint32_t y, size_t n, const float* m) const noexcept {
    F32Pixel src[kMaxSpanSize];
    uint8_t* dst = dst_line + x * sizeof(F32Pixel);

    fetch(src, x, y, n);

    size_t i = 0;
#if defined(BL_TARGET_OPT_AVX2)
    for (; i + 2u <= n; i += 2, dst += sizeof(F32Pixel) * 2u)
      store_f32x8(dst, CompOp::op(load_f32x8(dst), load_f32x8(&src[i]), load_2x_mask(m + i)));
#endif
    for (; i < n; i++, dst += sizeof(F32Pixel))
      store_f32x4(dst, CompOp::op(load_f32x4(dst), load_f32x4(&src[i]), splat<F32x4>(m[i])));
  }
};

struct FillBoxA {
  template<typename Compositor>
  static BL_INLINE void fill(ContextData* ctx_data, const void* fill_data_, const Compositor& compositor) noexcept {
    const FillData::BoxA* fill_data = static_cast<const FillData::BoxA*>(fill_data_);
    float alpha = Compositor::alpha_of(fill_data->alpha);

    uint32_t y0 = uint32_t(fill_data->box.y0);
    uint32_t y1 = uint32_t(fill_data->box.y1);
    size_t x0 = uint32_t(fill_data->box.x0);
    size_t w = uint32_t(fill_data->box.x1) - x0;

    intptr_t dst_stride = ctx_data->dst.stride;
    uint8_t* dst_line = static_cast<uint8_t*>(ctx_data->dst.pixel_data) + intptr_t(y0) * dst_stride;

    for (uint32_t y = y0; y < y1; y++, dst_line += dst_stride)
      compositor.composite_cspan(dst_line, x0, y, w, alpha);
  }
};

struct FillMask {
  template<typename Compositor>
  static BL_INLINE void fill(ContextData* ctx_data, const void* fill_data_, const Compositor& compositor) noexcept {
    const FillData::Mask* fill_data = static_cast<const FillData::Mask*>(fill_data_);

    uint32_t y0 = uint32_t(fill_data->box.y0);
    uint32_t y1 = uint32_t(fill_data->box.y1);

    intptr_t dst_stride = ctx_data->dst.stride;
    uint8_t* dst_line = static_cast<uint8_t*>(ctx_data->dst.pixel_data) + intptr_t(y0) * dst_stride;

    MaskCommand* cmd = fill_data->mask_command_data;
    float alpha = Compositor::alpha_of(fill_data->alpha);

    for (uint32_t y = y0; y < y1; y++, dst_line += dst_stride) {
      MaskCommand* cmd_begin = cmd;

      for (; cmd->type() != MaskCommandType::kEndOrRepeat; cmd++) {
        size_t x = cmd->x0();
        size_t n = cmd->x1() - x;

        if (cmd->is_const_mask()) {
          compositor.composite_cspan(dst_line, x, y, n, Compositor::mask_of(cmd->mask_value()));
        }
        else {
          // Masks that already include alpha are only used by 8-bit targets.
          float mask_alpha = cmd->type() == MaskCommandType::kVMaskA8WithGA ? 1.0f : alpha;
          composite_a8_span(compositor, dst_line, x, y, n, static_cast<const uint8_t*>(cmd->mask_data()), mask_alpha);

          // Advance the mask in case that the command is repeated.
          cmd->_value.data += cmd->_mask_advance;
        }
      }

      uint32_t repeat_count = cmd->repeat_count() - 1u;
      cmd->update_repeat_count(repeat_count);
      cmd = repeat_count ? cmd_begin : cmd + 1;
    }
  }

  template<typename Compositor>
  static BL_INLINE void composite_a8_span(const Compositor& compositor, uint8_t* dst_line, size_t x, uint32_t y, size_t n, const uint8_t* a8, float alpha) noexcept {
    float masks[kMaxSpanSize];

    while (n) {
      size_t count = bl_min(n, kMaxSpanSize);
      for (size_t i = 0; i < count; i++)
        masks[i] = float(a8[i]) / 255.0f * alpha;
      compositor.composite_vspan(dst_line, x, y, count, masks);

      a8 += count;
      x += count;
      n -= count;
    }
  }
};

//! Iterates runs of consecutive ones of a single scanline of a shadow bit-buffer.
//!
//! The iterator zeroes all BitWords it visits as the buffer must be zero after the pipeline is done with it.
class BitRunIterator {
public:
  using BitOps = PrivateBitWordOps;
  static constexpr size_t kNumBits = BitOps::kNumBits;

  BLBitWord* _ptr;
  BLBitWord* _end;
  BLBitWord _bit_word = 0;
  //! Index of the first bit of the next BitWord.
  size_t _next_index = 0;

  BL_INLINE BitRunIterator(BLBitWord* ptr, BLBitWord* end) noexcept
    : _ptr(ptr),
      _end(end) {}

  BL_INLINE void _advance() noexcept {
    _bit_word = *_ptr;
    *_ptr++ = 0;
    _next_index += kNumBits;
  }

  //! Matches the next [start, end) run, returns false if there are no more runs.
  BL_INLINE bool next(size_t& start, size_t& end) noexcept {
    while (!_bit_word) {
      if (_ptr == _end)
        return false;
      _advance();
    }

    size_t i = BitOps::count_zeros_from_start(_bit_word);
    start = _next_index - kNumBits + i;

    // All bits before `i` are zero, so this inverts the run and everything that follows it.
    BLBitWord inverted = _bit_word ^ BitOps::shift_to_end(BitOps::ones(), i);
    while (!inverted) {
      if (_ptr == _end) {
        _bit_word = 0;
        end = _next_index;
        return true;
      }
      _advance();
      inverted = _bit_word ^ BitOps::ones();
    }

    i = BitOps::count_zeros_from_start(inverted);
    end = _next_index - kNumBits + i;
    _bit_word &= BitOps::shift_to_end(BitOps::ones(), i);
    return true;
  }
};

struct FillAnalytic {
  //! Full coverage of a pixel - cells have the same format as cells used by 8-bit pipelines, which means that they hold
  //! twice the area in subpixels, which are `1 << A8Info::kShift` in each direction. The rasterizer uses more precise
  //! coordinates if the target is floating point, but it rounds the area to this format.
  static constexpr uint32_t kFullCoverageShift = A8Info::kShift * 2u + 1u;
  static constexpr uint32_t kFullCoverage = 1u << kFullCoverageShift;

  //! Calculates a mask from accumulated coverage `cov`, which is biased by \ref kFullCoverage.
  //!
  //! \note Coverage is an integer that has at most 18 significant bits, so the conversion to float is always exact.
  static BL_INLINE float calc_mask(uint32_t cov, uint32_t fill_rule_mask, float mask_scale) noexcept {
    int32_t v = int32_t((cov & fill_rule_mask) - kFullCoverage);
    return float(bl_min(bl_abs(v), int32_t(kFullCoverage))) * mask_scale;
  }

  template<typename Compositor>
  static BL_INLINE void fill(ContextData* ctx_data, const void* fill_data_, const Compositor& compositor) noexcept {
    const FillData::Analytic* fill_data = static_cast<const FillData::Analytic*>(fill_data_);

    uint32_t y0 = uint32_t(fill_data->box.y0);
    uint32_t y1 = uint32_t(fill_data->box.y1);
    size_t x_end = uint32_t(fill_data->box.x1);

    intptr_t dst_stride = ctx_data->dst.stride;
    uint8_t* dst_line = static_cast<uint8_t*>(ctx_data->dst.pixel_data) + intptr_t(y0) * dst_stride;

    BLBitWord* bit_line = fill_data->bit_top_ptr;
    uint32_t* cell_line = fill_data->cell_top_ptr;

    // The provided mask is designed for 8-bit pipelines, which discard `kShift + 1` low bits of coverage before the
    // mask is applied - these bits are kept here, so extend the mask to keep them as well.
    constexpr uint32_t kDiscardedBits = A8Info::kShift + 1u;
    uint32_t fill_rule_mask = (fill_data->fill_rule_mask << kDiscardedBits) | ((1u << kDiscardedBits) - 1u);

    float mask_scale = Compositor::alpha_of(fill_data->alpha) * (1.0f / float(kFullCoverage));
    float masks[kMaxSpanSize];

    for (uint32_t y = y0; y < y1; y++) {
      BLBitWord* bit_line_end = PtrOps::offset(bit_line, fill_data->bit_stride);
      BitRunIterator it(bit_line, bit_line_end);

      uint32_t cov = kFullCoverage;
      float m = 0.0f;

      size_t x = 0;
      size_t run_start, run_end;

      while (it.next(run_start, run_end)) {
        // The gap between two runs has no cells, so all its pixels have the same mask.
        run_start *= BL_PIPE_PIXELS_PER_ONE_BIT;
        if (m != 0.0f)
          compositor.composite_cspan(dst_line, x, y, run_start - x, m);

        // The end of the run must be clamped as the width of the target doesn't have to be a multiple of pixels per bit.
        // It's also possible that the run starts at `x_end` (a clipped vertical line at the end of the raster), which is
        // valid - there is nothing to composite in such case, but the cell still has to be zeroed.
        x = run_start;
        run_end = bl_max(bl_min(run_end * BL_PIPE_PIXELS_PER_ONE_BIT, x_end), run_start);

        while (x < run_end) {
          size_t n = bl_min(run_end - x, kMaxSpanSize);
          for (size_t i = 0; i < n; i++) {
            cov += cell_line[x + i];
            cell_line[x + i] = 0;
            masks[i] = calc_mask(cov, fill_rule_mask, mask_scale);
          }
          compositor.composite_vspan(dst_line, x, y, n, masks);
          x += n;
        }

        // The rasterizer always writes two adjacent cells, but only marks the first one, so there is one more cell.
        cov += cell_line[x];
        cell_line[x] = 0;
        m = calc_mask(cov, fill_rule_mask, mask_scale);

        if (x >= x_end)
          break;
      }

      dst_line += dst_stride;
      bit_line = bit_line_end;
      cell_line = PtrOps::offset(cell_line, fill_data->cell_stride);
    }
  }
};

//! Fill function of floating point targets.
template<typename Filler, typename CompOp>
static void BL_CDECL fill_func_f32(ContextData* ctx_data, const void* fill_data, const void* fetch_data) noexcept {
  Filler::fill(ctx_data, fill_data, SpanCompositor<CompOp>{ctx_data, fetch_data});
}

} // {anonymous}
} // {bl::Pipeline::Float}

//! \}
//! \endcond

#endif // BLEND2D_PIPELINE_FLOAT_F32FILL_P_H_INCLUDED
