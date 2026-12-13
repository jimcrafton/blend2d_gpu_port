// Porter-Duff composition library (Task 3.3). Included by raster.hlsl, it declares no resources and no entry points.
//
// Pixels are premultiplied 0xAARRGGBB (the memory layout of BL_FORMAT_PRGB32). All math is 8 bit integer math and
// uses the same `div255` as Blend2D's reference pipeline, so results are expected to match the CPU within rounding.
//
// Every operator is the pair of factors (Fa, Fb) of the Porter-Duff equation `R = S * Fa + D * Fb`, selected from
// {0, 1, Da, Sa, 1 - Da, 1 - Sa}. A partial coverage mask `m` is applied afterwards as `D + (R - D) * m`, which is how
// Blend2D applies a mask to an operator that is not SRC_OVER (for SRC_OVER both formulations are identical).

#ifndef BLEND2D_D3D12_COMPOSITION_HLSL
#define BLEND2D_D3D12_COMPOSITION_HLSL

// Values match BLCompOp.
static const uint kCompOpSrcOver = 0;
static const uint kCompOpSrcCopy = 1;
static const uint kCompOpSrcIn = 2;
static const uint kCompOpSrcOut = 3;
static const uint kCompOpSrcAtop = 4;
static const uint kCompOpDstOver = 5;
static const uint kCompOpDstCopy = 6;
static const uint kCompOpDstIn = 7;
static const uint kCompOpDstOut = 8;
static const uint kCompOpDstAtop = 9;
static const uint kCompOpXor = 10;
static const uint kCompOpClear = 11;
static const uint kCompOpPlus = 12;

// Division by 255 with rounding, exact for x in [0, 65535 * 2].
uint bl_div255(uint x)
{
  return ((x + 128u) * 257u) >> 16;
}

// Selects the Porter-Duff factors of `op` (0..255, 255 is 1.0). Unknown operators behave like SRC_OVER, the host rejects
// them before dispatching.
void bl_pd_factors(uint op, uint sa, uint da, out uint fa, out uint fb)
{
  fa = 255u;
  fb = 255u - sa;

  switch (op) {
    case kCompOpSrcCopy: fa = 255u;       fb = 0u;        break;
    case kCompOpSrcIn:   fa = da;         fb = 0u;        break;
    case kCompOpSrcOut:  fa = 255u - da;  fb = 0u;        break;
    case kCompOpSrcAtop: fa = da;         fb = 255u - sa; break;
    case kCompOpDstOver: fa = 255u - da;  fb = 255u;      break;
    case kCompOpDstCopy: fa = 0u;         fb = 255u;      break;
    case kCompOpDstIn:   fa = 0u;         fb = sa;        break;
    case kCompOpDstOut:  fa = 0u;         fb = 255u - sa; break;
    case kCompOpDstAtop: fa = 255u - da;  fb = sa;        break;
    case kCompOpXor:     fa = 255u - da;  fb = 255u - sa; break;
    case kCompOpClear:   fa = 0u;         fb = 0u;        break;
    case kCompOpPlus:    fa = 255u;       fb = 255u;      break;
    default: break;
  }
}

// Composites premultiplied source `s` onto premultiplied destination `d` (no mask).
uint bl_composite(uint op, uint s, uint d)
{
  uint fa, fb;
  bl_pd_factors(op, s >> 24, d >> 24, fa, fb);

  uint result = 0;
  for (uint shift = 0; shift < 32; shift += 8) {
    uint sc = (s >> shift) & 255u;
    uint dc = (d >> shift) & 255u;
    uint rc = min(bl_div255(sc * fa + dc * fb), 255u);
    result |= rc << shift;
  }
  return result;
}

// Composites with a coverage mask `m` in [1, 255]. `opaque_dst` forces alpha to 255 (XRGB32 targets).
uint bl_composite_masked(uint op, uint s, uint d, uint m, bool opaque_dst)
{
  uint r;

  if (op == kCompOpPlus) {
    // PLUS saturates, so the order matters when the sum exceeds 255: Blend2D masks the source first,
    // Dca' = min(Dca + Sca.m, 1), which is not the same as blending the saturated result by the mask.
    r = 0;
    for (uint shift = 0; shift < 32; shift += 8) {
      uint sc = bl_div255(((s >> shift) & 255u) * m);
      uint dc = (d >> shift) & 255u;
      r |= min(sc + dc, 255u) << shift;
    }
    return opaque_dst ? (r | 0xFF000000u) : r;
  }

  r = bl_composite(op, s, d);

  if (m < 255u) {
    uint blended = 0;
    for (uint shift = 0; shift < 32; shift += 8) {
      uint rc = (r >> shift) & 255u;
      uint dc = (d >> shift) & 255u;
      blended |= bl_div255(rc * m + dc * (255u - m)) << shift;
    }
    r = blended;
  }

  return opaque_dst ? (r | 0xFF000000u) : r;
}

#endif // BLEND2D_D3D12_COMPOSITION_HLSL
