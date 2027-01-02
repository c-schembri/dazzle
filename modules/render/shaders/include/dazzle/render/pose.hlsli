#pragma once
// Moving vertices with joints and morph targets.
#include <dazzle/render/scene.hlsli>

namespace dazzle {

struct JointTransform {
  row_major float3x4 transform;
};

// Where the joints of a skeleton carry a vertex.
float3x4 blend_joints(uint joints, SkinVertex skin)
{
  StructuredBuffer<JointTransform> all = ResourceDescriptorHeap[frame.joints];
  float3x4 sum = 0;
  for (uint i = 0; i < 4; ++i) {
    uint joint = skin.joints[i / 2] >> (i % 2 * 16) & 0xffff;
    sum += all[joints + joint].transform * skin.weights[i];
  }
  return sum;
}

// Vertex number id of a mesh as an instance holds it now. Also gives its position in the last picture, before the
// transform of the instance.
Vertex posed_vertex(Instance instance, Mesh mesh, uint id, out float3 last_position)
{
  Vertex vertex = {0.0.xxx, float3(0, 1, 0), float4(1, 0, 0, 1), 0.0.xx};
  last_position = 0;
  if (mesh.first_vertex == no_place) {
    return vertex;
  }
  StructuredBuffer<Vertex> vertices = ResourceDescriptorHeap[frame.vertices];
  vertex = vertices[mesh.first_vertex + id];
  if (instance.morph_weights != no_place) {
    StructuredBuffer<MorphVertex> morphs = ResourceDescriptorHeap[frame.morphs];
    StructuredBuffer<float> weights = ResourceDescriptorHeap[frame.morph_weights];
    for (uint i = 0; i < instance.morph_count; ++i) {
      float weight = weights[instance.morph_weights + i];
      if (weight != 0) {
        MorphVertex morph = morphs[mesh.first_morph + i * mesh.vertex_count + id];
        vertex.position += morph.position * weight;
        vertex.normal += morph.normal * weight;
      }
    }
  }
  last_position = vertex.position;
  if (instance.joints != no_place) {
    StructuredBuffer<SkinVertex> skins = ResourceDescriptorHeap[frame.skins];
    SkinVertex skin = skins[mesh.first_skin + id];
    last_position = mul(blend_joints(instance.last_joints, skin), float4(vertex.position, 1));
    float3x4 pose = blend_joints(instance.joints, skin);
    vertex.position = mul(pose, float4(vertex.position, 1));
    vertex.normal = mul((float3x3)pose, vertex.normal);
    vertex.tangent.xyz = mul((float3x3)pose, vertex.tangent.xyz);
  }
  return vertex;
}

} // namespace dazzle
