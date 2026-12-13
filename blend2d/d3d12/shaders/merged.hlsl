// Merged draws (Task 6.9b, docs/design-proposal-task-6.9b.md): all draws of a group run in one set of passes instead
// of ~10 dependent dispatches per draw.
//
// Every draw has a tile box (Task 6.9a) and owns `tiles_x * tiles_y` "draw tiles" in `g_tiles`, back to back from
// `tile_base` (the host computes the bases). Entry points, dispatched in this order with a UAV barrier in between:
//
//   group_clear       zeroes the counters and the draw tiles, copies the draw table from the upload ring to `g_draws`.
//   flatten           one thread per curve record of the group (the draw is found by a binary search), the flatten
//                     step (flattencommon.hlsl); every segment also stores its draw index.
//   segment_pass      one thread per segment: the bin count (bincommon.hlsl) and the backdrop delta (rastercommon.hlsl
//                     delta_walk), both into the segment's draw tiles.
//   tile_scan_blocks  one group per 1024 draw tiles: exclusive scan of the counts inside the block, block sum out.
//   backdrop_scan     one group per draw-tile row: inclusive scan of the backdrop along the row.
//                     (tile_scan_blocks and backdrop_scan are independent and run without a barrier between them.)
//   tile_scan_top     one group: exclusive scan of the block sums, writes the entry total.
//   bin_fill          one thread per segment: the same walk as the count, slot = block prefix + local offset + cursor.
//   fine              one 16x16 group per screen tile of the group's union box: the threads test the draws in
//                     parallel and set one bit per draw that has something in the tile (Task 6.9b-2, replaces a
//                     sequential walk over all draws that cost ~95% of the pass); then the group walks the set bits IN
//                     ORDER and, for each, accumulates the draw's exact area coverage, applies its fill rule and
//                     composites it into the pixel, which stays in a register; the target is read and written once.
//
// The walks, the coverage, the fill rule and the composition are the code of bincommon.hlsl / rastercommon.hlsl /
// flattencommon.hlsl. Until Task 6.9b-3 the same code also ran as per-draw passes, and merged frames were byte
// identical to them; a group of one draw now plays that reference role in the tests.

cbuffer Constants : register(b0)
{
  uint g_draw_count;
  uint g_record_count;
  // Capacity of `g_segments` (the segment counter may exceed it).
  uint g_segment_capacity;
  // Capacity of `g_entries` (the entry total may exceed it).
  uint g_entry_capacity;
  uint g_draw_tile_count;
  uint g_row_count;
  uint g_block_count;
  uint g_width;
  uint g_height;
  // Bit 0: the destination has no alpha channel (XRGB32).
  uint g_flags;
  // Byte offset of the draw table in the upload ring (`g_image`).
  uint g_table_offset;
  // First tile of the union box the fine pass covers.
  uint g_union_x0;
  uint g_union_y0;
};

// The whole upload ring: curve records, style records, image pixels, gradient tables and the draw table, each at the
// byte offset the host recorded.
ByteAddressBuffer g_image : register(t0);
// The image cache in video memory (Task 6.11): pixels of the draws whose style record has bit 1 of `flags` set.
ByteAddressBuffer g_image_cache : register(t1);

RWByteAddressBuffer g_segments : register(u0);
// Dword 0: segment counter, dword 1: bin entry total.
RWByteAddressBuffer g_counters : register(u1);
// Draw index of every segment.
RWByteAddressBuffer g_segment_draw : register(u2);
// Per draw tile: count, cursor, local offset (within its block of 1024), backdrop.
RWByteAddressBuffer g_tiles : register(u3);
// Per block of 1024 draw tiles: the sum of its counts, then (after tile_scan_top) its exclusive prefix.
RWByteAddressBuffer g_blocks : register(u4);
RWByteAddressBuffer g_entries : register(u5);
// The draw table, copied by group_clear (64 bytes per draw, see kDraw* below).
RWByteAddressBuffer g_draws : register(u6);
RWTexture2D<uint> g_target : register(u7);

// Draw table, byte offsets inside a 64 byte entry (must match `BLD3D12MergedDraw` in d3d12merge_p.h).
static const uint kDrawStride = 64;
static const uint kDrawRecordOffset = 0;   // byte offset of the curve records in the upload ring
static const uint kDrawRecordFirst = 4;    // index of the draw's first record within the group
static const uint kDrawTileOrigin = 12;    // tile_x0 | tile_y0 << 16
static const uint kDrawTileSize = 16;      // tiles_x | tiles_y << 16
static const uint kDrawTileBase = 20;      // first draw tile
static const uint kDrawRowBase = 24;       // first draw-tile row
static const uint kDrawClip0 = 28;         // clip_x0 | clip_y0 << 16 (pixels)
static const uint kDrawClip1 = 32;         // clip_x1 | clip_y1 << 16 (pixels)
static const uint kDrawRaster = 36;        // fill_rule | has mask << 7 | comp_op << 8 | alpha << 16 | comp flags << 24
static const uint kDrawColor = 40;         // premultiplied 0xAARRGGBB
static const uint kDrawTolerance = 44;     // flatten tolerance (float)
static const uint kDrawStyleOffset = 48;   // byte offset of the style record in the upload ring
static const uint kDrawClipFrac = 52;      // clip edge fractions in 1/256 px: x0 | y0 << 8 | x1 << 16 | y1 << 24
static const uint kDrawMask = 56;          // byte offset of the mask record in the upload ring, 0 = no mask (Task 6.15)

static const uint kTileStride = 16;
static const uint kMaxDraws = 256;

void bin_visit(uint segment_index, uint tile_base, uint local_tile, bool fill)
{
  uint tile = tile_base + local_tile;
  if (!fill) {
    uint old;
    g_tiles.InterlockedAdd(tile * kTileStride + 0, 1, old);
  }
  else {
    uint cursor;
    g_tiles.InterlockedAdd(tile * kTileStride + 4, 1, cursor);
    // Never write outside the range reserved for this tile, even if the count and fill walks disagreed.
    if (cursor < g_tiles.Load(tile * kTileStride + 0)) {
      uint slot = g_blocks.Load((tile >> 10) * 4) + g_tiles.Load(tile * kTileStride + 8) + cursor;
      if (slot < g_entry_capacity)
        g_entries.Store(slot * 4, segment_index);
    }
  }
}

void backdrop_add(uint tile_base, uint local_tile, int dir)
{
  uint old;
  g_tiles.InterlockedAdd((tile_base + local_tile) * kTileStride + 12, asuint(dir), old);
}

#include "flattencommon.hlsl"
#include "bincommon.hlsl"
#define BL_RASTER_DELTA_WALK
#include "rastercommon.hlsl"

// Tile box of draw `d`: (tile_x0, tile_y0, tiles_x, tiles_y).
uint4 draw_box(uint d)
{
  uint2 v = g_draws.Load2(d * kDrawStride + kDrawTileOrigin);
  return uint4(v.x & 0xFFFFu, v.x >> 16, v.y & 0xFFFFu, v.y >> 16);
}

// Style record of a draw (written by `bl_d3d12_raster_upload_source()`), dword 6 holds the image base.
SourceDesc load_source(uint offset, uint color)
{
  uint4 a = g_image.Load4(offset + 0);
  uint4 b = g_image.Load4(offset + 16);
  uint4 c = g_image.Load4(offset + 32);
  uint4 d = g_image.Load4(offset + 64);
  uint4 e = g_image.Load4(offset + 80);

  SourceDesc s;
  s.kind = a.x;
  s.width = a.y;
  s.height = a.z;
  s.flags = a.w;
  s.extend = b.x;
  s.filter = b.y;
  s.image_base = b.z;
  s.color = color;
  s.m00 = asfloat(c.x);
  s.m01 = asfloat(c.y);
  s.m10 = asfloat(c.z);
  s.m11 = asfloat(c.w);
  float2 m2 = asfloat(g_image.Load2(offset + 48));
  s.m20 = m2.x;
  s.m21 = m2.y;
  s.maxi = d.x;
  s.rori = d.y;
  s.pt_lo = e.x;
  s.pt_hi = e.y;
  s.dt_lo = e.z;
  s.dt_hi = e.w;
  uint2 dy = g_image.Load2(offset + 96);
  s.dy_lo = dy.x;
  s.dy_hi = dy.y;
  s.g0 = asfloat(g_image.Load4(offset + 112));
  s.g1 = asfloat(g_image.Load4(offset + 128));
  s.g2 = asfloat(g_image.Load4(offset + 144));
  s.g3 = asfloat(g_image.Load4(offset + 160));
  return s;
}

// Index of the last entry of `table[0 .. n)` (ascending) that is <= `value`, `table[0]` must be <= `value`.
groupshared uint s_lookup[kMaxDraws];

uint find_draw(uint value, uint n)
{
  uint lo = 0;
  uint hi = n - 1u;
  while (lo < hi) {
    uint mid = (lo + hi + 1u) >> 1;
    if (s_lookup[mid] <= value)
      lo = mid;
    else
      hi = mid - 1u;
  }
  return lo;
}

// Loads dword `field` of every draw into `s_lookup`, `threads` threads per group.
void load_lookup(uint t, uint threads, uint field)
{
  for (uint d = t; d < g_draw_count; d += threads)
    s_lookup[d] = g_draws.Load(d * kDrawStride + field);
  GroupMemoryBarrierWithGroupSync();
}

[numthreads(64, 1, 1)]
void group_clear(uint3 id : SV_DispatchThreadID)
{
  uint i = id.x;
  if (i < g_draw_tile_count)
    g_tiles.Store4(i * kTileStride, uint4(0u, 0u, 0u, 0u));
  if (i < g_draw_count * (kDrawStride / 4u))
    g_draws.Store(i * 4u, g_image.Load(g_table_offset + i * 4u));
  if (i == 0)
    g_counters.Store2(0, uint2(0u, 0u));
}

[numthreads(64, 1, 1)]
void flatten(uint3 group_id : SV_GroupID, uint3 thread_id : SV_GroupThreadID)
{
  load_lookup(thread_id.x, 64u, kDrawRecordFirst);

  uint index = group_id.x * 64 + thread_id.x;

  uint type = 0;
  float2 p0 = 0, p1 = 0, p2 = 0, p3 = 0;
  uint n = 0;
  uint d = 0;

  // Out of range threads must still take part in the wave operations below, so there is no early return.
  if (index < g_record_count) {
    d = find_draw(index, g_draw_count);
    uint first = s_lookup[d];
    uint offset = g_draws.Load(d * kDrawStride + kDrawRecordOffset) + (index - first) * kRecordStride;
    float tolerance = asfloat(g_draws.Load(d * kDrawStride + kDrawTolerance));
    type = g_image.Load(offset);
    p0 = asfloat(g_image.Load2(offset + 4));
    p1 = asfloat(g_image.Load2(offset + 12));
    p2 = asfloat(g_image.Load2(offset + 20));
    p3 = asfloat(g_image.Load2(offset + 28));
    n = segment_count(type, p0, p1, p2, p3, tolerance);
  }

  uint prefix = WavePrefixSum(n);
  uint total = WaveActiveSum(n);

  uint base = 0;
  if (WaveIsFirstLane() && total != 0)
    g_counters.InterlockedAdd(0, total, base);
  base = WaveReadLaneFirst(base);

  float2 end = (type == kTypeLine) ? p1 : ((type == kTypeQuad) ? p2 : p3);
  float2 prev = p0;

  for (uint i = 1; i <= n; i++) {
    float2 next = (i == n) ? end : eval_curve(type, p0, p1, p2, p3, float(i) / float(n));
    uint slot = base + prefix + i - 1;
    if (slot < g_segment_capacity) {
      g_segments.Store4(slot * 16, asuint(float4(prev, next)));
      g_segment_draw.Store(slot * 4, d);
    }
    prev = next;
  }
}

[numthreads(64, 1, 1)]
void segment_pass(uint3 id : SV_DispatchThreadID)
{
  uint index = id.x;
  uint count = min(g_counters.Load(0), g_segment_capacity);
  if (index >= count)
    return;

  float4 seg = asfloat(g_segments.Load4(index * 16));
  uint d = g_segment_draw.Load(index * 4);
  uint4 box = draw_box(d);
  uint tile_base = g_draws.Load(d * kDrawStride + kDrawTileBase);

  bin_walk(seg, index, false, tile_base, box.x, box.y, box.z, box.w);
  delta_walk(seg, tile_base, box.x, box.y, box.z, box.w);
}

groupshared uint s_sums[1024];

// Inclusive Hillis-Steele scan of `value` over the 1024 threads of the group, returns the thread's inclusive sum.
uint scan_1024(uint t, uint value)
{
  s_sums[t] = value;
  GroupMemoryBarrierWithGroupSync();

  for (uint d = 1; d < 1024; d <<= 1) {
    uint v = (t >= d) ? s_sums[t - d] : 0;
    GroupMemoryBarrierWithGroupSync();
    s_sums[t] += v;
    GroupMemoryBarrierWithGroupSync();
  }
  return s_sums[t];
}

[numthreads(1024, 1, 1)]
void tile_scan_blocks(uint3 group_id : SV_GroupID, uint t : SV_GroupIndex)
{
  uint i = group_id.x * 1024 + t;
  uint count = (i < g_draw_tile_count) ? g_tiles.Load(i * kTileStride) : 0u;
  uint inclusive = scan_1024(t, count);

  if (i < g_draw_tile_count)
    g_tiles.Store(i * kTileStride + 8, inclusive - count);
  if (t == 1023)
    g_blocks.Store(group_id.x * 4, inclusive);
}

[numthreads(1024, 1, 1)]
void tile_scan_top(uint t : SV_GroupIndex)
{
  uint sum = (t < g_block_count) ? g_blocks.Load(t * 4) : 0u;
  uint inclusive = scan_1024(t, sum);

  if (t < g_block_count)
    g_blocks.Store(t * 4, inclusive - sum);
  if (t == 1023)
    g_counters.Store(4, inclusive);
}

groupshared int s_scan[64];

// One group per draw-tile row (rows of all draws back to back). The same chunked Hillis-Steele scan as raster_scan.
[numthreads(64, 1, 1)]
void backdrop_scan(uint3 group_id : SV_GroupID, uint3 thread_id : SV_GroupThreadID)
{
  uint t = thread_id.x;
  load_lookup(t, 64u, kDrawRowBase);

  uint d = find_draw(group_id.x, g_draw_count);
  uint4 box = draw_box(d);
  uint tiles_x = box.z;
  uint row_base = g_draws.Load(d * kDrawStride + kDrawTileBase) + (group_id.x - s_lookup[d]) * tiles_x;
  int carry = 0;

  for (uint base = 0; base < tiles_x; base += 64) {
    uint x = base + t;
    int value = (x < tiles_x) ? asint(g_tiles.Load((row_base + x) * kTileStride + 12)) : 0;

    s_scan[t] = value;
    GroupMemoryBarrierWithGroupSync();

    for (uint dd = 1; dd < 64; dd <<= 1) {
      int v = (t >= dd) ? s_scan[t - dd] : 0;
      GroupMemoryBarrierWithGroupSync();
      s_scan[t] += v;
      GroupMemoryBarrierWithGroupSync();
    }

    if (x < tiles_x)
      g_tiles.Store((row_base + x) * kTileStride + 12, asuint(carry + s_scan[t]));

    carry += s_scan[63];
    GroupMemoryBarrierWithGroupSync();
  }
}

[numthreads(64, 1, 1)]
void bin_fill(uint3 id : SV_DispatchThreadID)
{
  uint index = id.x;
  uint count = min(g_counters.Load(0), g_segment_capacity);
  if (index >= count)
    return;

  float4 seg = asfloat(g_segments.Load4(index * 16));
  uint d = g_segment_draw.Load(index * 4);
  uint4 box = draw_box(d);
  uint tile_base = g_draws.Load(d * kDrawStride + kDrawTileBase);

  bin_walk(seg, index, true, tile_base, box.x, box.y, box.z, box.w);
}

// Mask byte of a `fill_mask()` draw at target pixel (x, y) (Task 6.15). The record (`bl_d3d12_raster_upload_source()`)
// holds the base of the packed A8 rows, `width | height << 16`, the target pixel of the first byte and flags (bit 1:
// the rows are in the image cache). Pixels outside the mask get 0.
uint load_mask(uint record, uint x, uint y)
{
  uint4 r = g_image.Load4(record);
  uint flags = g_image.Load(record + 16u);
  uint mx = uint(int(x) - asint(r.z));
  uint my = uint(int(y) - asint(r.w));
  uint width = r.y & 0xFFFFu;
  if (mx >= width || my >= (r.y >> 16))
    return 0u;
  return load_byte(r.x + my * width + mx, (flags & 2u) != 0u);
}

// Draws that touch the group's tile, one bit per draw (Task 6.9b-2): bit `d & 31` of word `d >> 5`.
groupshared uint s_hits[kMaxDraws / 32u];

// Draw tile of draw `d` at screen tile (tx, ty), or 0xFFFFFFFF if the draw has nothing there: the tile is outside the
// draw's tile box or outside its clip box, or the draw has neither a segment nor a winding in it.
uint draw_tile_at(uint d, uint tx, uint ty)
{
  uint4 box = draw_box(d);
  if (tx < box.x || tx >= box.x + box.z || ty < box.y || ty >= box.y + box.w)
    return 0xFFFFFFFFu;

  uint2 clip = g_draws.Load2(d * kDrawStride + kDrawClip0);
  uint clip_x0 = clip.x & 0xFFFFu;
  uint clip_y0 = clip.x >> 16;
  uint clip_x1 = clip.y & 0xFFFFu;
  uint clip_y1 = clip.y >> 16;
  // A tile outside the clip box has no pixel to write.
  if (tx * 16u >= clip_x1 || (tx + 1u) * 16u <= clip_x0 || ty * 16u >= clip_y1 || (ty + 1u) * 16u <= clip_y0)
    return 0xFFFFFFFFu;

  uint tile = g_draws.Load(d * kDrawStride + kDrawTileBase) + (ty - box.y) * box.z + (tx - box.x);
  uint2 td = g_tiles.Load2(tile * kTileStride);
  uint backdrop = g_tiles.Load(tile * kTileStride + 12);
  // No segment and no winding: the draw covers nothing of the tile.
  if (td.x == 0u && backdrop == 0u)
    return 0xFFFFFFFFu;
  return tile;
}

// One group per screen tile of the union box. The threads first test the draws in parallel (thread t: draws t,
// t + 256, ...) and set a bit for each draw that touches the tile; the group then walks the set bits from the lowest
// up, which is the order of the draws, and keeps the pixel in a register.
[numthreads(16, 16, 1)]
void fine(uint3 group_id : SV_GroupID, uint t : SV_GroupIndex)
{
  uint tx = g_union_x0 + group_id.x;
  uint ty = g_union_y0 + group_id.y;

  if (t < kMaxDraws / 32u)
    s_hits[t] = 0u;
  GroupMemoryBarrierWithGroupSync();

  for (uint i = t; i < g_draw_count; i += 256u) {
    if (draw_tile_at(i, tx, ty) != 0xFFFFFFFFu)
      InterlockedOr(s_hits[i >> 5], 1u << (i & 31u));
  }
  GroupMemoryBarrierWithGroupSync();

  float tile_left = float(tx) * kTileSize;
  float tile_top = float(ty) * kTileSize;

  float px = float(t & 15u);
  float py = float(t >> 4);
  uint x = tx * 16u + (t & 15u);
  uint y = ty * 16u + (t >> 4);
  uint2 xy = uint2(x, y);
  bool in_target = x < g_width && y < g_height;

  uint segment_count = min(g_counters.Load(0), g_segment_capacity);
  uint dst = 0;
  bool loaded = false;
  bool changed = false;

  // Everything that decides whether a draw is processed is uniform across the group (the barriers in
  // accumulate_tile() require it): the bits are read after the barrier above.
  uint word = 0;
  uint word_count = (g_draw_count + 31u) >> 5;
  uint bits = 0u;

  for (;;) {
    // Next set bit: the next draw (in order) that touches the tile.
    while (bits == 0u && word < word_count)
      bits = s_hits[word++];
    if (bits == 0u)
      break;

    uint d = (word - 1u) * 32u + firstbitlow(bits);
    bits &= bits - 1u;

    uint tile = draw_tile_at(d, tx, ty);
    uint2 clip = g_draws.Load2(d * kDrawStride + kDrawClip0);
    uint clip_x0 = clip.x & 0xFFFFu;
    uint clip_y0 = clip.x >> 16;
    uint clip_x1 = clip.y & 0xFFFFu;
    uint clip_y1 = clip.y >> 16;
    uint4 td = g_tiles.Load4(tile * kTileStride);

    uint count = td.x;
    uint offset = g_blocks.Load((tile >> 10) * 4) + td.z;
    count = min(count, (g_entry_capacity > offset) ? (g_entry_capacity - offset) : 0u);

    // Winding at the top-left corner of the tile.
    float acc = float(asint(td.w));

    // Fractions of the clip box edges in 1/256 px (Task 6.14): x0 / y0 lie that far inside their first pixel, x1 / y1
    // that far before the end of their last one. All zero (an aligned box) keeps the whole-pixel path; the branch is
    // uniform (one draw per iteration).
    uint clip_frac = g_draws.Load(d * kDrawStride + kDrawClipFrac);
    if (clip_frac == 0u) {
      acc = accumulate_tile(t, px, py, tile_left, tile_top, offset, count, segment_count, acc);
    }
    else {
      // The part of the pixel inside the clip box, tile-local. Pixels outside the box get an empty part; they are not
      // written (the integer clip test below), whatever their result.
      float4 cb = float4(float(clip_x0) + float(clip_frac & 255u) * (1.0 / 256.0),
                         float(clip_y0) + float((clip_frac >> 8) & 255u) * (1.0 / 256.0),
                         float(clip_x1) - float((clip_frac >> 16) & 255u) * (1.0 / 256.0),
                         float(clip_y1) - float(clip_frac >> 24) * (1.0 / 256.0)) - float4(tile_left, tile_top, tile_left, tile_top);
      float4 q;
      q.xy = clamp(cb.xy, float2(px, py), float2(px, py) + 1.0);
      q.zw = clamp(cb.zw, q.xy, float2(px, py) + 1.0);
      if (q.z <= q.x || q.w <= q.y)
        q = float4(px, py, px + 1.0, py + 1.0);
      acc = accumulate_tile_clipped(t, q, tile_left, tile_top, offset, count, segment_count, acc);
    }

    // Per pixel from here on (no barrier follows in this iteration).
    if (in_target && x >= clip_x0 && y >= clip_y0 && x < clip_x1 && y < clip_y1) {
      uint4 raster = g_draws.Load4(d * kDrawStride + kDrawRaster);
      uint fill_rule = raster.x & 127u;
      uint comp_op = (raster.x >> 8) & 255u;
      uint alpha = (raster.x >> 16) & 255u;
      uint comp_flags = raster.x >> 24;
      uint coverage = coverage_mask(acc, fill_rule, 255u);
      // A `fill_mask()` draw (Task 6.15, bit 7 of the fill rule byte) multiplies its box coverage by the mask byte.
      // Inside the box the coverage is 255, so `mask` below is the CPU's vmask value `udiv255(byte * alpha)`. Draws
      // without a mask don't read kDrawMask (the bit comes with the raster dword, which is loaded anyway).
      if ((raster.x & 0x80u) != 0u && coverage != 0u) {
        uint m = coverage * load_mask(g_draws.Load(d * kDrawStride + kDrawMask), x, y);
        coverage = ((m + 128u) * 257u) >> 16;
      }
      uint mask = (alpha == 255u || coverage == 0u) ? coverage : (coverage * alpha + 127u) / 255u;
      if (mask != 0) {
        bool opaque_dst = (g_flags & 1u) != 0;
        if (!loaded) {
          // An XRGB32 target's alpha byte is undefined (the CPU leaves premultiplied values there), it reads as 255.
          dst = g_target[xy];
          if (opaque_dst)
            dst |= 0xFF000000u;
          loaded = true;
        }

        uint solid_id = (comp_flags >> kCompFlagSolidIdShift) & 3u;
        uint src;
        if (solid_id != 0u) {
          src = bl_solid_id_source(solid_id);
        }
        else {
          g_src = load_source(g_draws.Load(d * kDrawStride + kDrawStyleOffset), raster.y);
          src = fetch_source(xy);
        }

        if (comp_op <= kCompOpPlus)
          dst = bl_composite_masked(comp_op, src, dst, mask, opaque_dst);
        else
          dst = bl_blend_masked(comp_op, comp_flags, src, dst, mask, coverage == 255u, opaque_dst);
        changed = true;
      }
    }
  }

  if (changed)
    g_target[xy] = dst;
}
