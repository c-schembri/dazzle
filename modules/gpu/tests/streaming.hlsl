#include <dazzle/bindings.hlsli>

struct Constants {
  uint image;
  uint target;
  uint feedback;
  float scale;
};

ConstantBuffer<Constants> constants : register(b0);

// Samples an image as if it covered the target scale times, and records what that needs.
float4 FeedbackPS(float4 position : SV_Position) : SV_Target
{
  Texture2D<float4> image = ResourceDescriptorHeap[constants.image];
  FeedbackTexture2D<SAMPLER_FEEDBACK_MIN_MIP> feedback = ResourceDescriptorHeap[constants.feedback];
  float2 place = position.xy * constants.scale;
  feedback.WriteSamplerFeedback(image, linear_clamp, place);
  return image.Sample(linear_clamp, place);
}

// Reads the middle of two tiles, with word on whether they have memory.
[numthreads(1, 1, 1)]
void ReadLevelsCS(uint3 id : SV_DispatchThreadID)
{
  Texture2D<float4> image = ResourceDescriptorHeap[constants.image];
  RWStructuredBuffer<uint> target = ResourceDescriptorHeap[constants.target];
  uint status;
  float4 color = image.Load(int3(id.x * 128 + 64, 64, 0), 0, status);
  target[id.x] = uint(color.r * 255 + 0.5) + (CheckAccessFullyMapped(status) ? 1000 : 0);
}
