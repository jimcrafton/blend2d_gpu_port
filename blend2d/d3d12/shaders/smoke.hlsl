// Build-sanity compute shader: verifies the dxc -> header pipeline (Task 2.1).
// Each thread writes its global index into the output buffer.

RWByteAddressBuffer g_out : register(u0);

[numthreads(64, 1, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  g_out.Store(tid.x * 4, tid.x);
}
