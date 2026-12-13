// Test compute shader: writes a deterministic pattern into a R32_UINT render target (Task 2.3 read-back test).
// Pixel (x, y) receives the PRGB32 value 0xFF000000 | (x & 255) << 16 | (y & 255) << 8 | ((x + y) & 255).

cbuffer Constants : register(b0)
{
  uint g_width;
  uint g_height;
};

RWTexture2D<uint> g_target : register(u0);

[numthreads(8, 8, 1)]
void main(uint3 tid : SV_DispatchThreadID)
{
  if (tid.x >= g_width || tid.y >= g_height)
    return;

  uint r = tid.x & 255;
  uint g = tid.y & 255;
  uint b = (tid.x + tid.y) & 255;
  g_target[tid.xy] = 0xFF000000u | (r << 16) | (g << 8) | b;
}
