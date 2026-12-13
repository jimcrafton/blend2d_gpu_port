// Porter-Duff composition library (Task 3.3). Included by rastercommon.hlsl, it declares no resources and no entry
// points.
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

// Blend modes after PLUS (Task 6.12)
// ==================================
//
// Each operator transcribes the CPU pipeline (`v_mask_proc_rgba32_vec()` in pipeline/jit/compoppart.cpp, x86 code
// paths) instruction by instruction, so identical inputs give identical bytes: a pixel is four 16-bit lanes (B, G, R,
// A; `w` is alpha) and every lane operation wraps to 16 bits like the SIMD instruction it stands for. The float
// operators (COLOR_DODGE, COLOR_BURN, SOFT_LIGHT) follow the CPU's float sequence; GPU division and square root are
// not correctly rounded, so they can differ by one level.
//
// The host resolves the operator with Blend2D's simplification table first (see `bl_d3d12_resolve_comp_op()`), which
// may rewrite it and tells which variant the CPU runs:
//
//   * USE_SA / USE_DA: the source / destination has an alpha channel (the CPU's `has_sa()` / `has_da()`);
//   * SOLID: the source is a solid color, the CPU then has precomputed paths for constant coverage (MINUS, SCREEN);
//   * the solid id: the source is replaced by a constant (transparent, opaque black, opaque white).
//
// How coverage reaches the CPU decides the variant too. Runs of fully covered pixels are composited with a constant
// mask: none when the global alpha is 255, otherwise the alpha. Pixels of antialiased edges always have a mask (`m`
// may be 255 there). `bl_blend_masked()` takes `full`: the pixel's coverage before the alpha was complete.

static const uint kCompOpMinus = 13;
static const uint kCompOpModulate = 14;
static const uint kCompOpMultiply = 15;
static const uint kCompOpScreen = 16;
static const uint kCompOpOverlay = 17;
static const uint kCompOpDarken = 18;
static const uint kCompOpLighten = 19;
static const uint kCompOpColorDodge = 20;
static const uint kCompOpColorBurn = 21;
static const uint kCompOpLinearBurn = 22;
static const uint kCompOpLinearLight = 23;
static const uint kCompOpPinLight = 24;
static const uint kCompOpHardLight = 25;
static const uint kCompOpSoftLight = 26;
static const uint kCompOpDifference = 27;
static const uint kCompOpExclusion = 28;

// Flags of a resolved operator (bits 24..31 of a draw's raster dword), values match `BL_D3D12_COMP_FLAG_*`.
static const uint kCompFlagUseSa = 0x01u;
static const uint kCompFlagUseDa = 0x02u;
static const uint kCompFlagSolid = 0x04u;
static const uint kCompFlagSolidIdShift = 3u;

// Constant source of a solid id (CompOpSolidId: 1 = transparent, 2 = opaque black, 3 = opaque white).
uint bl_solid_id_source(uint solid_id)
{
  return solid_id == 1u ? 0u : solid_id == 2u ? 0xFF000000u : 0xFFFFFFFFu;
}

// 16-bit lane operations.
uint4 bl_u16_unpack(uint p) { return uint4(p & 255u, (p >> 8) & 255u, (p >> 16) & 255u, p >> 24); }
int4 bl_s16(uint4 v) { return asint(v << 16) >> 16; }
uint4 bl_add16(uint4 a, uint4 b) { return (a + b) & 0xFFFFu; }
uint4 bl_sub16(uint4 a, uint4 b) { return (a - b) & 0xFFFFu; }
uint4 bl_mul16(uint4 a, uint4 b) { return (a * b) & 0xFFFFu; }
uint4 bl_subs16(uint4 a, uint4 b) { return select(a > b, a - b, 0u); }
uint4 bl_shl16(uint4 a) { return (a << 1) & 0xFFFFu; }
uint4 bl_inv16(uint4 a) { return a ^ 255u; }
uint4 bl_div16(uint4 a) { return (((a + 128u) & 0xFFFFu) * 257u) >> 16; }
uint4 bl_alpha16(uint4 a) { return a.wwww; }
uint4 bl_zero_alpha16(uint4 a) { return uint4(a.xyz, 0u); }
uint4 bl_cmpgt16(uint4 a, uint4 b) { return select(bl_s16(a) > bl_s16(b), 0xFFFFu, 0u); }
uint4 bl_min_i16(uint4 a, uint4 b) { return select(bl_s16(a) < bl_s16(b), a, b); }
uint4 bl_max_i16(uint4 a, uint4 b) { return select(bl_s16(a) > bl_s16(b), a, b); }
uint4 bl_bic16(uint4 a, uint4 b) { return a & ~b & 0xFFFFu; }

// Byte-wise min / max of 16-bit lanes (the CPU's `v_min_u8` / `v_max_u8`).
uint4 bl_minmax_u8(uint4 a, uint4 b, bool is_max)
{
  uint4 lo = is_max ? max(a & 255u, b & 255u) : min(a & 255u, b & 255u);
  uint4 hi = is_max ? max(a >> 8, b >> 8) : min(a >> 8, b >> 8);
  return (hi << 8) | lo;
}

// Packs 16-bit lanes with signed saturation to 0..255 (the CPU's `packuswb`).
uint bl_u16_pack(uint4 v)
{
  uint4 c = uint4(clamp(bl_s16(v), 0, 255));
  return c.x | (c.y << 8) | (c.z << 16) | (c.w << 24);
}

// Integer part shared by COLOR_DODGE and COLOR_BURN: Dca.(1 - Sa) + Sca.(1 - Da), 16-bit lanes.
uint4 bl_dodge_burn_base(uint4 s, uint4 d)
{
  return bl_add16(bl_mul16(d, bl_inv16(bl_alpha16(s))), bl_mul16(s, bl_inv16(bl_alpha16(d))));
}

uint4 bl_color_dodge(uint4 s, uint4 d)
{
  // Dca' = min(Dca.Sa.Sa / max(Sa - Sca, 0.001), Sa.Da) + Sca.(1 - Da) + Dca.(1 - Sa)
  precise float4 sf = float4(s);
  precise float4 df = float4(d);
  precise float4 y = max(float4(sf.www - sf.xyz, sf.w), 0.001);
  precise float4 z = (df * sf.w) / y;
  z = z * y.w;
  z = min(z, z.w);
  uint4 t = uint4(z) & 0xFFFFu;
  return bl_div16(bl_add16(bl_dodge_burn_base(s, d), t));
}

uint4 bl_color_burn(uint4 s, uint4 d)
{
  // Dca' = Sa.Da - min(Sa.Da, (Da - Dca).Sa.Sa / max(Sca, 0.001)) + Sca.(1 - Da) + Dca.(1 - Sa)
  precise float4 sf = float4(s);
  precise float4 df = float4(d);
  precise float4 y = max(sf, 0.001);
  precise float4 z = df * sf.w;
  precise float xa = z.w;
  z = float4(xa - z.xyz, xa) / y;
  z = z * y.w;
  precise float x = z.w;
  z = min(z, x);
  z.w = 0.0;
  uint4 t = uint4(x - z) & 0xFFFFu;
  return bl_div16(bl_add16(bl_dodge_burn_base(s, d), t));
}

uint4 bl_soft_light(uint4 su, uint4 du)
{
  // Dc = Dca / Da
  // Dca' = Dca + Sca.(1 - Da) + (2.Sca - Sa).Da.F(Dc), F = Dc.(1 - Dc)                    if 2.Sca - Sa <= 0
  //                                                    4.Dc.(4.Dc.Dc + Dc - 4.Dc + 1) - Dc  if 4.Dc <= 1
  //                                                    sqrt(Dc) - Dc                          otherwise
  // Da'  = Da + Sa - Sa.Da
  const float k = 1.0 / 255.0;
  precise float4 s = float4(su) * k;
  precise float4 d = float4(du) * k;
  precise float4 x = s * d.w;
  precise float b = max(d.w, 0.001);
  precise float4 a = d / b;
  d = d + s;
  precise float sa = s.w;
  d = d - x;
  s = s + s;
  precise float4 y = a * 4.0;
  x = sqrt(a);
  s = s - sa;
  precise float4 z = mad(y, a, a);
  s = s * b;
  z = z - y;
  z = z + 1.0;
  z = z * y;
  z = select(y <= 1.0, z, x);
  z = z - a;
  precise float4 f = (1.0 - a) * a;
  z = select(s > 0.0, z, f);
  s.w = 0.0;
  d = d + s * z;
  d = d * 255.0;
  return uint4(clamp(int4(round(d)), 0, 255));
}

// Composites `s` onto `d` (premultiplied 0xAARRGGBB) with an operator after PLUS. `m` is the mask (1..255), `full` the
// pixel's coverage was complete before the global alpha (see the comment at the top of this section).
uint bl_blend_masked(uint op, uint flags, uint s_px, uint d_px, uint m, bool full, bool opaque_dst)
{
  const bool has_mask = !full || m != 255u;
  const bool use_da = (flags & kCompFlagUseDa) != 0;
  const bool solid_c_mask = full && (flags & kCompFlagSolid) != 0;

  // The CPU runs a solid color's constant mask loop as a variable mask (`is_loop_c_mask()`) even at full alpha, which
  // selects the variant with source alpha (measured: OVERLAY of an opaque color on XRGB32 rounds like that variant).
  bool use_sa = (flags & kCompFlagUseSa) != 0 || has_mask || solid_c_mask;

  uint4 s = bl_u16_unpack(s_px);
  uint4 d = bl_u16_unpack(d_px);
  uint4 vm = uint4(m, m, m, m);
  uint4 r = d;

  // MINUS and MODULATE blend with the destination by the mask; the others scale the source by it.
  const bool scales_source = op != kCompOpMinus && op != kCompOpModulate;
  const bool solid_screen = op == kCompOpScreen && solid_c_mask;
  if (has_mask && scales_source && !solid_screen)
    s = bl_div16(bl_mul16(s, vm));

  switch (op) {
    case kCompOpMinus: {
      if (!has_mask) {
        // Dca' = Clamp(Dca - Sca) + Sca.(1 - Da), Da' = Da + Sa.(1 - Da); without Da: Dca' = Clamp(Dca - Sca).
        r = bl_subs16(d, bl_zero_alpha16(s));
        if (use_da)
          r = bl_add16(r, bl_div16(bl_mul16(bl_inv16(bl_alpha16(d)), s)));
      }
      else if (use_da) {
        // Dca' = (Clamp(Dca - Sca) + Sca.(1 - Da)).m + Dca.(1 - m)
        // Da'  = Da + Sa.m.(1 - Da), the CPU's solid fill of a constant mask: Da' = Da + Sa.(1 - Da)
        uint4 t = bl_div16(bl_mul16(s, bl_inv16(bl_alpha16(d))));
        if (solid_c_mask) {
          t = bl_add16(bl_subs16(d, bl_zero_alpha16(s)), t);
          r = bl_div16(bl_add16(bl_mul16(t, uint4(m, m, m, 255u)), bl_mul16(d, uint4(255u - m, 255u - m, 255u - m, 0u))));
        }
        else {
          t = bl_add16(bl_zero_alpha16(bl_subs16(d, s)), t);
          r = bl_div16(bl_add16(bl_mul16(t, vm), bl_mul16(d, bl_inv16(bl_zero_alpha16(vm)))));
        }
      }
      else {
        // Dca' = Clamp(Dca - Sca).m + Dca.(1 - m)
        uint4 x = bl_mul16(bl_inv16(vm), d);
        r = bl_div16(bl_add16(bl_mul16(bl_subs16(d, bl_zero_alpha16(s)), vm), x));
      }
      break;
    }

    case kCompOpModulate: {
      // Dca' = Dca.Sca, with a mask: Dca' = Dca.(Sca.m + 1 - m)
      uint4 t = s;
      if (has_mask)
        t = bl_sub16(bl_add16(bl_div16(bl_mul16(s, vm)), 255u), vm);
      r = bl_div16(bl_mul16(d, t));
      if (!use_da)
        r.w |= 255u;
      break;
    }

    case kCompOpMultiply: {
      // Dca' = Dca.(Sca + 1 - Sa) + Sca.(1 - Da)
      if (use_da && (use_sa || has_mask)) {
        uint4 y = bl_add16(bl_inv16(bl_alpha16(s)), s);
        uint4 x = bl_inv16(bl_alpha16(d));
        r = bl_div16(bl_add16(bl_mul16(d, y), bl_mul16(x, s)));
      }
      else if (use_da) {
        // Dca' = Sc.(Dca + 1 - Da)
        r = bl_div16(bl_mul16(bl_add16(d, bl_inv16(bl_alpha16(d))), s));
      }
      else if (use_sa) {
        // Dc' = Dc.(Sca + 1 - Sa)
        r = bl_div16(bl_mul16(d, bl_add16(bl_inv16(bl_alpha16(s)), s)));
      }
      else {
        // Dc' = Dc.Sc
        r = bl_div16(bl_mul16(d, s));
      }
      break;
    }

    case kCompOpScreen: {
      if (solid_screen) {
        // The CPU's solid fill: Dca' = (Dca.(1 - Xca) + Xca * 255 + 0.5) / 255, Xca = Sca (.m).
        uint4 x = has_mask ? bl_div16(bl_mul16(s, vm)) : s;
        uint4 ux = bl_add16(bl_sub16((x << 8) & 0xFFFFu, x), 128u);
        r = (bl_add16(bl_mul16(d, bl_inv16(x)), ux) * 257u) >> 16;
      }
      else {
        // Dca' = Sca + Dca.(1 - Sca)
        r = bl_add16(bl_div16(bl_mul16(d, bl_inv16(s))), s);
      }
      break;
    }

    case kCompOpOverlay: {
      if (use_sa) {
        // if (2.Dca < Da) Dca' = Dca + Sca - (Dca.Sa + Sca.Da - 2.Sca.Dca)
        // else            Dca' = Dca + Sca + (Dca.Sa + Sca.Da - 2.Sca.Dca) - Sa.Da
        // Da' = Da + Sa - Sa.Da
        if (!use_da)
          d.w |= 255u;
        uint4 x = bl_mul16(bl_alpha16(d), s);
        uint4 y = bl_mul16(bl_alpha16(s), d);
        uint4 z = bl_mul16(d, s);
        uint4 t = bl_add16(s, d);
        x = bl_sub16(x, z);
        z = bl_zero_alpha16(z);
        x = bl_add16(x, y);
        y = bl_alpha16(d);
        x = bl_sub16(x, z);
        y = bl_cmpgt16(y, bl_shl16(d));
        x = bl_div16(x);
        y.w = 0xFFFFu;
        z = bl_alpha16(x);
        x = bl_sub16(x ^ y, y);
        y = bl_bic16(z, y);
        r = bl_sub16(bl_add16(t, x), y);
      }
      else if (use_da) {
        // if (2.Dca < Da) Dca' = Sc.(1 + 2.Dca - Da)
        // else            Dca' = 2.Dca - Da + Sc.(1 - (2.Dca - Da))
        uint4 x = bl_alpha16(d);
        uint4 dd = bl_shl16(d);
        uint4 y = bl_cmpgt16(x, dd);
        x = bl_sub16(x, dd);
        x = bl_sub16(x ^ y, y);
        y = bl_bic16(x, y);
        x = bl_add16(x, 255u);
        x = bl_div16(bl_mul16(x, s));
        r = bl_sub16(x, y);
      }
      else {
        // if (2.Dc < 1) Dc' = 2.Dc.Sc, else Dc' = 2.Dc + 2.Sc - 1 - 2.Dc.Sc
        uint4 x = bl_mul16(d, s);
        uint4 y = bl_cmpgt16(d, 0x7Fu);
        uint4 t = bl_add16(d, s);
        x = bl_div16(x);
        t = bl_shl16(t);
        x = bl_shl16(x);
        t = bl_sub16(t, 255u);
        x = x ^ y;
        t = t & y;
        x = bl_sub16(x, y);
        r = bl_add16(t, x);
      }
      break;
    }

    case kCompOpDarken:
    case kCompOpLighten: {
      // Dca' = min/max(Dca + Sca.(1 - Da), Sca + Dca.(1 - Sa)), Da' = Sa + Da.(1 - Sa)
      const bool is_max = op == kCompOpLighten;
      if (use_sa && use_da) {
        uint4 x = bl_div16(bl_mul16(bl_inv16(bl_alpha16(d)), s));
        uint4 y = bl_div16(bl_mul16(bl_inv16(bl_alpha16(s)), d));
        r = bl_minmax_u8(bl_add16(d, x), bl_add16(s, y), is_max);
      }
      else if (use_da) {
        uint4 x = bl_div16(bl_mul16(bl_inv16(bl_alpha16(d)), s));
        r = bl_minmax_u8(bl_add16(d, x), s, is_max);
      }
      else if (use_sa) {
        uint4 x = bl_add16(bl_div16(bl_mul16(bl_inv16(bl_alpha16(s)), d)), s);
        r = bl_minmax_u8(d, x, is_max);
      }
      else {
        r = bl_minmax_u8(d, s, is_max);
      }
      break;
    }

    case kCompOpColorDodge:
      r = bl_color_dodge(s, d);
      break;

    case kCompOpColorBurn:
      r = bl_color_burn(s, d);
      break;

    case kCompOpLinearBurn: {
      // Dca' = Dca + Sca - Sa.Da, Da' = Da + Sa - Sa.Da
      uint4 x;
      if (use_da && use_sa)
        x = bl_div16(bl_mul16(bl_alpha16(s), bl_alpha16(d)));
      else if (use_da)
        x = bl_alpha16(d);
      else if (use_sa)
        x = bl_alpha16(s);
      else
        x = uint4(255u, 255u, 255u, 0u);
      r = bl_subs16(bl_add16(d, s), x);
      break;
    }

    case kCompOpLinearLight: {
      if (use_sa || use_da) {
        // Dca' = min(max(Dca.Sa + 2.Sca.Da - Sa.Da, 0), Sa.Da) + Sca.(1 - Da) + Dca.(1 - Sa)
        uint4 p = bl_div16(bl_mul16(d, bl_alpha16(s)));
        uint4 q = bl_div16(bl_mul16(s, bl_alpha16(d)));
        uint4 u = bl_div16(bl_add16(bl_mul16(d, bl_inv16(bl_alpha16(s))), bl_mul16(s, bl_inv16(bl_alpha16(d)))));
        uint4 x = bl_alpha16(q);
        uint4 t = bl_add16(bl_add16(p, q), q);
        t = bl_min_i16(bl_subs16(t, x), x);
        r = bl_add16(t, u);
      }
      else {
        // Dc' = min(max(Dc + 2.Sc - 1, 0), 1)
        uint4 t = bl_subs16(bl_add16(d, bl_shl16(s)), uint4(255u, 255u, 255u, 0u));
        r = bl_min_i16(t, 255u);
      }
      break;
    }

    case kCompOpPinLight: {
      if (use_sa && use_da) {
        // if 2.Sca <= Sa: Dca' = min(Dca + Sca - Sca.Da, Dca + Sca + Sca.Da - Dca.Sa)
        // else            Dca' = max(Dca + Sca - Sca.Da, Dca + Sca + Sca.Da - Dca.Sa - Da.Sa)
        uint4 y = bl_div16(bl_mul16(bl_alpha16(s), d));
        uint4 x = bl_div16(bl_mul16(bl_alpha16(d), s));
        uint4 t = bl_add16(d, s);
        y = bl_sub16(y, t);
        t = bl_sub16(t, x);
        x = bl_sub16(x, y);
        uint4 c = bl_cmpgt16(bl_shl16(s), bl_alpha16(s));
        uint4 z = bl_alpha16(bl_sub16(t, x)) & c;
        x = bl_add16(x, z);
        r = bl_min_i16(t ^ c, x ^ c) ^ c;
      }
      else if (use_da) {
        // if 2.Sc <= 1: Dca' = min(Dca + Sc - Sc.Da, Sc + Sc.Da)
        // else          Dca' = max(Dca + Sc - Sc.Da, Sc + Sc.Da - Da)
        uint4 x = bl_div16(bl_mul16(bl_alpha16(d), s));
        uint4 t = bl_add16(d, s);
        uint4 c = bl_cmpgt16(s, 0x7Fu);
        uint4 u = bl_add16(s, x);
        t = bl_sub16(t, x);
        x = bl_alpha16(x) & c;
        u = bl_sub16(u, x);
        r = bl_min_i16(t ^ c, u ^ c) ^ c;
      }
      else if (use_sa) {
        // if 2.Sca <= Sa: Dc' = min(Dc, Dc + 2.Sca - Dc.Sa)
        // else            Dc' = max(Dc, Dc + 2.Sca - Dc.Sa - Sa)
        uint4 x = bl_alpha16(s);
        uint4 u = bl_shl16(s);
        uint4 c = bl_cmpgt16(u, x) & x;
        x = bl_div16(bl_mul16(x, d));
        u = bl_sub16(bl_add16(u, d), c);
        c = select(c == 0u, 0xFFFFu, 0u);
        u = bl_sub16(u, x);
        r = bl_max_i16(d ^ c, u ^ c) ^ c;
      }
      else {
        // if 2.Sc <= 1: Dc' = min(Dc, 2.Sc), else Dc' = max(Dc, 2.Sc - 1)
        uint4 u = bl_shl16(s);
        uint4 x = bl_min_i16(u, d);
        uint4 c = bl_cmpgt16(u, 255u);
        uint4 t = bl_max_i16(d, bl_sub16(u, 255u));
        r = select(c != 0u, t, x);
      }
      break;
    }

    case kCompOpHardLight: {
      // if (2.Sca < Sa) Dca' = Dca + Sca - (Dca.Sa + Sca.Da - 2.Sca.Dca)
      // else            Dca' = Dca + Sca + (Dca.Sa + Sca.Da - 2.Sca.Dca) - Sa.Da
      // Da' = Da + Sa - Sa.Da
      uint4 x = bl_mul16(bl_alpha16(d), s);
      uint4 y = bl_mul16(bl_alpha16(s), d);
      uint4 z = bl_mul16(d, s);
      uint4 t = bl_add16(d, s);
      x = bl_sub16(x, z);
      x = bl_add16(x, y);
      x = bl_sub16(x, z);
      y = bl_div16(bl_alpha16(y));
      x = bl_div16(x);
      z = bl_cmpgt16(bl_alpha16(s), bl_shl16(s));
      x = bl_sub16(x ^ z, z);
      z = bl_bic16(y, bl_zero_alpha16(z));
      r = bl_sub16(bl_add16(t, x), z);
      break;
    }

    case kCompOpSoftLight:
      r = bl_soft_light(s, d);
      break;

    case kCompOpDifference: {
      // Dca' = Dca + Sca - 2.min(Sca.Da, Dca.Sa), Da' = Da + Sa - min(Sa.Da, Da.Sa)
      uint4 u = bl_mul16(bl_alpha16(s), d);
      uint4 x = bl_mul16(bl_alpha16(d), s);
      u = bl_div16(min(u, x));
      r = bl_sub16(bl_sub16(bl_add16(d, s), u), bl_zero_alpha16(u));
      break;
    }

    case kCompOpExclusion: {
      // Dca' = Dca + Sca - 2.Sca.Dca, Da' = Da + Sa - Sa.Da
      uint4 x = bl_div16(bl_mul16(d, s));
      r = bl_sub16(bl_sub16(bl_add16(d, s), x), bl_zero_alpha16(x));
      break;
    }

    default:
      break;
  }

  uint result = bl_u16_pack(r);
  return opaque_dst ? (result | 0xFF000000u) : result;
}

#endif // BLEND2D_D3D12_COMPOSITION_HLSL
