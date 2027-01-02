// Finds what each view shows of instance sets, and sorts it into one draw for each level of each mesh.
#include "view.hlsli"

struct Constants {
  uint view;
  uint first_group;
  uint group_count;
  uint set_count;
  uint models;
  uint draws;
  uint draw_count;
  // Room for what one view shows.
  uint limit;
  uint found;
  uint sorted;
  // How many things each draw of each view has, and later where its next one goes.
  uint places;
  uint counts;
  uint arguments;
  uint dispatches;
  uint totals;
  // Where things of this view begin in both lists.
  uint first;
};

ConstantBuffer<Constants> constants : register(b0);

struct Model {
  // Around all parts, before the transform.
  float3 center;
  float radius;
  uint first_part;
  uint part_count;
};

struct Draw {
  uint first_index;
  uint index_count;
};

// The first two members of Counts in cull.hlsl.
struct Totals {
  uint instances;
  uint triangles;
  uint jobs;
  uint lost;
};

groupshared uint noted[2];

// The part of a change at some distance that is done.
float done(float distance, float edge, float fade)
{
  return saturate((distance - edge) / max(edge * fade, 1e-4));
}

void show(Which which, uint draw)
{
  RWStructuredBuffer<uint> counts = ResourceDescriptorHeap[constants.counts];
  uint place;
  InterlockedAdd(counts[constants.view], 1, place);
  if (place >= constants.limit) {
    return;
  }
  RWStructuredBuffer<Which> found = ResourceDescriptorHeap[constants.found];
  RWStructuredBuffer<uint> places = ResourceDescriptorHeap[constants.places];
  found[constants.first + place] = which;
  InterlockedAdd(places[constants.view * constants.draw_count + draw], 1);
}

// Look at one thing. True if the last picture hid it.
bool look_at(uint set_index, InstanceSet set, uint index)
{
  StructuredBuffer<SetInstance> instances = ResourceDescriptorHeap[set.instances];
  SetInstance instance = instances[index];
  StructuredBuffer<Model> models = ResourceDescriptorHeap[constants.models];
  uint model_count;
  uint stride;
  models.GetDimensions(model_count, stride);
  if (instance.model >= model_count) {
    return false;
  }
  Model model = models[instance.model];
  if (!model.part_count) {
    return false;
  }
  float scale = largest_scale(instance.transform);
  float3 center = mul(instance.transform, float4(model.center, 1));
  float radius = model.radius * scale;
  StructuredBuffer<Part> parts = ResourceDescriptorHeap[frame.parts];
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  float last = 0;
  for (uint i = 0; i < model.part_count; ++i) {
    Part part = parts[model.first_part + i];
    radius = max(radius, model.radius * scale + materials[part.material].reach);
    last = part.shadows ? max(last, part.far) : last;
  }
  if (outside(center, radius)) {
    return false;
  }
  float3 position = float3(instance.transform[0].w, instance.transform[1].w, instance.transform[2].w);
  float distance = length(position - frame.camera) / max(scale, 1e-6);
  // Never so coarse that nothing is left.
  distance = max(distance, min(view.coarse / max(scale, 1e-6), last * 0.999));
  bool checked = false;
  for (uint i = 0; i < model.part_count; ++i) {
    Part part = parts[model.first_part + i];
    float appeared = part.near > 0 ? done(distance, part.near, part.fade) : 1;
    float gone = done(distance, part.far, part.fade);
    Which which = {index, set_index, model.first_part + i, 1};
    uint draw = part.draw;
    if (!view.mode) {
      // Shadows are too coarse for holes, so they change at once.
      if (!part.shadows || appeared < 0.5 || gone >= 0.5) {
        continue;
      }
    } else if (appeared <= 0 || gone >= 1) {
      continue;
    } else if (appeared < 1 || gone > 0) {
      which.fade = appeared < 1 ? appeared : -gone;
      draw = part.fading_draw;
    }
    // Few things get here, and this is the dearest question.
    if (view.mode && !checked && view.pyramid != no_index && behind(center, radius)) {
      return view.mode == 1;
    }
    checked = true;
    show(which, draw);
  }
  return false;
}

[numthreads(64, 1, 1)]
void FindCS(uint index : SV_GroupIndex, uint group_id : SV_GroupID)
{
  uint group = constants.first_group + group_id;
  StructuredBuffer<InstanceSet> sets = ResourceDescriptorHeap[frame.sets];
  uint low = 0;
  uint high = constants.set_count;
  while (high - low > 1) {
    uint middle = (low + high) / 2;
    if (sets[middle].first_group <= group) {
      low = middle;
    } else {
      high = middle;
    }
  }
  InstanceSet set = sets[low];
  uint count = set.limit;
  if (set.counts != no_index) {
    StructuredBuffer<uint> counts = ResourceDescriptorHeap[set.counts];
    count = min(count, counts[set.count_place]);
  }
  if (index < 2) {
    noted[index] = 0;
  }
  GroupMemoryBarrierWithGroupSync();
  uint number = (group - set.first_group) * 64 + index;
  uint bit = 1u << (index & 31);
  bool wanted = number < count;
  if (wanted && view.mode == 2) {
    RWStructuredBuffer<uint2> hidden = ResourceDescriptorHeap[view.hidden];
    wanted = (hidden[group][index >> 5] & bit) != 0;
  }
  if (wanted && look_at(low, set, number)) {
    InterlockedOr(noted[index >> 5], bit);
  }
  GroupMemoryBarrierWithGroupSync();
  if (view.mode == 1 && !index) {
    RWStructuredBuffer<uint2> hidden = ResourceDescriptorHeap[view.hidden];
    hidden[group] = uint2(noted[0], noted[1]);
  }
}

groupshared uint block[64];

// One group for each view: give each draw a place in the sorted list, 64 of them at a time.
[numthreads(64, 1, 1)]
void ArrangeCS(uint index : SV_GroupIndex, uint group : SV_GroupID)
{
  uint this_view = constants.view + group;
  RWStructuredBuffer<uint> counts = ResourceDescriptorHeap[constants.counts];
  RWStructuredBuffer<uint> places = ResourceDescriptorHeap[constants.places];
  RWStructuredBuffer<DrawArguments> arguments = ResourceDescriptorHeap[constants.arguments];
  RWStructuredBuffer<uint3> dispatches = ResourceDescriptorHeap[constants.dispatches];
  RWStructuredBuffer<Totals> totals = ResourceDescriptorHeap[constants.totals];
  StructuredBuffer<Draw> draws = ResourceDescriptorHeap[constants.draws];
  uint first = this_view * constants.draw_count;
  uint next = constants.first + group * constants.limit;
  uint triangles = 0;
  for (uint start = 0; start < constants.draw_count; start += 64) {
    uint i = start + index;
    uint count = i < constants.draw_count ? places[first + i] : 0;
    block[index] = count;
    GroupMemoryBarrierWithGroupSync();
    uint before = 0;
    uint all = 0;
    for (uint j = 0; j < 64; ++j) {
      before += j < index ? block[j] : 0;
      all += block[j];
    }
    if (i < constants.draw_count) {
      DrawArguments draw = {draws[i].index_count, count, draws[i].first_index, 0, next + before};
      arguments[first + i] = draw;
      places[first + i] = next + before;
      triangles += count * (draw.index_count / 3);
    }
    next += all;
    GroupMemoryBarrierWithGroupSync();
  }
  InterlockedAdd(totals[this_view].triangles, triangles);
  if (!index) {
    uint found = counts[this_view];
    dispatches[this_view] = uint3((min(found, constants.limit) + 63) / 64, 1, 1);
    totals[this_view].instances += min(found, constants.limit);
    totals[this_view].lost = found - min(found, constants.limit);
  }
}

[numthreads(64, 1, 1)]
void SortCS(uint id : SV_DispatchThreadID)
{
  RWStructuredBuffer<uint> counts = ResourceDescriptorHeap[constants.counts];
  if (id >= min(counts[constants.view], constants.limit)) {
    return;
  }
  RWStructuredBuffer<Which> found = ResourceDescriptorHeap[constants.found];
  RWStructuredBuffer<Which> sorted = ResourceDescriptorHeap[constants.sorted];
  RWStructuredBuffer<uint> places = ResourceDescriptorHeap[constants.places];
  StructuredBuffer<Part> parts = ResourceDescriptorHeap[frame.parts];
  Which which = found[constants.first + id];
  Part part = parts[which.part];
  uint draw = which.fade == 1 ? part.draw : part.fading_draw;
  uint place;
  InterlockedAdd(places[constants.view * constants.draw_count + draw], 1, place);
  sorted[place] = which;
}
