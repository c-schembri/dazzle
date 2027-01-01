#include "scene.hlsli"

struct Constants {
  uint count;
  uint arguments;
  uint counts;
  uint view;
  // Of this view, and of the two-sided instances within it.
  uint first_argument;
  uint first_two_sided;
  uint meshlets;
  // Where this view keeps its jobs, or takes them from, and how many fit.
  uint jobs;
  uint first_job;
  uint job_limit;
  uint dispatches;
};

ConstantBuffer<Constants> constants : register(b0);

struct CullView {
  float4 planes[6];
  // Pixels that one metre covers at a distance of one metre, over the error in pixels that is fine.
  float level_scale;
  // 0 looks only at the planes. 1 leaves out what was hidden in the last picture, and notes it. 2 looks at what was
  // noted again, now that this picture has some depth.
  uint mode;
  uint pyramid;
  uint hidden;
  // The camera that the pyramid belongs to.
  float4x4 pyramid_view;
  // Where this view looks from, or with w = 0 the way towards its light.
  float4 eye;
  float2 pyramid_projection;
  float2 pyramid_size;
  float pyramid_near;
};

ConstantBuffer<CullView> view : register(b2);

// For each view.
struct Counts {
  uint draws[2];
  uint instances;
  uint triangles;
  uint jobs;
  uint3 unused;
};

// A few triangles that follow each other in the indices.
struct Meshlet {
  float3 center;
  float radius;
  // A cone around all normals, with the cosine of its half angle, or -1 if they face everywhere.
  float3 axis;
  float spread;
  uint first_index;
  uint index_count;
};

// Up to 64 meshlets of an instance to look at.
struct Job {
  uint instance;
  uint first;
  uint2 mask;
};

struct DrawArguments {
  uint index_count;
  uint instance_count;
  uint first_index;
  int vertex_offset;
  uint first_instance;
};

// Whether a ball lies behind everything in the pyramid.
bool behind(float3 center, float radius)
{
  float3 c = mul(view.pyramid_view, float4(center, 1)).xyz;
  c.z = -c.z;
  if (c.z - radius <= view.pyramid_near) {
    return false;
  }
  // The exact bounds of a ball in perspective, by Michael Mara and Morgan McGuire.
  float2 cz = c.xy * c.z;
  float square = c.z * c.z - radius * radius;
  float2 root = radius * sqrt(c.xy * c.xy + square);
  float2 low = (cz - root) / square * view.pyramid_projection;
  float2 high = (cz + root) / square * view.pyramid_projection;
  float2 from = float2(low.x, -high.y) * 0.5 + 0.5;
  float2 to = float2(high.x, -low.y) * 0.5 + 0.5;
  // Antialiasing shifts each picture by up to half a pixel.
  float2 margin = 1 / view.pyramid_size;
  from = saturate(from - margin);
  to = saturate(to + margin);
  float2 size = (to - from) * view.pyramid_size;
  float level = ceil(log2(max(max(size.x, size.y), 1)));
  Texture2D<float> pyramid = ResourceDescriptorHeap[view.pyramid];
  float farthest = pyramid.SampleLevel(nearest_clamp, from, level);
  farthest = min(farthest, pyramid.SampleLevel(nearest_clamp, float2(to.x, from.y), level));
  farthest = min(farthest, pyramid.SampleLevel(nearest_clamp, float2(from.x, to.y), level));
  farthest = min(farthest, pyramid.SampleLevel(nearest_clamp, to, level));
  return view.pyramid_near / (c.z - radius) < farthest;
}

float largest_scale(Instance instance)
{
  float3x3 columns = transpose((float3x3)instance.transform);
  return sqrt(max(dot(columns[0], columns[0]), max(dot(columns[1], columns[1]), dot(columns[2], columns[2]))));
}

bool outside(float3 center, float radius)
{
  for (uint i = 0; i < 6; ++i) {
    if (dot(view.planes[i], float4(center, 1)) < -radius) {
      return true;
    }
  }
  return false;
}

void draw(uint id, uint flags, uint first_index, uint index_count)
{
  RWStructuredBuffer<Counts> counts = ResourceDescriptorHeap[constants.counts];
  RWStructuredBuffer<DrawArguments> arguments = ResourceDescriptorHeap[constants.arguments];
  uint bucket = flags & (cutout | two_sided) ? 1 : 0;
  uint place;
  InterlockedAdd(counts[constants.view].draws[bucket], 1, place);
  InterlockedAdd(counts[constants.view].triangles, index_count / 3);
  DrawArguments arguments_now;
  arguments_now.index_count = index_count;
  arguments_now.instance_count = 1;
  arguments_now.first_index = first_index;
  arguments_now.vertex_offset = 0;
  // The instance that this draw reads from the numbers is the one it belongs to.
  arguments_now.first_instance = id;
  arguments[constants.first_argument + (bucket ? constants.first_two_sided : 0) + place] = arguments_now;
}

// Leave the meshlets of an instance to MeshletsCS. False if there is no room.
bool divide(uint id, uint first, uint count)
{
  RWStructuredBuffer<Counts> counts = ResourceDescriptorHeap[constants.counts];
  uint needed = (count + 63) / 64;
  // The first look keeps the number from growing until it overflows.
  if (needed > constants.job_limit || counts[constants.view].jobs > constants.job_limit) {
    return false;
  }
  uint place;
  InterlockedAdd(counts[constants.view].jobs, needed, place);
  if (place + needed > constants.job_limit) {
    return false;
  }
  RWStructuredBuffer<Job> jobs = ResourceDescriptorHeap[constants.jobs];
  for (uint i = 0; i < needed; ++i) {
    uint left = count - i * 64;
    Job job;
    job.instance = id;
    job.first = first + i * 64;
    job.mask.x = left >= 32 ? ~0u : (1u << left) - 1;
    job.mask.y = left >= 64 ? ~0u : left > 32 ? (1u << (left - 32)) - 1 : 0;
    jobs[constants.first_job + place + i] = job;
  }
  // Once one instance finds no room no later one does, so that there are no gaps before this.
  RWStructuredBuffer<uint3> dispatches = ResourceDescriptorHeap[constants.dispatches];
  InterlockedMax(dispatches[constants.view].x, place + needed);
  return true;
}

[numthreads(64, 1, 1)]
void CullCS(uint id : SV_DispatchThreadID)
{
  if (id >= constants.count) {
    return;
  }
  StructuredBuffer<Instance> instances = ResourceDescriptorHeap[frame.instances];
  StructuredBuffer<Mesh> meshes = ResourceDescriptorHeap[frame.meshes];
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  Instance instance = instances[id];
  Mesh mesh = meshes[instance.mesh];
  float3 center = mul(instance.transform, float4(instance.center, 1));
  float scale = largest_scale(instance);
  float radius = instance.radius * scale;
  if (view.mode == 2) {
    StructuredBuffer<uint> noted = ResourceDescriptorHeap[view.hidden];
    if (!noted[id]) {
      return;
    }
  }
  if (view.mode == 1) {
    RWStructuredBuffer<uint> hidden = ResourceDescriptorHeap[view.hidden];
    hidden[id] = 0;
  }
  if (outside(center, radius)) {
    return;
  }

  if (view.mode == 1 && view.pyramid != no_index) {
    if (behind(mul(instance.last_transform, float4(instance.center, 1)), radius)) {
      RWStructuredBuffer<uint> hidden = ResourceDescriptorHeap[view.hidden];
      hidden[id] = 1;
      return;
    }
  }
  if (view.mode == 2 && behind(center, radius)) {
    return;
  }

  float distance = max(length(center - frame.camera) - radius, 1e-3);
  uint level = 0;
  while (level + 1 < min(mesh.level_count, 8) && mesh.error[level + 1] * scale * view.level_scale <= distance) {
    ++level;
  }

  RWStructuredBuffer<Counts> counts = ResourceDescriptorHeap[constants.counts];
  InterlockedAdd(counts[constants.view].instances, 1);
  // Joints and morph targets may carry a meshlet anywhere.
  bool still = instance.joints == no_index && instance.morph_weights == no_index;
  if (still && mesh.meshlet_count[level] && divide(id, mesh.first_meshlet[level], mesh.meshlet_count[level])) {
    return;
  }
  draw(id, materials[instance.material].flags, mesh.first_index[level], mesh.index_count[level]);
}

// Whether all triangles of a meshlet show their backs to where this view looks from.
bool faces_away(Meshlet meshlet, Instance instance)
{
  // Undoing the transform keeps the sides of triangles, however uneven its scale is. A mirror would swap them.
  float3x3 turn = (float3x3)instance.transform;
  float3x3 upright = float3x3(cross(turn[1], turn[2]), cross(turn[2], turn[0]), cross(turn[0], turn[1]));
  float size = dot(turn[0], upright[0]);
  if (meshlet.spread < 0 || size <= 0) {
    return false;
  }
  float3 moved = float3(instance.transform[0].w, instance.transform[1].w, instance.transform[2].w);
  float3 way = view.eye.w > 0 ? meshlet.center - mul(view.eye.xyz - moved, upright) / size
                              : mul(-view.eye.xyz, upright) / size;
  float distance = length(way);
  float cosine = dot(way, meshlet.axis) / max(distance, 1e-9);
  float sine = sqrt(saturate(1 - cosine * cosine));
  float worst = cosine * meshlet.spread - sine * sqrt(1 - meshlet.spread * meshlet.spread);
  return worst > (view.eye.w > 0 ? meshlet.radius / max(distance, 1e-9) : 0) + 1e-3;
}

groupshared uint seen[2];
groupshared uint late[2];

static const uint shortest_gap = 12;
// No more fit into 64 with such gaps between them.
static const uint run_limit = 63 / (shortest_gap + 1) + 1;

// Draws what may be seen of up to 64 meshlets, with one draw for each run of neighbours.
[numthreads(64, 1, 1)]
void MeshletsCS(uint index : SV_GroupIndex, uint group : SV_GroupID)
{
  RWStructuredBuffer<Job> jobs = ResourceDescriptorHeap[constants.jobs];
  StructuredBuffer<Meshlet> meshlets = ResourceDescriptorHeap[constants.meshlets];
  StructuredBuffer<Instance> instances = ResourceDescriptorHeap[frame.instances];
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  if (index < 2) {
    seen[index] = 0;
    late[index] = 0;
  }
  GroupMemoryBarrierWithGroupSync();
  Job job = jobs[constants.first_job + group];
  Instance instance = instances[job.instance];
  uint flags = materials[instance.material].flags;
  uint bit = 1u << (index & 31);
  if (job.mask[index >> 5] & bit) {
    Meshlet meshlet = meshlets[job.first + index];
    float3 center = mul(instance.transform, float4(meshlet.center, 1));
    float radius = meshlet.radius * largest_scale(instance) * 1.001;
    bool gone = outside(center, radius) || (!(flags & (cutout | two_sided)) && faces_away(meshlet, instance));
    if (!gone && view.mode == 1 && view.pyramid != no_index) {
      if (behind(mul(instance.last_transform, float4(meshlet.center, 1)), radius)) {
        InterlockedOr(late[index >> 5], bit);
        gone = true;
      }
    }
    if (!gone && !(view.mode == 2 && behind(center, radius))) {
      InterlockedOr(seen[index >> 5], bit);
    }
  }
  GroupMemoryBarrierWithGroupSync();
  if (index) {
    return;
  }

  // Another draw costs as much as the triangles of several meshlets, so short gaps are drawn too.
  uint2 left = uint2(seen[0], seen[1]);
  uint2 mask = uint2(late[0], late[1]);
  uint starts[run_limit];
  uint ends[run_limit];
  uint runs = 0;
  for (uint i = 0; i < 64; ++i) {
    if (!(left[i >> 5] >> (i & 31) & 1)) {
      continue;
    }
    if (!runs || i - ends[runs - 1] > shortest_gap) {
      starts[runs] = i;
      ++runs;
    }
    ends[runs - 1] = i;
  }
  for (uint i = 0; i < runs; ++i) {
    Meshlet last = meshlets[job.first + ends[i]];
    uint first_index = meshlets[job.first + starts[i]].first_index;
    draw(job.instance, flags, first_index, last.first_index + last.index_count - first_index);
    for (uint j = starts[i]; j <= ends[i]; ++j) {
      mask[j >> 5] &= ~(1u << (j & 31));
    }
  }
  // The second look takes up what the last picture hid.
  if (view.mode == 1) {
    jobs[constants.first_job + group].mask = mask;
  }
}
