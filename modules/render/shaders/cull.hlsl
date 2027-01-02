#include "view.hlsli"

struct Constants {
  uint count;
  uint arguments;
  uint counts;
  uint view;
  // Of this view, and a buffer with where each bucket of draws begins after that.
  uint first_argument;
  uint buckets;
  uint meshlets;
  // Where this view keeps its jobs, or takes them from, and how many fit.
  uint jobs;
  uint first_job;
  uint job_limit;
  uint dispatches;
  // How many draws each bucket has, for all buckets of one view after another.
  uint draws;
  uint bucket_count;
};

ConstantBuffer<Constants> constants : register(b0);

// For each view.
struct Counts {
  uint instances;
  uint triangles;
  uint jobs;
  uint unused;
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

void draw(uint id, uint bucket, uint first_index, uint index_count)
{
  RWStructuredBuffer<Counts> counts = ResourceDescriptorHeap[constants.counts];
  RWStructuredBuffer<DrawArguments> arguments = ResourceDescriptorHeap[constants.arguments];
  RWStructuredBuffer<uint> draws = ResourceDescriptorHeap[constants.draws];
  StructuredBuffer<uint> buckets = ResourceDescriptorHeap[constants.buckets];
  uint place;
  InterlockedAdd(draws[constants.view * constants.bucket_count + bucket], 1, place);
  InterlockedAdd(counts[constants.view].triangles, index_count / 3);
  DrawArguments arguments_now;
  arguments_now.index_count = index_count;
  arguments_now.instance_count = 1;
  arguments_now.first_index = first_index;
  arguments_now.vertex_offset = 0;
  // The instance that this draw reads from the numbers is the one it belongs to.
  arguments_now.first_instance = id;
  arguments[constants.first_argument + buckets[bucket] + place] = arguments_now;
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
  if (view.resting && instance.moves) {
    return;
  }
  Mesh mesh = meshes[instance.mesh];
  float3 center = mul(instance.transform, float4(instance.center, 1));
  float scale = largest_scale(instance.transform);
  float radius = instance.radius * scale + materials[instance.material].reach;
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

  float distance = max(length(center - frame.camera) - radius, max(view.coarse, 1e-3));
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
  draw(id, materials[instance.material].bucket, mesh.first_index[level], mesh.index_count[level]);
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
  float reach = materials[instance.material].reach;
  uint bit = 1u << (index & 31);
  if (job.mask[index >> 5] & bit) {
    Meshlet meshlet = meshlets[job.first + index];
    float3 center = mul(instance.transform, float4(meshlet.center, 1));
    float radius = meshlet.radius * largest_scale(instance.transform) * 1.001 + reach;
    bool gone = outside(center, radius) || (!(flags & (cutout | two_sided)) && !reach && faces_away(meshlet, instance));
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
    draw(job.instance, materials[instance.material].bucket, first_index, last.first_index + last.index_count - first_index);
    for (uint j = starts[i]; j <= ends[i]; ++j) {
      mask[j >> 5] &= ~(1u << (j & 31));
    }
  }
  // The second look takes up what the last picture hid.
  if (view.mode == 1) {
    jobs[constants.first_job + group].mask = mask;
  }
}
