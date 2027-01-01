// A surface and a sky, to see that the files of the renderer came along.
#ifdef SKY
#define SKY_COLOR plain_sky
#include <dazzle/render/sky.hlsli>

float3 plain_sky(float3 direction, bool seen)
{
  return 0.5;
}
#else
#define SURFACE_PIXEL plain
#include <dazzle/render/surface.hlsli>

void plain(dazzle::SurfacePoint at, inout dazzle::Surface surface)
{
  surface.color = 0.5;
}
#endif
