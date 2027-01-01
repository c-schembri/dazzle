#ifdef TRACED
#include "rays.hlsli"
#endif
#include "pose.hlsli"

struct Constants {
  // 0 for the camera, then the cascades of the sun, then the maps of the lights.
  uint view;
};

ConstantBuffer<Constants> constants : register(b0);

struct Corner {
  // Exact, because the depth and the surface pass must agree.
  precise float4 position : SV_Position;
  float3 world : WORLD;
  float3 normal : NORMAL;
  float4 tangent : TANGENT;
  float2 uv : UV;
  nointerpolation uint material : MATERIAL;
  // Without jitter, now and in the last frame.
  float3 now : NOW;
  float3 last : LAST;
};

struct Pixel {
  float4 light : SV_Target0;
  float2 motion : SV_Target1;
};

Corner SurfaceVS(uint id : SV_VertexID, uint number : INSTANCE)
{
  StructuredBuffer<Instance> instances = ResourceDescriptorHeap[frame.instances];
  StructuredBuffer<Mesh> meshes = ResourceDescriptorHeap[frame.meshes];
  Instance instance = instances[number];
  float3 last_position;
  Vertex vertex = posed_vertex(instance, meshes[instance.mesh], id, last_position);
  float3x3 turn = (float3x3)instance.transform;
  precise float3 world = mul(instance.transform, float4(vertex.position, 1));
  precise float4 position;
  if (constants.view > cascade_count) {
    StructuredBuffer<float4x4> views = ResourceDescriptorHeap[frame.light_views];
    position = mul(views[constants.view - 1 - cascade_count], float4(world, 1));
  } else if (constants.view) {
    position = mul(frame.cascades[constants.view - 1], float4(world, 1));
  } else {
    position = mul(frame.view_projection, float4(world, 1));
  }
  // Keeps normals upright under uneven scales.
  float3x3 upright = float3x3(cross(turn[1], turn[2]), cross(turn[2], turn[0]), cross(turn[0], turn[1]));
  Corner output;
  output.now = position.xyw;
  output.last = mul(frame.last_view_projection, float4(mul(instance.last_transform, float4(last_position, 1)), 1)).xyw;
  if (!constants.view) {
    position.xy += frame.jitter * position.w;
  }
  output.position = position;
  output.world = world;
  output.normal = mul(upright, vertex.normal);
  output.tangent = float4(mul(turn, vertex.tangent.xyz), vertex.tangent.w);
  output.uv = vertex.uv;
  output.material = instance.material;
  return output;
}

// A place on a texture. Once moved, it no longer changes evenly from pixel to pixel, so it brings along how it did.
struct Place {
  float2 uv;
  float2 right;
  float2 down;
  bool moved;
};

float4 sample_map(uint map, Place place)
{
  if (map == no_index) {
    return 1;
  }
  Texture2D<float4> image = ResourceDescriptorHeap[NonUniformResourceIndex(map)];
  if (place.moved) {
    return image.SampleGrad(anisotropic_repeat, place.uv, place.right, place.down);
  }
  return image.SampleBias(anisotropic_repeat, place.uv, frame.mip_bias);
}

Place place_at(float2 uv)
{
  Place place = {uv, 0.0.xx, 0.0.xx, false};
  return place;
}

// Only depth, with the holes of cutouts.
void CutoutPS(Corner input)
{
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  Material material = materials[input.material];
  if (material.flags & cutout) {
    clip(material.color.a * sample_map(material.color_map, place_at(input.uv)).a - material.cutoff);
  }
}

// Carvings of a material, seen from a direction or lit from one. Both directions are along the tangent, the third axis
// and the normal.
struct Relief {
  uint map;
  float level;
  // How far down the map goes, as a part of the texture along each side.
  float2 scale;
  // Where the look ends, from 0 at the surface to 1 at the bottom.
  float depth;
};

float relief_depth(Relief relief, float2 uv)
{
  Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(relief.map)];
  return 1 - map.SampleLevel(linear_repeat, uv, relief.level).r;
}

Relief relief_of(Material material, float2 uv)
{
  Relief relief = {material.height_map, 0, 0.0.xx, 0};
  if (relief.map == no_index) {
    return relief;
  }
  Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(relief.map)];
  float2 size;
  float levels;
  map.GetDimensions(0, size.x, size.y, levels);
  relief.level = max(map.CalculateLevelOfDetail(linear_repeat, uv) + frame.mip_bias, 0);
  // Far away it is less deep than a pixel. Let it sink into the surface before that.
  float pixels = material.height * size.x * exp2(-relief.level);
  relief.scale = material.height * smoothstep(0.5, 2, pixels) * float2(1, size.x / size.y);
  return relief;
}

// Follow the view into the carvings until it meets them.
float2 look_into(inout Relief relief, float2 uv, float3 view)
{
  float2 across = float2(-view.x, view.y) / max(view.z, 0.15) * relief.scale;
  uint steps = uint(lerp(40, 10, saturate(view.z)));
  float last_gap = relief_depth(relief, uv);
  for (uint i = 1; i <= steps; ++i) {
    float depth = float(i) / steps;
    float gap = relief_depth(relief, uv + across * depth) - depth;
    if (gap <= 0) {
      // Somewhere since the last step it went under. Take both for the ends of a straight slope.
      relief.depth = depth - -gap / max(last_gap - gap, 1e-5) / steps;
      return uv + across * relief.depth;
    }
    last_gap = gap;
  }
  relief.depth = 1;
  return uv + across;
}

// The part of the light that other carvings let through to a place among them.
float relief_light(Relief relief, float2 uv, float3 light)
{
  if (relief.scale.x <= 0 || relief.depth <= 0 || light.z <= 0) {
    return 1;
  }
  float2 across = float2(light.x, -light.y) / max(light.z, 0.15) * relief.scale * relief.depth;
  const uint steps = 16;
  float blocked = 0;
  for (uint i = 1; i < steps; ++i) {
    float part = float(i) / steps;
    float above = relief.depth * (1 - part) - relief_depth(relief, uv + across * part);
    // The farther away an edge is, the softer its shadow.
    blocked = max(blocked, above / (0.02 + 0.15 * part * relief.depth));
  }
  return saturate(1 - blocked);
}

struct Shading {
  float3 normal;
  float3 view;
  float3 diffuse;
  float3 specular;
  float alpha;
  float n_v;
};

// Light that leaves towards the camera, for white light from one direction.
float3 reflect_light(Shading s, float3 light)
{
  float n_l = saturate(dot(s.normal, light));
  if (n_l <= 0) {
    return 0;
  }
  float3 half_way = normalize(light + s.view);
  float n_h = saturate(dot(s.normal, half_way));
  float l_h = saturate(dot(light, half_way));
  float a2 = s.alpha * s.alpha;
  float d = (n_h * a2 - n_h) * n_h + 1;
  float distribution = a2 / (pi * d * d);
  float shadowing = 0.5 / (n_l * sqrt(s.n_v * s.n_v * (1 - a2) + a2) + s.n_v * sqrt(n_l * n_l * (1 - a2) + a2));
  float3 fresnel = s.specular + (1 - s.specular) * pow(1 - l_h, 5);
  return (s.diffuse / pi * (1 - fresnel) + distribution * shadowing * fresnel) * n_l;
}

float sun_visibility(float3 world, float3 normal, float depth)
{
  if (!frame.shadows || depth >= frame.cascade_ends[cascade_count - 1]) {
    return 1;
  }
  uint cascade = 0;
  while (depth >= frame.cascade_ends[cascade]) {
    ++cascade;
  }
  // Moving off the surface keeps it from shadowing itself.
  float slope = 1 - saturate(dot(normal, frame.sun_direction));
  float3 place = world + normal * frame.cascade_texels[cascade] * (1 + 2 * slope);
  float3 clip = mul(frame.cascades[cascade], float4(place, 1)).xyz;
  float2 uv = clip.xy * float2(0.5, -0.5) + 0.5;
  Texture2DArray<float> map = ResourceDescriptorHeap[frame.shadow_map];
  float3 size;
  map.GetDimensions(size.x, size.y, size.z);
  float light = 0;
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      light += map.SampleCmpLevelZero(shadow_reversed, float3(uv + float2(x, y) / size.xy, cascade), clip.z);
    }
  }
  light /= 9;
  float end = frame.cascade_ends[cascade_count - 1];
  return lerp(light, 1, smoothstep(0.9 * end, end, depth));
}

float light_visibility(Light source, float3 world, float3 normal, float3 apart, float distance)
{
  Texture2DArray<float> map = ResourceDescriptorHeap[frame.light_shadow_map];
  StructuredBuffer<float4x4> views = ResourceDescriptorHeap[frame.light_views];
  float3 size;
  map.GetDimensions(size.x, size.y, size.z);
  uint layer = source.shadow;
  float wide = 1;
  if (source.point_light) {
    float3 away = -apart;
    float3 a = abs(away);
    uint axis = a.x >= a.y && a.x >= a.z ? 0 : a.y >= a.z ? 1 : 2;
    layer += axis * 2 + (away[axis] < 0);
  } else {
    wide = sqrt(1 - source.cos_outer * source.cos_outer) / max(source.cos_outer, 0.05);
  }
  // Moving off the surface by a texel or two keeps it from shadowing itself.
  float texel = 2 * wide * distance / size.x;
  float slope = 1 - saturate(dot(normal, apart / distance));
  float4 clip = mul(views[layer], float4(world + normal * texel * (1 + 2 * slope), 1));
  float3 place = clip.xyz / clip.w;
  float2 uv = place.xy * float2(0.5, -0.5) + 0.5;
  float light = 0;
  for (int y = -1; y <= 1; ++y) {
    for (int x = -1; x <= 1; ++x) {
      light += map.SampleCmpLevelZero(shadow_reversed, float3(uv + float2(x, y) / size.xy, layer), place.z);
    }
  }
  return light / 9;
}

// Follow a ray over the picture until it goes behind something, and look up how that appeared in the last picture.
// Alpha says how far to trust it.
float4 trace_picture(float3 start, float3 normal, float3 direction, float2 pixel)
{
  Texture2D<float> depths = ResourceDescriptorHeap[frame.scene_depth];
  float ahead = dot(frame.view[2].xyz, direction);
  float distance = dot(start - frame.camera, -frame.view[2].xyz);
  start += normal * (0.002 * distance + 0.005);
  // Stop before the plane of the camera.
  float reach = ahead > 1e-4 ? min(0.9 * distance / ahead, 200) : 200;
  float4 from = mul(frame.view_projection, float4(start, 1));
  float4 to = mul(frame.view_projection, float4(start + direction * reach, 1));
  float3 a = from.xyz / from.w;
  float3 b = to.xyz / to.w;
  // Places and depths after the division change evenly along the picture. Stay within it.
  float3 across = b - a;
  float2 safe = select(abs(across.xy) < 1e-6, 1e-6, across.xy);
  float2 edge = (sign(safe) - a.xy) / safe;
  float end = saturate(min(edge.x, edge.y));
  const uint steps = 40;
  float noise = frac(52.9829189 * frac(dot(pixel + 5.588238 * (frame.step % 8), float2(0.06711056, 0.00583715))));
  float last = 0;
  for (uint i = 0; i < steps; ++i) {
    // Small steps first, where errors show most.
    float part = (i + noise + 0.2) / steps;
    float t = part * part * end;
    float3 place = a + across * t;
    float2 uv = (place.xy + frame.jitter) * float2(0.5, -0.5) + 0.5;
    float surface = depths.SampleLevel(nearest_clamp, uv, 0);
    if (surface > place.z) {
      // Somewhere since the last step it went under. Find out where.
      float low = last;
      float high = t;
      for (uint j = 0; j < 6; ++j) {
        float middle = (low + high) / 2;
        place = a + across * middle;
        uv = (place.xy + frame.jitter) * float2(0.5, -0.5) + 0.5;
        surface = depths.SampleLevel(nearest_clamp, uv, 0);
        if (surface > place.z) {
          high = middle;
        } else {
          low = middle;
        }
      }
      place = a + across * high;
      uv = (place.xy + frame.jitter) * float2(0.5, -0.5) + 0.5;
      surface = depths.SampleLevel(nearest_clamp, uv, 0);
      float behind = frame.near_distance / place.z;
      float front = frame.near_distance / max(surface, 1e-7);
      if (surface <= place.z || behind - front > 0.02 * behind + 0.05) {
        // It passed behind something without touching it.
        last = t;
        continue;
      }
      float s = reach * (high / to.w) / lerp(1 / from.w, 1 / to.w, high);
      float4 before = mul(frame.last_view_projection, float4(start + direction * s, 1));
      float2 old = before.xy / before.w;
      float2 inside = smoothstep(1, 0.85, abs(old));
      if (before.w <= 0) {
        return 0;
      }
      Texture2D<float4> light = ResourceDescriptorHeap[frame.last_light];
      return float4(light.SampleLevel(linear_clamp, old * float2(0.5, -0.5) + 0.5, 0).rgb, inside.x * inside.y);
    }
    last = t;
  }
  return 0;
}

// Light that arrives from other surfaces and the sky, from a smaller picture. Alpha is zero where that shows something
// else than this surface.
float4 bounced_light(float2 uv, float3 position, float3 normal)
{
  Texture2D<float4> light = ResourceDescriptorHeap[frame.bounced];
  Texture2D<float4> guides = ResourceDescriptorHeap[frame.bounce_guide];
  float2 size;
  light.GetDimensions(size.x, size.y);
  float2 place = uv * size - 0.5;
  int2 corner = int2(floor(place));
  float2 part = place - corner;
  float distance = dot(position - frame.camera, -frame.view[2].xyz);
  float3 sum = 0;
  float weights = 0;
  for (uint i = 0; i < 4; ++i) {
    int2 step = int2(i & 1, i >> 1);
    int2 texel = clamp(corner + step, 0, int2(size) - 1);
    float4 guide = guides.Load(int3(texel, 0));
    float2 weight = lerp(1 - part, part, step) + 0.01;
    float alike = saturate(1 - abs(guide.w - distance) / (0.05 * distance)) * saturate(dot(guide.xyz, normal));
    sum += light.Load(int3(texel, 0)).rgb * weight.x * weight.y * alike;
    weights += weight.x * weight.y * alike;
  }
  return float4(sum / max(weights, 1e-5), saturate(weights * 20));
}

// Note how many texels across a texture this pixel could show.
void measure_detail(uint material, float2 uv)
{
  float right = length(ddx(uv));
  float down = length(ddy(uv));
  // Anisotropic filtering goes by the shorter side, up to a point.
  float step = max(min(right, down), max(right, down) / 16);
  if (step > 0) {
    RWStructuredBuffer<uint> detail = ResourceDescriptorHeap[frame.detail];
    InterlockedMax(detail[material], uint(min(exp2(-frame.mip_bias) / step, 1e6)));
  }
}

// Depth is known by now, and the measuring must not delay its test.
[earlydepthstencil]
Pixel SurfacePS(Corner input, bool front : SV_IsFrontFace)
{
  // One of 16 pixels in turn is enough.
  uint2 corner = uint2(input.position.xy) & 3;
  if (frame.detail != no_index && corner.y * 4 + corner.x == (frame.step & 15)) {
    measure_detail(input.material, input.uv);
  }
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  Material material = materials[input.material];
  float3 normal = normalize(input.normal) * (front ? 1 : -1);
  float3 view = normalize(frame.camera - input.world);
  Place place = place_at(input.uv);
  float sun_left = cloud_light(input.world);
  float3x3 axes = 0;
  if (material.normal_map != no_index || material.height_map != no_index) {
    float3 tangent = normalize(input.tangent.xyz - normal * dot(normal, input.tangent.xyz));
    axes = float3x3(tangent, cross(normal, tangent) * input.tangent.w, normal);
  }
  Relief relief = relief_of(material, input.uv);
  if (relief.scale.x > 0) {
    place.right = ddx(input.uv) * exp2(frame.mip_bias);
    place.down = ddy(input.uv) * exp2(frame.mip_bias);
    place.moved = true;
    place.uv = look_into(relief, input.uv, mul(axes, view));
    sun_left *= relief_light(relief, place.uv, mul(axes, frame.sun_direction));
  }
  float4 color = material.color * sample_map(material.color_map, place);
  float3 surface = sample_map(material.surface_map, place).rgb;
  float3 emission = material.emission * sample_map(material.emission_map, place).rgb;
  if (material.normal_map != no_index) {
    float2 slope = sample_map(material.normal_map, place).xy * 2 - 1;
    normal = normalize(mul(float3(slope, sqrt(saturate(1 - dot(slope, slope)))), axes));
  }

  float metalness = saturate(material.metalness * surface.b);
  float roughness = material.roughness * surface.g;
  float depth = -mul(frame.view, float4(input.world, 1)).z;
  uint2 tile = min(uint2(input.position.xy / frame.size * cluster_grid.xy), cluster_grid.xy - 1);
  uint first = ((cluster_slice(depth) * cluster_grid.y + tile.y) * cluster_grid.x + tile.x) * cluster_words;
  if (frame.decal_count) {
    StructuredBuffer<uint> clusters = ResourceDescriptorHeap[frame.clusters];
    StructuredBuffer<Decal> decals = ResourceDescriptorHeap[frame.decals];
    // Taken before any branch, where neighbouring pixels still agree.
    float3 right = ddx(input.world);
    float3 down = ddy(input.world);
    for (uint part = 0; part * 32 < frame.decal_count; ++part) {
      uint bits = clusters[first + light_words + part];
      while (bits) {
        Decal decal = decals[part * 32 + firstbitlow(bits)];
        bits &= bits - 1;
        float3 inside = mul(decal.inverse, float4(input.world, 1));
        float facing = smoothstep(0.1, 0.4, dot(normal, decal.from));
        if (any(abs(inside) > 1) || facing <= 0) {
          continue;
        }
        float4 paint = decal.color;
        if (decal.color_map != no_index) {
          float2 half_size = float2(0.5, -0.5) * exp2(frame.mip_bias);
          Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(decal.color_map)];
          paint *= map.SampleGrad(
            anisotropic_clamp,
            inside.xy * float2(0.5, -0.5) + 0.5,
            mul((float2x3)decal.inverse, right) * half_size,
            mul((float2x3)decal.inverse, down) * half_size);
        }
        float amount = paint.a * facing;
        color.rgb = lerp(color.rgb, paint.rgb, amount);
        roughness = lerp(roughness, decal.roughness, amount);
        metalness = lerp(metalness, decal.metalness, amount);
      }
    }
  }
  roughness = clamp(roughness, 0.045, 1);
  Shading s;
  s.normal = normal;
  s.view = view;
  s.diffuse = color.rgb * (1 - metalness);
  s.specular = lerp(0.04, color.rgb, metalness);
  s.alpha = roughness * roughness;
  s.n_v = max(abs(dot(normal, s.view)), 1e-4);

  float3 light = emission;
  light += reflect_light(s, frame.sun_direction) * frame.sun_color * sun_left * sun_visibility(input.world, normal, depth);

  if (frame.light_count) {
    StructuredBuffer<uint> clusters = ResourceDescriptorHeap[frame.clusters];
    StructuredBuffer<Light> lights = ResourceDescriptorHeap[frame.lights];
    for (uint word = 0; word * 32 < frame.light_count; ++word) {
      uint bits = clusters[first + word];
      while (bits) {
        Light source = lights[word * 32 + firstbitlow(bits)];
        bits &= bits - 1;
        float3 apart = source.position - input.world;
        float square = max(dot(apart, apart), 1e-4);
        float3 direction = apart / sqrt(square);
        float window = saturate(1 - pow(square / (source.range * source.range), 2));
        float cone = saturate(
          (dot(-direction, source.direction) - source.cos_outer) / (source.cos_inner - source.cos_outer));
        float strength = window * window * cone * cone / square;
        if (strength > 0 && source.shadow != no_index) {
          strength *= light_visibility(source, input.world, normal, apart, sqrt(square));
        }
        light += reflect_light(s, direction) * source.color * strength;
      }
    }
  }

  float open = surface.r;
  if (frame.occlusion != no_index) {
    Texture2D<float> occlusion = ResourceDescriptorHeap[frame.occlusion];
    open = min(open, occlusion.Load(int3(input.position.xy, 0)));
  }

  // The sky lights the rest. Rough surfaces see a wide part of it.
  float3 around = sky_light(normal) * open;
  if (frame.bounced != no_index) {
    float4 bounced = bounced_light(input.position.xy / frame.size, input.world, normal);
    around = lerp(around, bounced.rgb * surface.r, bounced.a);
  }
  float3 way = reflect(-s.view, normal);
  float3 mirrored = 0;
  if (frame.environment != no_index) {
    mirrored = environment_color(way, roughness) * open;
  } else {
    mirrored = lerp(sky_color(way) * open, around, roughness);
  }
  float smooth_enough = 1 - smoothstep(0.25, 0.5, roughness);
  float4 seen = 0;
  if (frame.mirrors && smooth_enough > 0) {
    seen = trace_picture(input.world, normal, way, input.position.xy);
  }
#ifdef TRACED
  // Rays find what the picture does not show.
  if (frame.ray_scene != no_index && smooth_enough > 0 && seen.a < 1) {
    uint seed = scramble(uint(input.position.x) + scramble(uint(input.position.y) + scramble(frame.step)));
    // Normal maps may point a ray into the surface itself.
    float3 flat = normalize(input.normal) * (front ? 1 : -1);
    float3 out_way = normalize(way + flat * max(0.02 - dot(way, flat), 0));
    float4 found = trace_scene(input.world + flat * (0.002 * depth + 0.005), out_way, true, seed);
    if (found.a == 0 && frame.environment != no_index) {
      found.rgb = environment_color(way, roughness);
    }
    seen = float4(lerp(found.rgb, seen.rgb, seen.a), 1);
  }
#endif
  mirrored = lerp(mirrored, seen.rgb, seen.a * smooth_enough);
  // The fit by Brian Karis for how much of that a surface reflects.
  float4 r = roughness * float4(-1, -0.0275, -0.572, 0.022) + float4(1, 0.0425, 1.04, -0.04);
  float a = min(r.x * r.x, exp2(-9.28 * s.n_v)) * r.x + r.y;
  float2 fit = float2(-1.04, 1.04) * a + r.zw;
  light += s.diffuse * around + (s.specular * fit.x + fit.y) * mirrored;
  light = through_fog(light, -s.view, length(frame.camera - input.world));
  Pixel output;
  output.light = float4(light, color.a);
  output.motion = (input.now.xy / input.now.z - input.last.xy / input.last.z) * float2(0.5, -0.5);
  return output;
}
