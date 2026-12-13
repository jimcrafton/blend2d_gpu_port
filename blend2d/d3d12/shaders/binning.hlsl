// Pass 2 of the pure compute pipeline (Task 3.2): bins line segments into 16x16 pixel tiles, one draw per dispatch.
// (Since Task 6.9b the draws of a batch normally go through merged.hlsl; this per-draw path is kept as the reference
// the merged path is compared against.)
//
// The pass is split into four entry points, dispatched in this order with a UAV barrier in between:
//
//   bin_clear  zeroes the per-tile counts and the total.
//   bin_count  one thread per segment, walks the tiles the segment touches and counts them per tile.
//   bin_scan   one group, exclusive prefix sum of the counts -> per-tile offsets, zeroes the cursors, writes the total.
//   bin_fill   same walk as bin_count, appends the segment index at `offset[tile] + cursor[tile]++`.
//
// Result: `g_entries[g_tile_offsets[t] .. + g_tile_counts[t])` lists the segment indexes (into `g_segments`) that touch
// tile `t = (ty - tile_y0) * tiles_x + (tx - tile_x0)`. The order inside a tile is arbitrary (atomic arrival order).
// Since Task 6.9a the grid is a box of the target's tiles (the draw's tiles) instead of all of them; "grid" below means
// that box.
//
// The walk and its rules (closed tiles, parts left of the grid clamped into its first column, parts above, below and
// right of it dropped) are in bincommon.hlsl (Task 6.9b), shared with merged.hlsl.
//
// Overflow: counts and the total keep counting, entries past `g_bin_capacity` are not stored. The host maps
// total > capacity to an out of memory error.

cbuffer Constants : register(b0)
{
  uint g_tiles_x;
  uint g_tiles_y;
  // Capacity of `g_segments` (the flatten pass counter may exceed it).
  uint g_segment_capacity;
  uint g_bin_capacity;
  // Index of the first segment handled by this dispatch (a multiple of the group size).
  uint g_base_index;
  uint g_tile_count;
  // First tile column / row of the grid (Task 6.9a). The grid is the box [g_tile_x0, g_tile_x0 + g_tiles_x) x
  // [g_tile_y0, g_tile_y0 + g_tiles_y) of the target's tiles; tile indexes are local to it. Segment coordinates stay
  // absolute (target pixels), so every float operation is the same as for a grid at (0, 0).
  uint g_tile_x0;
  uint g_tile_y0;
};

RWByteAddressBuffer g_segments : register(u0);
RWByteAddressBuffer g_segment_counter : register(u1);
RWByteAddressBuffer g_tile_counts : register(u2);
RWByteAddressBuffer g_tile_offsets : register(u3);
RWByteAddressBuffer g_tile_cursors : register(u4);
RWByteAddressBuffer g_entries : register(u5);
RWByteAddressBuffer g_total : register(u6);

// Called by `bin_walk()` for every tile of the segment. `fill == false` counts, `fill == true` stores `segment_index`.
void bin_visit(uint segment_index, uint tile_base, uint local_tile, bool fill)
{
  uint tile = tile_base + local_tile;
  if (!fill) {
    uint old;
    g_tile_counts.InterlockedAdd(tile * 4, 1, old);
  }
  else {
    uint cursor;
    g_tile_cursors.InterlockedAdd(tile * 4, 1, cursor);
    // Never write outside the range reserved for this tile, even if the count and fill walks disagreed.
    if (cursor < g_tile_counts.Load(tile * 4)) {
      uint slot = g_tile_offsets.Load(tile * 4) + cursor;
      if (slot < g_bin_capacity)
        g_entries.Store(slot * 4, segment_index);
    }
  }
}

#include "bincommon.hlsl"

void process(uint3 group_id, uint3 thread_id, bool fill)
{
  uint index = g_base_index + group_id.x * 64 + thread_id.x;
  uint count = min(g_segment_counter.Load(0), g_segment_capacity);
  if (index < count)
    bin_walk(asfloat(g_segments.Load4(index * 16)), index, fill, 0u, g_tile_x0, g_tile_y0, g_tiles_x, g_tiles_y);
}

[numthreads(64, 1, 1)]
void bin_clear(uint3 id : SV_DispatchThreadID)
{
  if (id.x < g_tile_count)
    g_tile_counts.Store(id.x * 4, 0);
  if (id.x == 0)
    g_total.Store(0, 0);
}

[numthreads(64, 1, 1)]
void bin_count(uint3 group_id : SV_GroupID, uint3 thread_id : SV_GroupThreadID)
{
  process(group_id, thread_id, false);
}

groupshared uint s_sums[1024];

[numthreads(1024, 1, 1)]
void bin_scan(uint t : SV_GroupIndex)
{
  uint chunk = (g_tile_count + 1023) / 1024;
  uint begin = min(t * chunk, g_tile_count);
  uint end = min(begin + chunk, g_tile_count);

  uint sum = 0;
  for (uint i = begin; i < end; i++)
    sum += g_tile_counts.Load(i * 4);

  s_sums[t] = sum;
  GroupMemoryBarrierWithGroupSync();

  // Inclusive Hillis-Steele scan over the 1024 chunk sums.
  for (uint d = 1; d < 1024; d <<= 1) {
    uint v = (t >= d) ? s_sums[t - d] : 0;
    GroupMemoryBarrierWithGroupSync();
    s_sums[t] += v;
    GroupMemoryBarrierWithGroupSync();
  }

  uint run = s_sums[t] - sum;
  for (uint j = begin; j < end; j++) {
    g_tile_offsets.Store(j * 4, run);
    g_tile_cursors.Store(j * 4, 0);
    run += g_tile_counts.Load(j * 4);
  }

  if (t == 1023)
    g_total.Store(0, s_sums[t]);
}

[numthreads(64, 1, 1)]
void bin_fill(uint3 group_id : SV_GroupID, uint3 thread_id : SV_GroupThreadID)
{
  process(group_id, thread_id, true);
}
