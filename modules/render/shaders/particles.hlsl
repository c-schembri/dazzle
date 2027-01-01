#include "scene.hlsli"

struct Constants {
  uint particles;
  uint depth;
};

ConstantBuffer<Constants> constants : register(b0);

struct Particle {
  float3 position;
  float size;
  float4 color;
  float turn;
  float glow;
  uint map;
  float softness;
};

struct Corner {
  float4 position : SV_Position;
  float2 uv : UV;
  float3 world : WORLD;
  nointerpolation uint particle : PARTICLE;
};

// Two triangles that face the camera.
Corner ParticleVS(uint id : SV_VertexID)
{
  StructuredBuffer<Particle> particles = ResourceDescriptorHeap[constants.particles];
  Particle particle = particles[id / 6];
  static const float2 corners[6] = {{-1, -1}, {1, -1}, {1, 1}, {-1, -1}, {1, 1}, {-1, 1}};
  float2 corner = corners[id % 6];
  float s;
  float c;
  sincos(particle.turn, s, c);
  float2 turned = float2(corner.x * c - corner.y * s, corner.x * s + corner.y * c) * particle.size;
  Corner output;
  output.world = particle.position + frame.view[0].xyz * turned.x + frame.view[1].xyz * turned.y;
  output.position = mul(frame.view_projection, float4(output.world, 1));
  output.position.xy += frame.jitter * output.position.w;
  output.uv = corner * float2(0.5, -0.5) + 0.5;
  output.particle = id / 6;
  return output;
}

float4 ParticlePS(Corner input) : SV_Target
{
  StructuredBuffer<Particle> particles = ResourceDescriptorHeap[constants.particles];
  Particle particle = particles[input.particle];
  float4 color = particle.color;
  if (particle.map != no_index) {
    Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(particle.map)];
    color *= map.SampleBias(linear_clamp, input.uv, frame.mip_bias);
  } else {
    // A soft round spot.
    float2 apart = input.uv * 2 - 1;
    color.a *= smoothstep(1, 0, length(apart));
  }
  if (particle.softness > 0) {
    // Fades out where it would cut into a surface.
    Texture2D<float> depths = ResourceDescriptorHeap[constants.depth];
    float behind = frame.near_distance / max(depths.Load(int3(input.position.xy, 0)), 1e-7);
    float here = frame.near_distance / max(input.position.z, 1e-7);
    color.a *= saturate((behind - here) / particle.softness);
  }
  float3 way = input.world - frame.camera;
  float distance = length(way);
  float3 haze = through_fog(0, way / distance, distance);
  // Haze covers what glows, but what glows does not bring haze of its own.
  float3 light = through_fog(color.rgb, way / distance, distance) - haze * particle.glow;
  return float4(light * color.a, color.a * (1 - particle.glow));
}
