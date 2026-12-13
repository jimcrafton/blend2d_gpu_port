// Passes 3 and 4 of the pure compute pipeline (Task 3.3): fine rasterizer fused with composition, one draw per
// dispatch. (Since Task 6.9b the draws of a batch normally go through merged.hlsl; this per-draw path is kept as the
// reference the merged path is compared against.)
//
// Entry points, dispatched in this order with a UAV barrier in between:
//
//   raster_clear  one thread per tile, zeroes the backdrop of the tile.
//   raster_delta  one thread per segment, adds +-1 to the backdrop of the tile right of every tile top edge crossing.
//   raster_scan   one group per tile row, inclusive prefix sum of the backdrop along the row.
//   raster        one 16x16 group per tile, one thread per pixel: accumulates the exact area coverage of the tile's
//                 segments, applies the fill rule and composites a solid color straight into the render target.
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
// Every classification uses the same convention: a point ON a grid line belongs to the right / lower side. Whether a
// segment passes left or right of a tile corner is decided by `orient()`, which BOTH raster_delta and raster evaluate
// with identical operands, so the backdrop and the left edge terms can never disagree about a corner.
//
// The functions shared with merged.hlsl live in rastercommon.hlsl (Task 6.9b).

cbuffer Constants : register(b0)
{
  uint g_tiles_x;
  uint g_tiles_y;
  uint g_width;
  uint g_height;
  // Capacity of `g_segments` (the flatten pass counter may exceed it).
  uint g_segment_capacity;
  // Capacity of `g_entries`.
  uint g_bin_capacity;
  // 0 = non-zero, 1 = even-odd.
  uint g_fill_rule;
  // BLCompOp.
  uint g_comp_op;
  // Premultiplied 0xAARRGGBB source color.
  uint g_color;
  // Bit 0: the destination has no alpha channel (XRGB32). Bits 8..15: global / style alpha.
  uint g_flags;
  // Index of the first segment handled by this raster_delta dispatch (a multiple of the group size).
  uint g_base_index;
  uint g_tile_count;
  // Clip box in pixels, [x0, x1) x [y0, y1), within the target: pixels outside it are not written.
  uint g_clip_x0;
  uint g_clip_y0;
  uint g_clip_x1;
  uint g_clip_y1;
  // First tile column / row of the grid (Task 6.9a): the passes cover the box [g_tile_x0, g_tile_x0 + g_tiles_x) x
  // [g_tile_y0, g_tile_y0 + g_tiles_y) of the target's tiles, the same box the binning pass used. Backdrop and bin
  // indexes are local to the box, segment and pixel coordinates stay absolute.
  uint g_tile_x0;
  uint g_tile_y0;
};

// Source of the fill, see `SourceDesc` in rastercommon.hlsl (same fields and order; `s_pad0` is the image base of a
// merged draw and is not used here, the image SRV starts at the draw's pixels).
cbuffer Source : register(b1)
{
  uint s_kind;
  uint s_width;
  uint s_height;
  uint s_flags;
  uint s_extend;
  uint s_filter;
  uint s_pad0;
  uint s_pad1;
  float s_m00;
  float s_m01;
  float s_m10;
  float s_m11;
  float s_m20;
  float s_m21;
  float s_pad2;
  float s_pad3;

  uint s_maxi;
  uint s_rori;
  uint s_pad4;
  uint s_pad5;
  uint s_pt_lo;
  uint s_pt_hi;
  uint s_dt_lo;
  uint s_dt_hi;
  uint s_dy_lo;
  uint s_dy_hi;
  uint s_pad6;
  uint s_pad7;
  float4 s_g0;
  float4 s_g1;
  float4 s_g2;
  float4 s_g3;
};

ByteAddressBuffer g_image : register(t0);

RWByteAddressBuffer g_segments : register(u0);
RWByteAddressBuffer g_segment_counter : register(u1);
RWByteAddressBuffer g_tile_offsets : register(u2);
RWByteAddressBuffer g_tile_counts : register(u3);
RWByteAddressBuffer g_entries : register(u4);
// One int per tile.
RWByteAddressBuffer g_backdrop : register(u5);
RWTexture2D<uint> g_target : register(u6);

void backdrop_add(uint tile_base, uint local_tile, int dir)
{
  uint old;
  g_backdrop.InterlockedAdd((tile_base + local_tile) * 4, asuint(dir), old);
}

#define BL_RASTER_DELTA_WALK
#include "rastercommon.hlsl"

SourceDesc source_from_cbuffer()
{
  SourceDesc s;
  s.kind = s_kind;
  s.width = s_width;
  s.height = s_height;
  s.flags = s_flags;
  s.extend = s_extend;
  s.filter = s_filter;
  s.image_base = 0u;
  s.color = g_color;
  s.m00 = s_m00;
  s.m01 = s_m01;
  s.m10 = s_m10;
  s.m11 = s_m11;
  s.m20 = s_m20;
  s.m21 = s_m21;
  s.maxi = s_maxi;
  s.rori = s_rori;
  s.pt_lo = s_pt_lo;
  s.pt_hi = s_pt_hi;
  s.dt_lo = s_dt_lo;
  s.dt_hi = s_dt_hi;
  s.dy_lo = s_dy_lo;
  s.dy_hi = s_dy_hi;
  s.g0 = s_g0;
  s.g1 = s_g1;
  s.g2 = s_g2;
  s.g3 = s_g3;
  return s;
}

[numthreads(64, 1, 1)]
void raster_clear(uint3 id : SV_DispatchThreadID)
{
  if (id.x < g_tile_count)
    g_backdrop.Store(id.x * 4, 0);
}

[numthreads(64, 1, 1)]
void raster_delta(uint3 group_id : SV_GroupID, uint3 thread_id : SV_GroupThreadID)
{
  uint index = g_base_index + group_id.x * 64 + thread_id.x;
  uint count = min(g_segment_counter.Load(0), g_segment_capacity);
  if (index >= count)
    return;

  delta_walk(asfloat(g_segments.Load4(index * 16)), 0u, g_tile_x0, g_tile_y0, g_tiles_x, g_tiles_y);
}

groupshared int s_scan[64];

// One group per tile row. Hillis-Steele inclusive scan over chunks of 64 tiles, the running total is carried from chunk
// to chunk, so rows of any width work.
[numthreads(64, 1, 1)]
void raster_scan(uint3 group_id : SV_GroupID, uint3 thread_id : SV_GroupThreadID)
{
  uint t = thread_id.x;
  uint row_base = group_id.x * g_tiles_x;
  int carry = 0;

  for (uint base = 0; base < g_tiles_x; base += 64) {
    uint x = base + t;
    int value = (x < g_tiles_x) ? asint(g_backdrop.Load((row_base + x) * 4)) : 0;

    s_scan[t] = value;
    GroupMemoryBarrierWithGroupSync();

    for (uint d = 1; d < 64; d <<= 1) {
      int v = (t >= d) ? s_scan[t - d] : 0;
      GroupMemoryBarrierWithGroupSync();
      s_scan[t] += v;
      GroupMemoryBarrierWithGroupSync();
    }

    if (x < g_tiles_x)
      g_backdrop.Store((row_base + x) * 4, asuint(carry + s_scan[t]));

    carry += s_scan[63];
    GroupMemoryBarrierWithGroupSync();
  }
}

[numthreads(16, 16, 1)]
void raster(uint3 group_id : SV_GroupID, uint t : SV_GroupIndex)
{
  // One group per tile of the grid box; `tile` indexes the box, (tx, ty) is the tile of the target.
  uint tile = group_id.y * g_tiles_x + group_id.x;
  uint tx = g_tile_x0 + group_id.x;
  uint ty = g_tile_y0 + group_id.y;

  // A tile outside the clip box has no pixel to write (uniform per group, so returning before the barriers is fine).
  if (tx * 16u >= g_clip_x1 || (tx + 1u) * 16u <= g_clip_x0 || ty * 16u >= g_clip_y1 || (ty + 1u) * 16u <= g_clip_y0)
    return;

  float tile_left = float(tx) * kTileSize;
  float tile_top = float(ty) * kTileSize;

  float px = float(t & 15u);
  float py = float(t >> 4);

  uint count = g_tile_counts.Load(tile * 4);
  uint offset = g_tile_offsets.Load(tile * 4);
  count = min(count, (g_bin_capacity > offset) ? (g_bin_capacity - offset) : 0u);
  uint segment_count = min(g_segment_counter.Load(0), g_segment_capacity);

  // Winding at the top-left corner of the tile.
  float acc = float(asint(g_backdrop.Load(tile * 4)));
  acc = accumulate_tile(t, px, py, tile_left, tile_top, offset, count, segment_count, acc);

  uint x = tx * 16u + (t & 15u);
  uint y = ty * 16u + (t >> 4);
  if (x >= g_width || y >= g_height || x < g_clip_x0 || y < g_clip_y0 || x >= g_clip_x1 || y >= g_clip_y1)
    return;

  uint mask = coverage_mask(acc, g_fill_rule, (g_flags >> 8) & 255u);
  if (mask == 0)
    return;

  g_src = source_from_cbuffer();
  uint2 xy = uint2(x, y);
  g_target[xy] = bl_composite_masked(g_comp_op, fetch_source(xy), g_target[xy], mask, (g_flags & 1u) != 0);
}
