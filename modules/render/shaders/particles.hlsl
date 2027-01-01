#include <dazzle/render/scene.hlsli>

using namespace dazzle;

struct Constants {
  // Or emitters.
  uint particles;
  uint depth;
  uint emitter;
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
  nointerpolation float4 color : COLOR;
  nointerpolation float glow : GLOW;
  nointerpolation float softness : SOFTNESS;
  nointerpolation uint map : MAP;
};

struct Emitter {
  float3 position;
  float radius;
  float3 velocity;
  float spread;
  float3 direction;
  float speed;
  float3 acceleration;
  float drag;
  float3 wind;
  float variety;
  float4 start_color;
  float4 end_color;
  float start_size;
  float end_size;
  float rate;
  float life;
  uint first;
  float first_age;
  uint count;
  uint seed;
  float spin;
  float glow;
  float softness;
  uint map;
};

// Two triangles that face the camera.
Corner corner_of(Particle particle, uint id)
{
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
  output.color = particle.color;
  output.glow = particle.glow;
  output.softness = particle.softness;
  output.map = particle.map;
  return output;
}

Corner ParticleVS(uint id : SV_VertexID)
{
  StructuredBuffer<Particle> particles = ResourceDescriptorHeap[constants.particles];
  return corner_of(particles[id / 6], id);
}

float next_random(inout uint state)
{
  state = state * 747796405 + 2891336453;
  uint word = ((state >> ((state >> 28) + 4)) ^ state) * 277803737;
  return ((word >> 22 ^ word) >> 8) / 16777216.0;
}

// Where a particle is follows from when it began. The oldest come first, which are the farthest along.
Corner EmitterVS(uint id : SV_VertexID)
{
  StructuredBuffer<Emitter> emitters = ResourceDescriptorHeap[constants.particles];
  Emitter emitter = emitters[constants.emitter];
  uint index = id / 6;
  float age = emitter.first_age - index / emitter.rate;
  uint random = (emitter.first + index) * 2654435769 ^ emitter.seed * 1597334677;
  next_random(random);
  float life = emitter.life * (1 - emitter.variety * next_random(random));
  float part = age / life;
  if (part < 0 || part >= 1) {
    return (Corner)0;
  }
  // Evenly spread over the cone.
  float3 ahead = emitter.direction;
  float3 side = normalize(cross(abs(ahead.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0), ahead));
  float straight = lerp(1, cos(emitter.spread), next_random(random));
  float angle = next_random(random) * 2 * pi;
  float3 way = ahead * straight +
    (side * cos(angle) + cross(ahead, side) * sin(angle)) * sqrt(saturate(1 - straight * straight));
  float3 speed = way * emitter.speed * (1 - emitter.variety * next_random(random)) + emitter.velocity;
  // And over the ball.
  float up = next_random(random) * 2 - 1;
  float turn = next_random(random) * 2 * pi;
  float3 from = float3(sqrt(1 - up * up) * float2(cos(turn), sin(turn)), up);
  from = from.xzy * emitter.radius * pow(next_random(random), 1.0 / 3) + emitter.position - emitter.velocity * age;

  Particle particle;
  if (emitter.drag > 1e-3) {
    float3 steady = emitter.wind + emitter.acceleration / emitter.drag;
    particle.position = from + steady * age + (speed - steady) * (1 - exp(-emitter.drag * age)) / emitter.drag;
  } else {
    particle.position = from + speed * age + emitter.acceleration * (age * age / 2);
  }
  particle.size = lerp(emitter.start_size, emitter.end_size, part) * (1 - emitter.variety * next_random(random));
  particle.color = lerp(emitter.start_color, emitter.end_color, part);
  float2 spin = float2(next_random(random) * 2 - 1, next_random(random));
  particle.turn = emitter.spin > 0 ? spin.y * 2 * pi + spin.x * emitter.spin * age : 0;
  particle.glow = emitter.glow;
  particle.map = emitter.map;
  particle.softness = emitter.softness;
  return corner_of(particle, id);
}

float4 ParticlePS(Corner input) : SV_Target
{
  float4 color = input.color;
  if (input.map != no_index) {
    Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(input.map)];
    color *= map.SampleBias(linear_clamp, input.uv, frame.mip_bias);
  } else {
    // A soft round spot.
    float2 apart = input.uv * 2 - 1;
    color.a *= smoothstep(1, 0, length(apart));
  }
  if (input.softness > 0) {
    // Fades out where it would cut into a surface.
    Texture2D<float> depths = ResourceDescriptorHeap[constants.depth];
    float behind = frame.near_distance / max(depths.Load(int3(input.position.xy, 0)), 1e-7);
    float here = frame.near_distance / max(input.position.z, 1e-7);
    color.a *= saturate((behind - here) / input.softness);
  }
  float3 way = input.world - frame.camera;
  float distance = length(way);
  float4 clouds = clouds_before(input.world);
  float3 haze = through_fog(0, way / distance, distance) * clouds.a + clouds.rgb;
  // Haze covers what glows, but what glows does not bring haze of its own.
  float3 light = through_fog(color.rgb, way / distance, distance) * clouds.a + clouds.rgb - haze * input.glow;
  return float4(light * color.a, color.a * (1 - input.glow));
}
