#include <dazzle/bindings.hlsli>

struct Constants {
  uint scene;
  uint target;
};

ConstantBuffer<Constants> constants : register(b0);

static const uint side = 16;

RayDesc ray_at(uint2 id)
{
  RayDesc ray;
  ray.Origin = float3((id + 0.5) / side * 2 - 1, -5);
  ray.Direction = float3(0, 0, 1);
  ray.TMin = 0;
  ray.TMax = 100;
  return ray;
}

// The instance that each ray hits, plus one.
[shader("compute")]
[numthreads(1, 1, 1)]
void InlineRaysCS(uint3 id : SV_DispatchThreadID)
{
  RaytracingAccelerationStructure scene = ResourceDescriptorHeap[constants.scene];
  RWStructuredBuffer<uint> target = ResourceDescriptorHeap[constants.target];
  RayQuery<RAY_FLAG_FORCE_OPAQUE> query;
  query.TraceRayInline(scene, RAY_FLAG_NONE, 255, ray_at(id.xy));
  query.Proceed();
  bool hit = query.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
  target[id.x + id.y * side] = hit ? query.CommittedInstanceID() + 1 : 0;
}

struct Payload {
  uint value;
};

[shader("raygeneration")]
void Generate()
{
  RaytracingAccelerationStructure scene = ResourceDescriptorHeap[constants.scene];
  RWStructuredBuffer<uint> target = ResourceDescriptorHeap[constants.target];
  uint2 id = DispatchRaysIndex().xy;
  Payload payload;
  payload.value = 99;
  TraceRay(scene, RAY_FLAG_NONE, 255, 0, 1, 0, ray_at(id), payload);
  target[id.x + id.y * side] = payload.value;
}

[shader("miss")]
void Miss(inout Payload payload)
{
  payload.value = 0;
}

[shader("closesthit")]
void Hit(inout Payload payload, BuiltInTriangleIntersectionAttributes attributes)
{
  payload.value = InstanceID() + 1;
}

[shader("closesthit")]
void OtherHit(inout Payload payload, BuiltInTriangleIntersectionAttributes attributes)
{
  payload.value = InstanceID() + 1;
}

// Circles in the middle of boxes, for meshes of boxes. Box 0 is small and in front of box 1.
bool in_circle(uint box, float2 place)
{
  return box ? length(place - float2(0.25, 0)) < 0.6 : length(place - float2(-0.5, 0)) < 0.4;
}

// The box whose circle each ray hits, plus one.
[shader("compute")]
[numthreads(1, 1, 1)]
void InlineBoxesCS(uint3 id : SV_DispatchThreadID)
{
  RaytracingAccelerationStructure scene = ResourceDescriptorHeap[constants.scene];
  RWStructuredBuffer<uint> target = ResourceDescriptorHeap[constants.target];
  RayQuery<RAY_FLAG_NONE> query;
  query.TraceRayInline(scene, RAY_FLAG_NONE, 255, ray_at(id.xy));
  while (query.Proceed()) {
    if (query.CandidateType() == CANDIDATE_PROCEDURAL_PRIMITIVE) {
      uint box = query.CandidatePrimitiveIndex();
      float distance = box ? 8 : 5;
      // Boxes come in any order, and nobody else looks which hit is nearer.
      if (in_circle(box, query.WorldRayOrigin().xy) && distance < query.CommittedRayT()) {
        query.CommitProceduralPrimitiveHit(distance);
      }
    }
  }
  bool hit = query.CommittedStatus() == COMMITTED_PROCEDURAL_PRIMITIVE_HIT;
  target[id.x + id.y * side] = hit ? query.CommittedPrimitiveIndex() + 1 : 0;
}

struct Nothing {
  float unused;
};

[shader("intersection")]
void FindCircle()
{
  uint box = PrimitiveIndex();
  if (in_circle(box, WorldRayOrigin().xy)) {
    Nothing nothing;
    nothing.unused = 0;
    ReportHit(box ? 8 : 5, 0, nothing);
  }
}

[shader("closesthit")]
void BoxHit(inout Payload payload, Nothing nothing)
{
  payload.value = PrimitiveIndex() + 1;
}
