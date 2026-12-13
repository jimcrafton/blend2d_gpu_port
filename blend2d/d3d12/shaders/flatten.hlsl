// Pass 1 of the pure compute pipeline (Task 3.1): flattens Bezier curves into line segments, one draw per dispatch.
// (Since Task 6.9b the draws of a batch normally go through merged.hlsl; this per-draw path is kept as the reference
// the merged path is compared against. The curve math is in flattencommon.hlsl, shared with merged.hlsl.)
//
// One thread per curve record. Each thread computes how many segments its curve needs, then the wave aggregates the
// counts with WavePrefixSum() / WaveActiveSum() so that only the first lane performs a single global atomic add per
// wave. The returned base offset is broadcast to the wave and every lane writes its own segments at
// `base + prefix`. Nothing depends on the wave width (Wave32 / Wave64 / anything else).
//
// Segments of different waves are appended in arbitrary order (atomic arrival order); the following passes do not
// depend on segment order.
//
// Record layout (`g_records`, 9 dwords): type, p0.xy, p1.xy, p2.xy, p3.xy
//   type 0 = line  (p0, p1)
//   type 1 = quad  (p0, p1 control, p2)
//   type 2 = cubic (p0, p1 control, p2 control, p3)
// Segment layout (`g_segments`, 4 floats): a.xy, b.xy
//
// `g_counter` holds the total number of segments requested. It can exceed `g_capacity`, in which case the segments
// past the capacity are not stored and the host reports an overflow.

#include "flattencommon.hlsl"

cbuffer Constants : register(b0)
{
  uint g_record_count;
  uint g_capacity;
  float g_tolerance;
  // Index of the first record handled by this dispatch (a multiple of the group size).
  uint g_base_index;
};

ByteAddressBuffer g_records : register(t0);
RWByteAddressBuffer g_segments : register(u0);
RWByteAddressBuffer g_counter : register(u1);

float2 load_point(uint offset)
{
  return asfloat(g_records.Load2(offset));
}

[numthreads(64, 1, 1)]
void main(uint3 group_id : SV_GroupID, uint3 thread_id : SV_GroupThreadID)
{
  uint index = g_base_index + group_id.x * 64 + thread_id.x;

  uint type = 0;
  float2 p0 = 0, p1 = 0, p2 = 0, p3 = 0;
  uint n = 0;

  // Out of range threads must still take part in the wave operations below, so there is no early return.
  if (index < g_record_count) {
    uint offset = index * kRecordStride;
    type = g_records.Load(offset);
    p0 = load_point(offset + 4);
    p1 = load_point(offset + 12);
    p2 = load_point(offset + 20);
    p3 = load_point(offset + 28);
    n = segment_count(type, p0, p1, p2, p3, g_tolerance);
  }

  uint prefix = WavePrefixSum(n);
  uint total = WaveActiveSum(n);

  uint base = 0;
  if (WaveIsFirstLane() && total != 0)
    g_counter.InterlockedAdd(0, total, base);
  base = WaveReadLaneFirst(base);

  float2 end = (type == kTypeLine) ? p1 : ((type == kTypeQuad) ? p2 : p3);
  float2 prev = p0;

  for (uint i = 1; i <= n; i++) {
    // The last point is the exact end point, and the previous point is carried over, so neighboring segments (and
    // neighboring curves) share bit identical vertices.
    float2 next = (i == n) ? end : eval_curve(type, p0, p1, p2, p3, float(i) / float(n));
    uint slot = base + prefix + i - 1;
    if (slot < g_capacity)
      g_segments.Store4(slot * 16, asuint(float4(prev, next)));
    prev = next;
  }
}

// Zeroes the counter, dispatched (1 group) before the flatten dispatches.
[numthreads(1, 1, 1)]
void clear_counter()
{
  g_counter.Store(0, 0);
}
