// Shared curve math of the flatten pass (Task 6.9b): included by flatten.hlsl (one draw per dispatch) and merged.hlsl
// (all draws of a batch), moved here from flatten.hlsl unchanged except that the tolerance is a parameter.
//
// Record types: 0 = line (p0, p1), 1 = quad (p0, p1 control, p2), 2 = cubic (p0, p1 control, p2 control, p3).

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
