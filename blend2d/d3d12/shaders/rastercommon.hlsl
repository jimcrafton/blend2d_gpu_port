// Fine rasterizer fused with composition (Task 3.3), the code of the `segment_pass` backdrop delta and the `fine` step
// of merged.hlsl. Written for the per-draw raster.hlsl (Tasks 3.3-6.9a), moved here unchanged in Task 6.9b and kept
// when raster.hlsl was removed (Task 6.9b-3); what it read from per-draw constants comes from `g_src` or parameters.
//
// Winding model (see docs/design-notes-task-3.3.md for the derivation and the sources):
//
//   W(x, y) = sum over segments S of dir(S) * [S spans y] * [S is left of x at y]
//
// Inside a tile, for a point (x, y) in tile T with left edge L and top edge Y0:
//
//   W = backdrop(T)                  winding at the top-left corner of T (just above the top edge)
//     + left edge crossings          segments that cross x = L between Y0 and y (the `y_edge` term)
//     + the pieces of segments inside the tile (x >= L), integrated per pixel
//
// The backdrop is +-1 per tile top edge crossing (`delta_walk()`), then an inclusive prefix sum along each tile row.
// Every classification uses the same convention: a point ON a grid line belongs to the right / lower side. Whether a
// segment passes left or right of a tile corner is decided by `orient()`, which BOTH the delta walk and the fine pass
// evaluate with identical operands, so the backdrop and the left edge terms can never disagree about a corner.
//
// The includer declares, before including this file:
//   RWByteAddressBuffer g_segments   segments (float4 a.xy, b.xy)
//   RWByteAddressBuffer g_entries    bin entries (segment indexes)
//   ByteAddressBuffer   g_image      image pixels / gradient table, addressed from `g_src.image_base`
//   ByteAddressBuffer   g_image_cache  image pixels of the image cache, used instead when bit 1 of `g_src.flags` is set
// and, when it defines BL_RASTER_DELTA_WALK, the function
//   void backdrop_add(uint tile_base, uint local_tile, int dir)
// which `delta_walk()` calls for every tile top edge crossing.

#ifndef BLEND2D_D3D12_RASTERCOMMON_HLSL
#define BLEND2D_D3D12_RASTERCOMMON_HLSL

#include "composition.hlsl"

static const float kTileSize = 16.0;
static const uint kThreads = 256;

// Source of a fill (the style record of a draw, see `load_source()` in merged.hlsl). kind 0: the solid
// `color`. kind 1: an image, sampled at the inverse transformed pixel center (device -> image pixels, `m*` in BLMatrix2D
// order). `filter`: 0 = nearest, 1 = bilinear. `extend`: a BLExtendMode (0..8, PAD / REPEAT / REFLECT per axis). The
// pixels are PRGB32, XRGB32 (bit 0 of `flags`) or A8 (bit 2, one byte each, Task 6.15), packed without padding from
// byte `image_base` of `g_image`, or of `g_image_cache` when bit 1 of `flags` is set (Task 6.11).
//
// kind 2 / 3 / 4: a linear / radial / conic gradient (Task 6.8c). `g_image` holds the gradient table the CPU context
// uses (`width` entries): PRGB32 when `filter` is 0, PRGB64 with ordered dithering when `filter` is 1. `extend` is 0 for
// PAD, anything else uses `maxi` / `rori` like the CPU fetchers (REPEAT and REFLECT). See `fetch_gradient()` for the
// per kind parameters.
struct SourceDesc
{
  uint kind;
  uint width;
  uint height;
  uint flags;
  uint extend;
  uint filter;
  uint image_base;
  uint color;
  float m00;
  float m01;
  float m10;
  float m11;
  float m20;
  float m21;
  uint maxi;
  uint rori;
  // Linear: 32.32 fixed point table position of the pixel (0, 0) and its steps in x and y (low, high dword).
  uint pt_lo;
  uint pt_hi;
  uint dt_lo;
  uint dt_hi;
  uint dy_lo;
  uint dy_hi;
  // Radial and conic parameters.
  float4 g0;
  float4 g1;
  float4 g2;
  float4 g3;
};

// The source of the draw being rasterized, set by the entry point before `fetch_source()` is called.
static SourceDesc g_src;

// Sign of (x of the segment at the corner's y) - (corner x), for a segment sorted top to bottom (p.y < q.y).
// v < 0: the segment passes left of the corner, v > 0: right of it, v == 0: exactly through it.
float orient(float2 p, float2 q, float2 c)
{
  precise float t0 = (q.x - p.x) * (c.y - p.y);
  precise float t1 = (q.y - p.y) * (c.x - p.x);
  precise float v = t0 - t1;
  return v;
}

// True when the segment crosses the horizontal line through the corner LEFT of the corner. A segment exactly through
// the corner counts as left when it runs to the right (dx > 0) and as right otherwise. This is the rule that results
// from placing the tile grid lines an infinitesimal amount above and left of their nominal positions.
bool passes_left_of(float2 p, float2 q, float2 c)
{
  float v = orient(p, q, c);
  return v < 0.0 || (v == 0.0 && q.x > p.x);
}

// Per axis extend mode (0 = PAD, 1 = REPEAT, 2 = REFLECT) of a BLExtendMode (0..8), the same tables as the CPU
// pipeline (`extend_xFromExtendMode`, `extend_yFromExtendMode`).
uint extend_x_of(uint mode)
{
  const uint table = (0u << 0) | (1u << 2) | (2u << 4) | (0u << 6) | (0u << 8) | (1u << 10) | (1u << 12) | (2u << 14) | (2u << 16);
  return (table >> (mode * 2u)) & 3u;
}

uint extend_y_of(uint mode)
{
  const uint table = (0u << 0) | (1u << 2) | (2u << 4) | (1u << 6) | (2u << 8) | (0u << 10) | (2u << 12) | (0u << 14) | (1u << 16);
  return (table >> (mode * 2u)) & 3u;
}

// Maps the texel coordinate `i` into [0, n) according to the extend mode of its axis.
int extend_coord(int i, int n, uint mode)
{
  if (mode == 0u || n <= 1)
    return clamp(i, 0, n - 1);
  if (mode == 1u) {
    int m = i % n;
    return m < 0 ? m + n : m;
  }
  int period = n * 2;
  int m = i % period;
  if (m < 0)
    m += period;
  return m >= n ? period - 1 - m : m;
}

// Byte at `address` of `g_image`, or of `g_image_cache` when `in_cache` (the buffers are read in whole dwords).
uint load_byte(uint address, bool in_cache)
{
  uint aligned = address & ~3u;
  uint word = in_cache ? g_image_cache.Load(aligned) : g_image.Load(aligned);
  return (word >> ((address & 3u) * 8u)) & 255u;
}

// Premultiplied 0xAARRGGBB texel (x, y) of the image, the coordinates are extended first. An A8 texel `a` (bit 2 of
// `flags`, Task 6.15) is premultiplied white, `a * 0x01010101`, like the CPU.
uint load_texel(int x, int y)
{
  int ix = extend_coord(x, int(g_src.width), extend_x_of(g_src.extend));
  int iy = extend_coord(y, int(g_src.height), extend_y_of(g_src.extend));
  uint index = uint(iy) * g_src.width + uint(ix);
  bool in_cache = (g_src.flags & 2u) != 0u;
  if ((g_src.flags & 4u) != 0u)
    return load_byte(g_src.image_base + index, in_cache) * 0x01010101u;

  uint address = g_src.image_base + index * 4u;
  uint c = in_cache ? g_image_cache.Load(address) : g_image.Load(address);
  if ((g_src.flags & 1u) != 0u)
    c |= 0xFF000000u;
  return c;
}

uint4 unpack_argb(uint c)
{
  return uint4((c >> 24) & 255u, (c >> 16) & 255u, (c >> 8) & 255u, c & 255u);
}

// 16x16 Bayer matrix of the CPU pipeline (`common_table.bayer_matrix_16x16`), indexed by (y & 15) * 16 + (x & 15).
static const uint kBayer16x16[256] = {
    0, 191,  48, 239,  12, 203,  60, 251,   3, 194,  51, 242,  15, 206,  63, 254,
  127,  64, 175, 112, 139,  76, 187, 124, 130,  67, 178, 115, 142,  79, 190, 127,
   32, 223,  16, 207,  44, 235,  28, 219,  35, 226,  19, 210,  47, 238,  31, 222,
  159,  96, 143,  80, 171, 108, 155,  92, 162,  99, 146,  83, 174, 111, 158,  95,
    8, 199,  56, 247,   4, 195,  52, 243,  11, 202,  59, 250,   7, 198,  55, 246,
  135,  72, 183, 120, 131,  68, 179, 116, 138,  75, 186, 123, 134,  71, 182, 119,
   40, 231,  24, 215,  36, 227,  20, 211,  43, 234,  27, 218,  39, 230,  23, 214,
  167, 104, 151,  88, 163, 100, 147,  84, 170, 107, 154,  91, 166, 103, 150,  87,
    2, 193,  50, 241,  14, 205,  62, 253,   1, 192,  49, 240,  13, 204,  61, 252,
  129,  66, 177, 114, 141,  78, 189, 126, 128,  65, 176, 113, 140,  77, 188, 125,
   34, 225,  18, 209,  46, 237,  30, 221,  33, 224,  17, 208,  45, 236,  29, 220,
  161,  98, 145,  82, 173, 110, 157,  94, 160,  97, 144,  81, 172, 109, 156,  93,
   10, 201,  58, 249,   6, 197,  54, 245,   9, 200,  57, 248,   5, 196,  53, 244,
  137,  74, 185, 122, 133,  70, 181, 118, 136,  73, 184, 121, 132,  69, 180, 117,
   42, 233,  26, 217,  38, 229,  22, 213,  41, 232,  25, 216,  37, 228,  21, 212,
  169, 106, 153,  90, 165, 102, 149,  86, 168, 105, 152,  89, 164, 101, 148,  85
};

// 64-bit integer helpers on (low, high) dword pairs: the linear gradient position is 32.32 fixed point on the CPU, and
// 64-bit shader integers are an optional D3D12 capability.
uint2 add64(uint2 a, uint2 b)
{
  uint lo = a.x + b.x;
  return uint2(lo, a.y + b.y + (lo < a.x ? 1u : 0u));
}

// `v * k` modulo 2^64, `k` < 65536 (pixel coordinates).
uint2 mul64_u16(uint2 v, uint k)
{
  uint p0 = (v.x & 0xFFFFu) * k;
  uint p1 = (v.x >> 16) * k;
  uint lo = p0 + (p1 << 16);
  uint carry = (lo < p0) ? 1u : 0u;
  return uint2(lo, v.y * k + (p1 >> 16) + carry);
}

// Float to int the way the x86 conversions of the CPU behave: NaN and values out of range give INT32_MIN.
int cvt_trunc(float v)
{
  return (abs(v) < 2147483520.0) ? int(v) : int(0x80000000u);
}

int cvt_round(float v)
{
  // `round` is round half to even in DXIL, like `nearby_to_int` in the default rounding mode.
  return (abs(v) < 2147483520.0) ? int(round(v)) : int(0x80000000u);
}

// Table index of the linear and radial gradients: PAD clamps, REPEAT / REFLECT use the CPU's masks.
uint gradient_index(int idx)
{
  if (g_src.extend == 0u)
    return uint(clamp(idx, 0, int(g_src.maxi)));
  uint u = uint(idx) & g_src.maxi;
  return min(u, u ^ g_src.rori);
}

// Gradient table entry `idx`. PRGB64 entries are dithered to 8 bits with the Bayer matrix exactly like the CPU.
uint gradient_color(uint idx, uint2 xy)
{
  if (g_src.filter == 0u)
    return g_image.Load(g_src.image_base + idx * 4u);

  // BLRgba64 value: low dword = (g << 16) | b, high dword = (a << 16) | r.
  uint2 e = g_image.Load2(g_src.image_base + idx * 8u);
  uint d = kBayer16x16[(xy.y & 15u) * 16u + (xy.x & 15u)];
  uint a = e.y >> 24;
  uint r = min(((e.y & 0xFFFFu) + d) >> 8, a);
  uint g = min(((e.x >> 16) + d) >> 8, a);
  uint b = min(((e.x & 0xFFFFu) + d) >> 8, a);
  return (a << 24) | (r << 16) | (g << 8) | b;
}

// Gradient source pixel, the same arithmetic as the CPU fetchers (`FetchLinearGradient`, `FetchRadialGradient`,
// `FetchConicGradient`) evaluated directly at pixel (x, y) instead of incrementally along a span.
uint fetch_gradient(uint2 xy)
{
  if (g_src.kind == 2u) {
    // pt = pt0 + x * dt + y * dy (modulo 2^64), the index is the high dword.
    uint2 pt = add64(uint2(g_src.pt_lo, g_src.pt_hi), mul64_u16(uint2(g_src.dt_lo, g_src.dt_hi), xy.x));
    pt = add64(pt, mul64_u16(uint2(g_src.dy_lo, g_src.dy_hi), xy.y));
    return gradient_color(gradient_index(int(pt.y)), xy);
  }

  float fx = float(xy.x);
  float fy = float(xy.y);

  if (g_src.kind == 3u) {
    // g0 = (tx, ty, xx, xy), g1 = (yx, yy, dpx, dpy), g2 = (dr * fr, 4a, fr^2, scale / 2a), g3 = (sign |scale / 2a|).
    // t is the inverse transformed pixel center relative to the focal point, B = 2 (dr fr + t.dp),
    // D = B^2 + 4a (t.t - fr^2) and the table position is (sign sqrt(|D|) |1/2a| - B / 2a) * scale.
    precise float tx = g_src.g0.x + fx * g_src.g0.z + fy * g_src.g1.x;
    precise float ty = g_src.g0.y + fx * g_src.g0.w + fy * g_src.g1.y;
    precise float b = 2.0 * (g_src.g2.x + tx * g_src.g1.z + ty * g_src.g1.w);
    precise float d = b * b + g_src.g2.y * (tx * tx + ty * ty - g_src.g2.z);
    precise float v = sqrt(abs(d)) * g_src.g3.x - b * g_src.g2.w;
    return gradient_color(gradient_index(cvt_trunc(v)), xy);
  }

  // Conic. g0 = (tx, ty, xx, yx), g1 = (yy, n, n / 2, n / 4), g2 = atan polynomial, g3 = (angle offset,
  // whole turn to add to negative indexes, not zero to reverse the index).
  precise float row_x = g_src.g0.x + g_src.g0.w * fy;
  precise float row_y = g_src.g0.y + g_src.g1.x * fy;
  float by = (asuint(row_y) >> 31) != 0u ? g_src.g1.y : 0.0;
  float ay = abs(row_y);

  precise float x = fx * g_src.g0.z + row_x;
  float ax = abs(x);
  float xy_min = min(ax, ay);
  float xy_max = max(ax, ay);
  float s = (ax == xy_min) ? g_src.g1.w : 0.0;
  precise float p = xy_min / xy_max;
  precise float p_sq = p * p;

  precise float v = p_sq * g_src.g2.w + g_src.g2.z;
  v = v * p_sq + g_src.g2.y;
  v = v * p_sq + g_src.g2.x;
  v = abs(v * p - s);
  v = abs(v - ((asuint(x) >> 31) != 0u ? g_src.g1.z : 0.0));
  v = abs(v - by) + g_src.g3.x;

  if (cvt_round(v) < 0)
    v = v + g_src.g3.y;

  uint idx = uint(cvt_round(v));
  if (g_src.g3.z != 0.0)
    idx = ~idx;

  return gradient_color(idx & g_src.rori, xy);
}

// Premultiplied 0xAARRGGBB source pixel of the device pixel `xy`.
uint fetch_source(uint2 xy)
{
  if (g_src.kind == 0u)
    return g_src.color;

  if (g_src.kind >= 2u)
    return fetch_gradient(xy);

  float px = float(xy.x) + 0.5;
  float py = float(xy.y) + 0.5;
  float u = g_src.m00 * px + g_src.m10 * py + g_src.m20;
  float v = g_src.m01 * px + g_src.m11 * py + g_src.m21;

  // Keeps the conversion to int defined, the extend modes make anything far outside equivalent anyway.
  u = clamp(u, -1.0e9, 1.0e9);
  v = clamp(v, -1.0e9, 1.0e9);

  if (g_src.filter == 0u)
    return load_texel(int(floor(u)), int(floor(v)));

  // Bilinear, same weights as the CPU pipeline: texel centers are at +0.5, the position inside the texel pair is
  // quantized to 1/256 and combined as [x0 y0] = wy * wx >> 8, [x1 y0] = (wy * (256 - wx) + 255) >> 8, and so on.
  float fu = u - 0.5;
  float fv = v - 0.5;
  float fx0 = floor(fu);
  float fy0 = floor(fv);
  int x0 = int(fx0);
  int y0 = int(fy0);
  uint wx = 256u - uint(clamp(floor((fu - fx0) * 256.0), 0.0, 255.0));
  uint wy = 256u - uint(clamp(floor((fv - fy0) * 256.0), 0.0, 255.0));

  uint wa = (wy * wx) >> 8;
  uint wb = (wy * (256u - wx) + 255u) >> 8;
  uint wc = ((256u - wy) * wx) >> 8;
  uint wd = ((256u - wy) * (256u - wx) + 255u) >> 8;

  uint4 sum = unpack_argb(load_texel(x0, y0)) * wa + unpack_argb(load_texel(x0 + 1, y0)) * wb +
              unpack_argb(load_texel(x0, y0 + 1)) * wc + unpack_argb(load_texel(x0 + 1, y0 + 1)) * wd;
  sum = min(sum >> 8, uint4(255u, 255u, 255u, 255u));
  return (sum.x << 24) | (sum.y << 16) | (sum.z << 8) | sum.w;
}

#if defined(BL_RASTER_DELTA_WALK)
// Adds +-1 to the backdrop of the tile right of every crossing of a tile top edge by `seg`, within the grid box
// [tile_x0, tile_x0 + tiles_x) x [tile_y0, tile_y0 + tiles_y) of the target's tiles. Crossings left of the box go to its
// first column, crossings right of it are dropped. Calls `backdrop_add(tile_base, local_tile, dir)`.
void delta_walk(float4 seg, uint tile_base, uint tile_x0, uint tile_y0, uint tiles_x, uint tiles_y)
{
  if (!all(isfinite(seg)))
    return;

  float2 p = seg.xy;
  float2 q = seg.zw;

  // Horizontal segments do not cross any horizontal line.
  if (p.y == q.y)
    return;

  // Winding direction of the segment as it was written.
  int dir = (q.y > p.y) ? 1 : -1;
  if (p.y > q.y) {
    float2 t = p;
    p = q;
    q = t;
  }

  int col0 = int(tile_x0);
  int col_end = int(tile_x0 + tiles_x);
  int row0 = int(tile_y0);
  int row1 = int(tile_y0 + tiles_y) - 1;
  float grid_x0 = float(col0) * kTileSize;
  float grid_x1 = float(col_end) * kTileSize;
  float grid_y0 = float(row0) * kTileSize;
  float grid_y1 = float(row1 + 1) * kTileSize;

  // No grid line y = 16 * ty (row0 <= ty <= row1) can be crossed.
  if (!(q.y >= grid_y0) || !(p.y < grid_y1))
    return;

  // Lines Y = 16 * ty with p.y < Y <= q.y.
  int ty0 = (p.y < grid_y0) ? row0 : int(floor(p.y / kTileSize)) + 1;
  int ty1 = (q.y >= grid_y1) ? row1 : int(floor(q.y / kTileSize));
  ty1 = min(ty1, row1);

  precise float dx = q.x - p.x;
  precise float dy = q.y - p.y;

  for (int ty = ty0; ty <= ty1; ty++) {
    float y = float(ty) * kTileSize;
    precise float xc = p.x + (y - p.y) * dx / dy;

    int col;
    if (xc < grid_x0 - 2.0 * kTileSize) {
      // Far left of the grid, everything there is accumulated into its first column.
      col = col0;
    }
    else if (xc >= grid_x1 + kTileSize) {
      // Right of the grid, cannot influence a pixel.
      continue;
    }
    else {
      // k = the tile column the crossing is in, decided by exact corner tests (the float estimate can be off by one).
      int k = int(floor(xc / kTileSize));
      [unroll]
      for (int it = 0; it < 2; it++) {
        if (passes_left_of(p, q, float2(float(k) * kTileSize, y)))
          k--;
        else if (!passes_left_of(p, q, float2(float(k + 1) * kTileSize, y)))
          k++;
      }
      // The winding change applies to the tile right of the crossing, crossings left of the grid go to its first column.
      col = max(k + 1, col0);
      if (col >= col_end)
        continue;
    }

    backdrop_add(tile_base, uint(ty - row0) * tiles_x + uint(col - col0), dir);
  }
}
#endif // BL_RASTER_DELTA_WALK

// A segment clipped to a tile. `piece` is (x0, y0, x1, y1) in tile local pixels with y0 < y1 and holds only the part
// of the segment that is inside the tile's rows and not left of the tile. `aux` is (dir, y_edge, y_edge_sign, 0):
// `y_edge` is the tile local y at which the segment crosses the left edge of the tile (1e9 = it does not).
groupshared float4 s_piece[kThreads];
groupshared float4 s_aux[kThreads];

void build_piece(uint segment_index, float tile_left, float tile_top, out float4 piece, out float4 aux)
{
  piece = float4(0.0, 0.0, 0.0, 0.0);
  aux = float4(0.0, 1e9, 0.0, 0.0);

  float4 seg = asfloat(g_segments.Load4(segment_index * 16));
  if (!all(isfinite(seg)))
    return;

  float2 p = seg.xy;
  float2 q = seg.zw;
  float tile_bottom_h = tile_top + kTileSize;

  if (p.y == q.y) {
    // A horizontal segment has no area of its own, but it still changes the winding along the left edge of the tile
    // when it crosses the edge line (the top and bottom edges of a rectangle carry its winding into the next tile).
    // Going down, crossing a segment that runs to the right lowers the winding by one, running to the left raises it.
    if (p.y >= tile_top && p.y < tile_bottom_h && ((p.x < tile_left) != (q.x < tile_left))) {
      aux.y = p.y - tile_top;
      aux.z = (p.x < q.x) ? -1.0 : 1.0;
    }
    return;
  }

  float dir = (q.y > p.y) ? 1.0 : -1.0;
  if (p.y > q.y) {
    float2 t = p;
    p = q;
    q = t;
  }

  float tile_bottom = tile_top + kTileSize;

  // Entirely above the tile row (it never crosses the top edge) or entirely below it.
  if (q.y < tile_top || p.y >= tile_bottom)
    return;

  bool p_left = p.x < tile_left;
  bool q_left = q.x < tile_left;

  // Entirely left of the tile, the backdrop and the left edge terms of other segments account for it.
  if (p_left && q_left)
    return;

  precise float dx = q.x - p.x;
  precise float dy = q.y - p.y;

  float y_from = p.y;
  float y_to = q.y;
  float y_edge = 1e9;
  float edge_sign = 0.0;

  if (p_left != q_left) {
    // The segment crosses the left edge line x = tile_left at y_cross.
    precise float y_cross = p.y + (tile_left - p.x) * dy / dx;
    y_cross = clamp(y_cross, p.y, q.y);

    // The crossing only belongs to this tile when it is not above the top edge. When the segment also crosses the top
    // edge line the corner test decides (the same test raster_delta used to pick the backdrop column).
    bool include;
    if (p.y >= tile_top) {
      include = true;
    }
    else {
      float v = orient(p, q, float2(tile_left, tile_top));
      include = (dx > 0.0) ? (v <= 0.0) : (v >= 0.0);
    }

    if (include) {
      y_edge = y_cross - tile_top;
      // Going down, a segment that starts left of the edge leaves the left side (winding -dir) and vice versa.
      edge_sign = p_left ? -dir : dir;
    }

    if (p_left)
      y_from = y_cross;
    else
      y_to = y_cross;
  }

  aux = float4(dir, y_edge, edge_sign, 0.0);

  float ya = max(y_from, tile_top);
  float yb = min(y_to, tile_bottom);
  if (!(yb > ya))
    return;

  precise float inv = dx / dy;
  float xlo = min(p.x, q.x);
  float xhi = max(p.x, q.x);
  precise float xa = clamp(p.x + (ya - p.y) * inv, xlo, xhi);
  precise float xb = clamp(p.x + (yb - p.y) * inv, xlo, xhi);

  piece = float4(xa - tile_left, ya - tile_top, xb - tile_left, yb - tile_top);
}

// Antiderivative of clamp(u, 0, 1).
float clamp_integral(float u)
{
  u = max(u, 0.0);
  return (u <= 1.0) ? 0.5 * u * u : u - 0.5;
}

// Mean value of clamp(u, 0, 1) while u moves linearly from u0 to u1.
float clamp_mean(float u0, float u1)
{
  float lo = min(u0, u1);
  float hi = max(u0, u1);
  if (hi <= 0.0)
    return 0.0;
  if (lo >= 1.0)
    return 1.0;

  float span = hi - lo;
  if (span < 1e-6)
    return clamp(0.5 * (lo + hi), 0.0, 1.0);

  return (clamp_integral(hi) - clamp_integral(lo)) / span;
}

// Adds the area coverage of the `count` segments listed at `g_entries[offset ..]` to `acc` for the pixel (px, py) of the
// tile whose top-left corner is (tile_left, tile_top). Must be called by all 256 threads of a 16x16 group (it uses the
// group's shared memory and barriers), `t` is the thread's index in the group.
float accumulate_tile(uint t, float px, float py, float tile_left, float tile_top, uint offset, uint count, uint segment_count, float acc)
{
  for (uint base = 0; base < count; base += kThreads) {
    uint n = min(kThreads, count - base);

    float4 piece = float4(0.0, 0.0, 0.0, 0.0);
    float4 aux = float4(0.0, 1e9, 0.0, 0.0);
    if (t < n) {
      uint segment_index = g_entries.Load((offset + base + t) * 4);
      if (segment_index < segment_count)
        build_piece(segment_index, tile_left, tile_top, piece, aux);
    }

    s_piece[t] = piece;
    s_aux[t] = aux;
    GroupMemoryBarrierWithGroupSync();

    for (uint j = 0; j < n; j++) {
      float4 pc = s_piece[j];
      float4 ax = s_aux[j];

      // Winding change where the segment crosses the left edge, applies to the part of the pixel row below it.
      acc += ax.z * clamp(py + 1.0 - ax.y, 0.0, 1.0);

      float r0 = max(pc.y, py);
      float r1 = min(pc.w, py + 1.0);
      if (r1 > r0) {
        precise float inv = (pc.z - pc.x) / (pc.w - pc.y);
        float x0 = pc.x + (r0 - pc.y) * inv;
        float x1 = pc.x + (r1 - pc.y) * inv;
        acc += ax.x * (r1 - r0) * clamp_mean(px + 1.0 - x0, px + 1.0 - x1);
      }
    }

    GroupMemoryBarrierWithGroupSync();
  }
  return acc;
}

// accumulate_tile() for a draw whose clip box has fractional edges (Task 6.14): the winding is integrated over the
// part `q` = (x0, y0, x1, y1) of the pixel inside the clip box (tile-local, non-empty) instead of the whole pixel.
// Clipping the edges against the box (what the CPU's edge builder does) keeps the winding of every point inside it, so
// this is the area of shape ∩ box ∩ pixel the CPU gets. The three terms are linear in the area: the backdrop `acc`
// applies to all of `q`, a crossing of the tile's left edge to the width of `q` times its rows below the crossing, and
// a piece to its rows inside `q` times the mean width of `q` right of it. With `q` the whole pixel every expression is
// the one of accumulate_tile(), so the result is the same bit for bit (pixels inside the box don't change).
float accumulate_tile_clipped(uint t, float4 q, float tile_left, float tile_top, uint offset, uint count, uint segment_count, float acc)
{
  float w = q.z - q.x;
  float h = q.w - q.y;
  acc *= w * h;

  for (uint base = 0; base < count; base += kThreads) {
    uint n = min(kThreads, count - base);

    float4 piece = float4(0.0, 0.0, 0.0, 0.0);
    float4 aux = float4(0.0, 1e9, 0.0, 0.0);
    if (t < n) {
      uint segment_index = g_entries.Load((offset + base + t) * 4);
      if (segment_index < segment_count)
        build_piece(segment_index, tile_left, tile_top, piece, aux);
    }

    s_piece[t] = piece;
    s_aux[t] = aux;
    GroupMemoryBarrierWithGroupSync();

    for (uint j = 0; j < n; j++) {
      float4 pc = s_piece[j];
      float4 ax = s_aux[j];

      acc += ax.z * w * clamp(q.w - ax.y, 0.0, h);

      float r0 = max(pc.y, q.y);
      float r1 = min(pc.w, q.w);
      if (r1 > r0) {
        precise float inv = (pc.z - pc.x) / (pc.w - pc.y);
        float x0 = pc.x + (r0 - pc.y) * inv;
        float x1 = pc.x + (r1 - pc.y) * inv;
        acc += ax.x * (r1 - r0) * w * clamp_mean((q.z - x0) / w, (q.z - x1) / w);
      }
    }

    GroupMemoryBarrierWithGroupSync();
  }
  return acc;
}

// Coverage mask (0..255) of an accumulated winding `acc`: the fill rule (0 = non-zero, 1 = even-odd) as the Blend2D
// reference pipeline applies it to its accumulated cells, Blend2D's 0..256 coverage scale applied with a 255 alpha as
// (m * 255) >> 8, then the global / style `alpha` (0..255) scales the mask (CPU: m = coverage * alpha).
uint coverage_mask(float acc, uint fill_rule, uint alpha)
{
  float coverage;
  if (fill_rule != 0)
    coverage = abs(acc - 2.0 * round(0.5 * acc));
  else
    coverage = min(abs(acc), 1.0);

  uint m = min(uint(coverage * 256.0 + 0.5), 256u);
  uint mask = (m * 255u) >> 8;
  if (mask == 0)
    return 0;

  if (alpha != 255u)
    mask = (mask * alpha + 127u) / 255u;
  return mask;
}

#endif // BLEND2D_D3D12_RASTERCOMMON_HLSL
