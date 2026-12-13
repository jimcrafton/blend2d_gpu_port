// Curve math of the flatten step of merged.hlsl (Task 3.1). Written for the per-draw flatten.hlsl, moved here in Task
// 6.9b unchanged except that the tolerance is a parameter, kept when flatten.hlsl was removed (Task 6.9b-3).
//
// One thread per curve record computes how many segments its curve needs (Wang's formula), the wave aggregates the
// counts with WavePrefixSum() / WaveActiveSum() so that only the first lane performs one global atomic add per wave,
// and every lane writes its segments at `base + prefix`. Nothing depends on the wave width. Segments are appended in
// arbitrary order (atomic arrival order); the later steps do not depend on it. The counter can exceed the capacity,
// segments past it are not stored and the host reports an overflow.
//
// Record layout (9 dwords): type, p0.xy, p1.xy, p2.xy, p3.xy. Types: 0 = line (p0, p1), 1 = quad (p0, p1 control,
// p2), 2 = cubic (p0, p1 control, p2 control, p3). Segment layout (4 floats): a.xy, b.xy.

#ifndef BLEND2D_D3D12_FLATTENCOMMON_HLSL
#define BLEND2D_D3D12_FLATTENCOMMON_HLSL

static const uint kRecordStride = 36;
static const uint kMaxSubdivisions = 256;

static const uint kTypeLine = 0;
static const uint kTypeQuad = 1;

// Wang's formula: n segments keep the chord error below `tol` when n >= sqrt(d (d - 1) / 8 * M / tol), where d is the
// degree and M the largest second difference of the control polygon.
uint segment_count(uint type, float2 p0, float2 p1, float2 p2, float2 p3, float tolerance)
{
  if (type == kTypeLine)
    return 1;

  float m;
  float k;
  if (type == kTypeQuad) {
    m = length(p0 - 2.0 * p1 + p2);
    k = 0.25;
  }
  else {
    m = max(length(p0 - 2.0 * p1 + p2), length(p1 - 2.0 * p2 + p3));
    k = 0.75;
  }

  float n = ceil(sqrt(k * m / tolerance));
  return uint(clamp(n, 1.0, float(kMaxSubdivisions)));
}

float2 eval_curve(uint type, float2 p0, float2 p1, float2 p2, float2 p3, float t)
{
  float u = 1.0 - t;
  if (type == kTypeQuad)
    return (u * u) * p0 + (2.0 * u * t) * p1 + (t * t) * p2;
  return (u * u * u) * p0 + (3.0 * u * u * t) * p1 + (3.0 * u * t * t) * p2 + (t * t * t) * p3;
}

#endif // BLEND2D_D3D12_FLATTENCOMMON_HLSL
