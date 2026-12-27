// This file is part of Blend2D project <https://blend2d.com>
//
// See blend2d.h or LICENSE.md for license and copyright information
// SPDX-License-Identifier: Zlib

#include <blend2d/core/api-build_p.h>
#include <blend2d/core/compopinfo_p.h>
#include <blend2d/core/compopsimplifyimpl_p.h>

namespace bl {

struct CompOpInfoGen {
  #define F(VALUE) CompOpFlags::VALUE

  static constexpr CompOpInfo value(size_t op) noexcept {
    return CompOpInfo { uint16_t(
      op == size_t(CompOpExt::kSrcOver)     ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kSrcCopy)     ? F(kTypeB) | F(kNone) | F(kNone) | F(kSc)   | F(kSa)   | F(kNone)       | F(kNone)       :
      op == size_t(CompOpExt::kSrcIn)       ? F(kTypeB) | F(kNone) | F(kDa)   | F(kSc)   | F(kSa)   | F(kNopIfDaEq0) | F(kNone)       :
      op == size_t(CompOpExt::kSrcOut)      ? F(kTypeB) | F(kNone) | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNone)       :
      op == size_t(CompOpExt::kSrcAtop)     ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNopIfDaEq0) | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kDstOver)     ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNopIfDaEq1) | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kDstCopy)     ? F(kTypeC) | F(kDc)   | F(kDa)   | F(kNone) | F(kNone) | F(kNop)        | F(kNop)        :
      op == size_t(CompOpExt::kDstIn)       ? F(kTypeB) | F(kDc)   | F(kDa)   | F(kNone) | F(kSa)   | F(kNone)       | F(kNopIfSaEq1) :
      op == size_t(CompOpExt::kDstOut)      ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kNone) | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kDstAtop)     ? F(kTypeB) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNone)       :
      op == size_t(CompOpExt::kXor)         ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kClear)       ? F(kTypeC) | F(kNone) | F(kNone) | F(kNone) | F(kNone) | F(kNopIfDaEq0) | F(kNone)       :

      op == size_t(CompOpExt::kPlus)        ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kMinus)       ? F(kTypeC) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kModulate)    ? F(kTypeB) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNopIfDaEq0) | F(kNone)       :
      op == size_t(CompOpExt::kMultiply)    ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNopIfDaEq0) | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kScreen)      ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kOverlay)     ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kDarken)      ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kLighten)     ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kColorDodge)  ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kColorBurn)   ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kLinearBurn)  ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kLinearLight) ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kPinLight)    ? F(kTypeC) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kHardLight)   ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kSoftLight)   ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kDifference)  ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :
      op == size_t(CompOpExt::kExclusion)   ? F(kTypeA) | F(kDc)   | F(kDa)   | F(kSc)   | F(kSa)   | F(kNone)       | F(kNopIfSaEq0) :

      op == size_t(CompOpExt::kAlphaInv)    ? F(kTypeC) | F(kNone) | F(kDa)   | F(kNone) | F(kNone) | F(kNone)       | F(kNone)       : F(kNone)
    ) };
  }

  #undef F
};

const LookupTable<CompOpInfo, uint32_t(CompOpExt::kMaxValue) + 1> comp_op_info_table =
  make_lookup_table<CompOpInfo, uint32_t(CompOpExt::kMaxValue) + 1, CompOpInfoGen>();

struct CompOpSimplifyInfoGen {
  // Function called by the table generator, decomposes the parameters and passes them to the simplifier.
  static constexpr CompOpSimplifyInfo value(size_t index) noexcept {
    return CompOpSimplifyInfoImpl::simplify(
      CompOpExt(uint32_t((index / kFormatExtCount)) % kCompOpExtCount),
      FormatExt(index / (kCompOpExtCount * kFormatExtCount)),
      FormatExt(index % kFormatExtCount));
  }
};

template<bl::FormatExt Dst>
struct CompOpSimplifyInfoRecordSetGen {
  // Function called by the table generator, decomposes the parameters and passes them to the simplifier.
  static constexpr CompOpSimplifyInfo value(size_t index) noexcept {
    return CompOpSimplifyInfoImpl::simplify(CompOpExt(index / kFormatExtCount), Dst, FormatExt(index % kFormatExtCount));
  }
};

static_assert(BL_FORMAT_MAX_VALUE == 4u, "Don't forget to add new formats to comp_op_simplify_info_table");

// HACK: MSVC doesn't honor constexpr functions and sometimes outputs initialization
//       code even when the expression can be calculated at compile time. To fix this
//       we go through an additional constexpr to force the compiler to always generate
//       our lookup tables at compile time.
//
// Additionally, if there is a mistake leading to recursion the compiler would catch it
// at compile-time instead of hitting it at runtime during initialization.
static constexpr const CompOpSimplifyInfoTable comp_op_simplify_info_table_ = {{
  make_lookup_table<CompOpSimplifyInfo, kCompOpSimplifyRecordSize, CompOpSimplifyInfoRecordSetGen<FormatExt(0)>>(),
  make_lookup_table<CompOpSimplifyInfo, kCompOpSimplifyRecordSize, CompOpSimplifyInfoRecordSetGen<FormatExt(1)>>(),
  make_lookup_table<CompOpSimplifyInfo, kCompOpSimplifyRecordSize, CompOpSimplifyInfoRecordSetGen<FormatExt(2)>>(),
  make_lookup_table<CompOpSimplifyInfo, kCompOpSimplifyRecordSize, CompOpSimplifyInfoRecordSetGen<FormatExt(3)>>(),
  make_lookup_table<CompOpSimplifyInfo, kCompOpSimplifyRecordSize, CompOpSimplifyInfoRecordSetGen<FormatExt(4)>>()
}};
const CompOpSimplifyInfoTable comp_op_simplify_info_table = comp_op_simplify_info_table_;

// Floating point destination must not use simplifications that are only valid for 8-bit formats.
static constexpr CompOpSimplifyInfo simplify_f32(CompOpExt comp_op, FormatExt src) noexcept {
  return CompOpSimplifyInfoImpl::simplify(comp_op, FormatExt::kPRGB128F, src);
}

static_assert(simplify_f32(CompOpExt::kSrcOver, FormatExt::kPRGB128F).comp_op() == CompOpExt::kSrcOver, "SRC_OVER must be kept");
static_assert(simplify_f32(CompOpExt::kSrcOver, FormatExt::kFRGB128F).comp_op() == CompOpExt::kSrcCopy, "Opaque SRC_OVER is SRC_COPY");
static_assert(simplify_f32(CompOpExt::kSrcOver, FormatExt::kZERO128F).comp_op() == CompOpExt::kDstCopy, "Zero SRC_OVER is NOP");
static_assert(simplify_f32(CompOpExt::kPlus, FormatExt::kFRGB128F).comp_op() == CompOpExt::kPlus, "PLUS must be kept");
static_assert(simplify_f32(CompOpExt::kPlus, FormatExt::kFRGB128F).src_format() == FormatExt::kPRGB128F, "Solids are PRGB128F");
static_assert(simplify_f32(CompOpExt::kSrcOver, FormatExt::kXRGB32).src_format() == FormatExt::kXRGB32, "Images keep their format");
static_assert(simplify_f32(CompOpExt::kClear, FormatExt::kPRGB128F).solid_id() == CompOpSolidId::kTransparent, "CLEAR uses transparent source");

// Floating point images drawn into 8-bit destinations use floating point pipelines, which are selected by the source format.
static constexpr CompOpSimplifyInfo simplify_f32_source(CompOpExt comp_op, FormatExt dst) noexcept {
  return CompOpSimplifyInfoImpl::simplify(comp_op, dst, FormatExt::kPRGB128F);
}

static_assert(simplify_f32_source(CompOpExt::kSrcCopy, FormatExt::kXRGB32).src_format() == FormatExt::kPRGB128F, "Images keep their format");
static_assert(simplify_f32_source(CompOpExt::kSrcCopy, FormatExt::kXRGB32).dst_format() == FormatExt::kXRGB32, "Destination format must be kept");
static_assert(simplify_f32_source(CompOpExt::kDstOver, FormatExt::kXRGB32).comp_op() == CompOpExt::kDstOver, "Operators must be kept");
static_assert(simplify_f32_source(CompOpExt::kClear, FormatExt::kA8).src_format() == FormatExt::kPRGB32, "CLEAR uses 8-bit pipelines");

} // {bl}
