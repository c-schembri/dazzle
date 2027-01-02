#pragma once
// How light falls on surfaces: the sun, all lamps, their shadows, the sky, mirrors and clouds. For the pixel shaders of
// Dazzle, and for those of a program that draws something in a pass of its own.
#include <dazzle/render/scene.hlsli>
#ifdef TRACED
#include <dazzle/render/rays.hlsli>
#endif

// Numbers that the vertex function of a program hands to its pixel function, four at a time.
#ifndef SURFACE_CUSTOM
#define SURFACE_CUSTOM 0
#endif

namespace dazzle {

// A place on a surface that the camera sees.
struct SurfacePoint {
  float3 world;
  // Straight up from the surface on the side that shows, without any map. This and the next one have length 1.
  float3 normal;
  // Towards the camera, and how far away that is.
  float3 view;
  float distance;
  // The same distance along the middle of the view.
  float depth;
  // Along u, with the side of v in w.
  float4 tangent;
  float2 uv;
  // Within the drawn picture, whose size is frame.size.
  float2 pixel;
  bool front;
  // For material_constants().
  uint material;
  // The number of the instance in its InstanceSet or Scene::instances, and its values.
  uint instance;
  float4 values;
#if SURFACE_CUSTOM
  float4 custom[SURFACE_CUSTOM];
#endif
};

// What a surface is like at one place.
struct Surface {
  float3 color;
  // Below MaterialDesc::cutoff it is a hole in a cutout. Blended surfaces show so much of themselves.
  float opacity;
  float3 normal;
  float roughness;
  float metalness;
  // How much it mirrors where it is not metal, compared to common materials. Less for what is full of small gaps, as
  // leaves are.
  float specular;
  // The part of the light from the sky that gets here.
  float occlusion;
  // How much the corners and creases that RendererOptions::ambient_occlusion finds darken it. Less for grass, whose
  // blades let light in from all sides.
  float creases;
  float3 emission;
  // Colour of light that falls on the other side and comes through, as in leaves. Black for none.
  float3 translucency;
  // The part of the light of the sun that gets here, besides what the shadow maps and the clouds know.
  float sunlight;
  // As in MaterialDesc.
  float coat;
  float coat_roughness;
  float3 sheen;
  float sheen_roughness;
  float3 scatter;
  // Above zero for hair, which the two highlights of each strand make shine: a white one, and one in its own colour.
  float hair;
  // Along the strands, towards their roots.
  float3 strand;
};

struct Shading {
  float3 normal;
  float3 view;
  float3 specular;
  // What it mirrors at a flat angle.
  float edge;
  float alpha;
  float n_v;
  // A clear layer on top, which follows the surface without its normal map.
  float3 coat_normal;
  float coat;
  float coat_alpha;
  float coat_n_v;
  // Fibres that stand up from cloth, and what they leave for the surface below.
  float3 sheen;
  float sheen_alpha;
  float below_sheen;
};

// Light that a surface sends towards the camera.
struct Reflected {
  // What gets in and comes out again, before the colour of the surface.
  float3 diffuse;
  float3 gloss;
};

// How many tiny mirrors face the right way, and how many of them others hide.
float mirrors(float n_h, float n_l, float n_v, float alpha)
{
  float a2 = alpha * alpha;
  float d = (n_h * a2 - n_h) * n_h + 1;
  float distribution = a2 / (pi * d * d);
  return distribution * 0.5 / (n_l * sqrt(n_v * n_v * (1 - a2) + a2) + n_v * sqrt(n_l * n_l * (1 - a2) + a2));
}

float coat_strength(float coat, float facing)
{
  return coat * (0.04 + 0.96 * pow(1 - facing, 5));
}

// The same for fibres instead of mirrors, by Estevez and Kulla, and Neubelt and Pettineo.
float fibres(float n_h, float n_l, float n_v, float alpha)
{
  float sine = sqrt(saturate(1 - n_h * n_h));
  return (2 + 1 / alpha) * pow(sine, 1 / alpha) / (2 * pi) / (4 * (n_l + n_v - n_l * n_v));
}

// The part of even light that those send on. Fitted to the sum over all directions, for a roughness from 0.3 up.
float fibres_of_all(float n_v, float roughness)
{
  float3 powers = float3(1, roughness, roughness * roughness);
  float slope = dot(powers, float3(-5.1062, 7.9187, -3.5297));
  float start = dot(powers, float3(1.2283, -3.4118, 2.119));
  float rest = dot(powers, float3(-0.184, 0.4827, -0.6245));
  return saturate(exp(slope * pow(n_v, 0.7699) + start) + rest);
}

// For white light from one direction.
Reflected reflect_light(Shading s, float3 light)
{
  Reflected output = {0.0.xxx, 0.0.xxx};
  float3 half_way = normalize(light + s.view);
  float l_h = saturate(dot(light, half_way));
  float below = 1;
  if (s.coat > 0) {
    float n_l = saturate(dot(s.coat_normal, light));
    float strength = coat_strength(s.coat, l_h);
    below = 1 - strength;
    if (n_l > 0) {
      output.gloss = strength * mirrors(saturate(dot(s.coat_normal, half_way)), n_l, s.coat_n_v, s.coat_alpha) * n_l;
    }
  }
  float n_l = saturate(dot(s.normal, light));
  if (n_l <= 0) {
    return output;
  }
  float n_h = saturate(dot(s.normal, half_way));
  if (any(s.sheen > 0)) {
    output.gloss += s.sheen * (fibres(n_h, n_l, s.n_v, s.sheen_alpha) * n_l * below);
    below *= s.below_sheen;
  }
  float3 fresnel = s.specular + (s.edge - s.specular) * pow(1 - l_h, 5);
  output.diffuse = (1 - fresnel) * (n_l / pi * below);
  output.gloss += fresnel * (mirrors(n_h, n_l, s.n_v, s.alpha) * n_l * below);
  return output;
}

// How much of three by three smooth lookups around a place passes. Each lookup of the card already weighs four texels,
// so four well placed ones add up to the same.
float filtered_shadow(Texture2DArray<float> map, float2 uv, uint layer, float nearness)
{
  float3 size;
  map.GetDimensions(size.x, size.y, size.z);
  float2 place = uv * size.xy - 0.5;
  float2 part = frac(place);
  float2 first = floor(place) + 0.5;
  float2 low = (first - 1 + 1 / (2 - part)) / size.xy;
  float2 high = (first + 1 + part / (1 + part)) / size.xy;
  float2 low_weight = 2 - part;
  float2 high_weight = 1 + part;
  float4 weights = float4(low_weight, high_weight);
  float light = map.SampleCmpLevelZero(shadow_reversed, float3(low, layer), nearness) * weights.x * weights.y;
  light += map.SampleCmpLevelZero(shadow_reversed, float3(high.x, low.y, layer), nearness) * weights.z * weights.y;
  light += map.SampleCmpLevelZero(shadow_reversed, float3(low.x, high.y, layer), nearness) * weights.x * weights.w;
  light += map.SampleCmpLevelZero(shadow_reversed, float3(high, layer), nearness) * weights.z * weights.w;
  return light / 9;
}

// Whether the sun reaches a place in the air, from a single lookup. For many places along a ray, where noise and the
// next pictures smooth it out.
float sun_reaches(float3 world, float depth)
{
  if (!frame.shadows || depth >= frame.cascade_ends[cascade_count - 1]) {
    return 1;
  }
  uint cascade = 0;
  while (depth >= frame.cascade_ends[cascade]) {
    ++cascade;
  }
  float3 clip = mul(frame.cascades[cascade], float4(world, 1)).xyz;
  Texture2DArray<float> map = ResourceDescriptorHeap[frame.shadow_map];
  return map.SampleCmpLevelZero(shadow_reversed, float3(clip.xy * float2(0.5, -0.5) + 0.5, cascade), clip.z);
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
  float light = filtered_shadow(map, uv, cascade, clip.z);
  float end = frame.cascade_ends[cascade_count - 1];
  return lerp(light, 1, smoothstep(0.9 * end, end, depth));
}

// The part of the light of the sun that small things right beside a place leave, found by following the light a little
// way over the picture.
float sun_contact(float3 world, float3 normal, float3 view, float depth, float2 pixel)
{
  // Pixels that one metre covers here.
  float density = frame.projection.y * frame.size.y / (2 * depth);
  // Far away this is smaller than a pixel. Let it go before that.
  float strength = smoothstep(2, 6, frame.contact * density);
  if (frame.contact <= 0 || strength <= 0 || dot(normal, frame.sun_direction) <= 0) {
    return 1;
  }
  Texture2D<float> depths = ResourceDescriptorHeap[frame.scene_depth];
  // How much depth changes from one pixel to the next on this surface.
  float slack = 0.001 * depth + 1.5 / (density * max(dot(normal, view), 0.1));
  const uint steps = 12;
  float noise = pixel_noise(pixel);
  for (uint i = 0; i < steps; ++i) {
    float part = (i + noise) / steps;
    float3 place = world + normal * 0.002 + frame.sun_direction * (part * frame.contact);
    float4 clip = mul(frame.view_projection, float4(place, 1));
    float2 uv = (clip.xy / clip.w + frame.jitter) * float2(0.5, -0.5) + 0.5;
    if (clip.w <= frame.near_distance || any(uv < 0) || any(uv > 1)) {
      break;
    }
    float behind = clip.w - frame.near_distance / max(depths.SampleLevel(nearest_clamp, uv, 0), 1e-7);
    // Nobody knows how thick things are. Take them to be no thicker than this reaches.
    if (behind > slack && behind < slack + frame.contact) {
      return 1 - strength * (1 - part * part);
    }
  }
  return 1;
}

// The light of the sun that comes out again on the other side of something thin, such as an ear. The shadow map knows
// how thick it is there.
float3 sun_through(float3 scatter, float3 world, float3 normal, float depth)
{
  float facing = -dot(normal, frame.sun_direction);
  if (facing <= 0 || !frame.shadows || depth >= frame.cascade_ends[cascade_count - 1]) {
    return 0;
  }
  uint cascade = 0;
  while (depth >= frame.cascade_ends[cascade]) {
    ++cascade;
  }
  float texel = frame.cascade_texels[cascade];
  float3 clip = mul(frame.cascades[cascade], float4(world - normal * texel, 1)).xyz;
  Texture2DArray<float> map = ResourceDescriptorHeap[frame.shadow_map];
  float entry = map.SampleLevel(linear_clamp, float3(clip.xy * float2(0.5, -0.5) + 0.5, cascade), 0);
  float thick = max(entry - clip.z, 0) / length(frame.cascades[cascade][2].xyz) + texel;
  float3 reach = max(scatter, 1e-6);
  return (0.25 * exp(-thick / reach) + 0.75 * exp(-thick / (3 * reach))) * facing / pi;
}

// How strongly a lamp shines at a place without its shadow, and the way there. The square keeps places next to it from
// getting too bright.
float lamp_strength(Light source, float3 apart, float least_square, out float3 direction)
{
  float square = max(dot(apart, apart), 1e-4);
  direction = apart / sqrt(square);
  float window = saturate(1 - pow(square / (source.range * source.range), 2));
  float cone = saturate((dot(-direction, source.direction) - source.cos_outer) / (source.cos_inner - source.cos_outer));
  return window * window * cone * cone / max(square, least_square);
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
  return filtered_shadow(map, uv, layer, place.z);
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

// What a surface mirrors from one direction.
float3 mirrored_light(
  float3 world,
  float3 normal,
  float3 flat,
  float3 way,
  float roughness,
  float open,
  float3 around,
  float known,
  float2 pixel,
  float depth)
{
  float3 mirrored = 0;
  if (frame.environment != no_index) {
    mirrored = lerp(environment_color(way, roughness) * open, around, roughness * known);
  } else {
    mirrored = lerp(sky_color(way) * open, around, roughness);
  }
  float smooth_enough = 1 - smoothstep(0.25, 0.5, roughness);
  float4 seen = 0;
  if (frame.mirrors && smooth_enough > 0) {
    seen = trace_picture(world, normal, way, pixel);
  }
#ifdef TRACED
  // Rays find what the picture does not show.
  if (frame.ray_scene != no_index && smooth_enough > 0 && seen.a < 1) {
    uint seed = scramble(uint(pixel.x) + scramble(uint(pixel.y) + scramble(frame.step)));
    // Normal maps may point a ray into the surface itself.
    float3 out_way = normalize(way + flat * max(0.02 - dot(way, flat), 0));
    float4 found = trace_scene(world + flat * (0.002 * depth + 0.005), out_way, true, seed);
    if (found.a == 0 && frame.environment != no_index) {
      found.rgb = environment_color(way, roughness);
    }
    seen = float4(lerp(found.rgb, seen.rgb, seen.a), 1);
  }
#endif
  return lerp(mirrored, seen.rgb, seen.a * smooth_enough);
}

// The fit by Brian Karis for how much of its surroundings a surface mirrors: a part for its colour, and one for white.
float2 mirrored_part(float roughness, float n_v)
{
  float4 r = roughness * float4(-1, -0.0275, -0.572, 0.022) + float4(1, 0.0425, 1.04, -0.04);
  float a = min(r.x * r.x, exp2(-9.28 * n_v)) * r.x + r.y;
  return float2(-1.04, 1.04) * a + r.zw;
}

// The numbers of a material without its textures.
Surface plain_surface(SurfacePoint at)
{
  StructuredBuffer<Material> materials = ResourceDescriptorHeap[frame.materials];
  Material material = materials[at.material];
  Surface surface;
  surface.color = material.color.rgb;
  surface.opacity = material.color.a;
  surface.normal = at.normal;
  surface.roughness = material.roughness;
  surface.metalness = material.metalness;
  surface.specular = 1;
  surface.occlusion = 1;
  surface.creases = 1;
  surface.emission = material.emission;
  surface.sunlight = 1;
  surface.coat = material.coat;
  surface.coat_roughness = material.coat_roughness;
  surface.sheen = material.sheen;
  surface.sheen_roughness = material.sheen_roughness;
  surface.scatter = material.scatter;
  surface.translucency = material.translucency * material.color.rgb;
  surface.hair = material.flags & hair ? 1 : 0;
  // Roots are at the top of textures.
  surface.strand = cross(at.normal, at.tangent.xyz) * at.tangent.w;
  return surface;
}

// A bell with the given width, whose area is 1.
float bell(float width, float x)
{
  return exp(-0.5 * x * x / (width * width)) / (sqrt(2 * pi) * width);
}

float mirrored_by_hair(float cosine)
{
  return 0.0465 + 0.9535 * pow(1 - saturate(cosine), 5);
}

// The part of white light from one direction that hair sends to the camera: mirrored on the outside of strands, through
// them, and mirrored on their far side, where it took on their colour twice. After Stephen Marschner and Brian Karis.
float3 hair_light(float3 strand, float3 view, float3 light, float3 color, float roughness, float thickness)
{
  float l = dot(strand, light);
  float v = dot(strand, view);
  float cos_d = cos(0.5 * abs(asin(clamp(v, -1, 1)) - asin(clamp(l, -1, 1))));
  float3 light_across = light - l * strand;
  float3 view_across = view - v * strand;
  float cos_phi = dot(light_across, view_across) *
    rsqrt(dot(light_across, light_across) * dot(view_across, view_across) + 1e-4);
  float cos_half = sqrt(saturate(0.5 + 0.5 * cos_phi));
  // Scales on the strands tilt, so that the two highlights lie apart.
  const float tilt = 0.035;
  float width = max(roughness * roughness, 0.02);
  color = saturate(color);

  float shift = -2 * tilt;
  float moved = 2 * sin(shift) * (cos(shift) * cos_half * sqrt(saturate(1 - v * v)) + sin(shift) * v);
  float outside_part = bell(max(width * 1.414 * cos_half, 0.01), l + v - moved) * 0.25 * cos_half *
    mirrored_by_hair(sqrt(saturate(0.5 + 0.5 * dot(view, light))));
  float3 sum = outside_part;

  const float bend = 1 / 1.55;
  float off = cos_half * (1 + bend * (0.6 - 0.8 * cos_phi));
  float entering = 1 - mirrored_by_hair(cos_d * sqrt(saturate(1 - off * off)));
  float3 inside = pow(max(color, 1e-3), 0.5 * sqrt(saturate(1 - off * off * bend * bend)) / max(cos_d, 0.1));
  sum += bell(width * 0.5 + 0.01, l + v - tilt) * exp(-3.65 * cos_phi - 3.98) * entering * entering * inside *
    (1 - thickness);

  float far_side = mirrored_by_hair(cos_d * 0.5);
  float3 twice = pow(max(color, 1e-3), 0.8 / max(cos_d, 0.1));
  sum += bell(width * 2, l + v - 4 * tilt) * exp(17 * cos_phi - 16.78) * (1 - far_side) * (1 - far_side) * far_side *
    twice;

  // What went from strand to strand comes from all sides in the end.
  float3 facing = normalize(view - strand * v + 1e-4);
  float wrapped = saturate((dot(facing, light) + 1) / 4);
  float around = lerp(wrapped, 1 - abs(l), 0.33);
  return sum + color * sqrt(color) * around / pi;
}

// Solid surfaces behind something see-through, at a place as in SurfacePoint::pixel. Needs Scene::refraction, or a pass
// in Stage::after_surfaces.
float3 light_behind(float2 pixel)
{
  if (frame.solid_light == no_index) {
    return 0;
  }
  Texture2D<float4> light = ResourceDescriptorHeap[frame.solid_light];
  return light.SampleLevel(linear_clamp, pixel / frame.size, 0).rgb;
}

// How far away those are, along the middle of the view as in SurfacePoint::depth.
float depth_behind(float2 pixel)
{
  if (frame.solid_depth == no_index) {
    return 1e7;
  }
  Texture2D<float> depths = ResourceDescriptorHeap[frame.solid_depth];
  return frame.near_distance / max(depths.SampleLevel(nearest_clamp, pixel / frame.size, 0), 1e-7);
}

// Boxes of light probes, as in C++.
struct Probes {
  // From the world into a box from -1 to 1, and back.
  row_major float3x4 inverse;
  row_major float3x4 transform;
  uint3 counts;
  // Tiles in each row of both textures.
  uint columns;
  float3 half_size;
  float fade;
  // Light that arrives, for each way that a surface may face, and in alpha whether anything is known. Then distances.
  uint light;
  uint distances;
  float shift;
};

// Texels along each side of the tiles that a probe has. All directions are folded into a square, as the sides of an
// octahedron, with another texel around it for filtering.
static const uint probe_light_side = 8;
static const uint probe_distance_side = 16;

float3 tile_direction(uint2 texel, uint side)
{
  float2 place = (texel - 0.5) / (side - 2) * 2 - 1;
  // Beyond an edge it goes on beside the other half of the same edge.
  if (abs(place.x) > 1) {
    place = float2(sign(place.x) * (2 - abs(place.x)), -place.y);
  }
  if (abs(place.y) > 1) {
    place = float2(-place.x, sign(place.y) * (2 - abs(place.y)));
  }
  float3 way = float3(place.x, 1 - abs(place.x) - abs(place.y), place.y);
  if (way.y < 0) {
    way.xz = (1 - abs(way.zx)) * select(way.xz >= 0, 1, -1);
  }
  return normalize(way);
}

float2 tile_place(float3 direction, uint2 tile, uint side)
{
  float3 way = direction / (abs(direction.x) + abs(direction.y) + abs(direction.z));
  float2 place = way.y >= 0 ? way.xz : (1 - abs(way.zx)) * select(way.xz >= 0, 1, -1);
  return tile * side + 1 + (place * 0.5 + 0.5) * (side - 2);
}

// Light that probes saw arriving on a surface here, and in alpha how much they know about it. Flat is the normal
// without any map.
float4 probes_at(float3 world, float3 flat, float3 normal)
{
  float4 result = 0;
  if (frame.probes == no_index) {
    return result;
  }
  StructuredBuffer<Probes> all = ResourceDescriptorHeap[frame.probes];
  for (uint i = 0; i < frame.probe_count && result.a < 0.995; ++i) {
    Probes probes = all[i];
    float3 place = mul(probes.inverse, float4(world, 1));
    float3 inside = (1 - abs(place)) * probes.half_size;
    float covers = saturate(min(inside.x, min(inside.y, inside.z)) / max(probes.fade, 1e-3));
    if (covers <= 0) {
      continue;
    }
    Texture2D<float4> light = ResourceDescriptorHeap[NonUniformResourceIndex(probes.light)];
    Texture2D<float2> distances = ResourceDescriptorHeap[NonUniformResourceIndex(probes.distances)];
    float2 light_size;
    float2 distance_size;
    light.GetDimensions(light_size.x, light_size.y);
    distances.GetDimensions(distance_size.x, distance_size.y);
    float3 grid = clamp((place * 0.5 + 0.5) * probes.counts - 0.5, 0, probes.counts - 1);
    uint3 corner = uint3(grid);
    float3 part = grid - corner;
    float3 front = world + flat * probes.shift;
    float3 sum = 0;
    float weights = 0;
    float known = 0;
    for (uint j = 0; j < 8; ++j) {
      uint3 step = uint3(j & 1, j >> 1 & 1, j >> 2);
      uint3 cell = min(corner + step, probes.counts - 1);
      float3 both = lerp(1 - part, part, step);
      float share = both.x * both.y * both.z;
      if (share <= 0) {
        continue;
      }
      float3 position = mul(probes.transform, float4((cell + 0.5) / probes.counts * 2 - 1, 1));
      uint number = (cell.z * probes.counts.y + cell.y) * probes.counts.x + cell.x;
      uint2 tile = uint2(number % probes.columns, number / probes.columns);
      // A probe behind a wall knows nothing about this side. The farther this is behind what it saw there, the less it
      // counts.
      float3 way = front - position;
      float distance = max(length(way), 1e-4);
      float2 saw = distances.SampleLevel(
        linear_clamp, tile_place(way / distance, tile, probe_distance_side) / distance_size, 0);
      float4 arrives = light.SampleLevel(linear_clamp, tile_place(normal, tile, probe_light_side) / light_size, 0);
      float sees = 1;
      if (distance > saw.x && arrives.a > 0) {
        float spread = abs(saw.y - saw.x * saw.x) + 1e-4;
        sees = spread / (spread + (distance - saw.x) * (distance - saw.x));
        sees *= sees * sees;
      }
      // Where no probe sees anything, as behind furniture, one on this side of the surface is the best guess. Those
      // within something solid have a negative distance, and never count.
      float guess = 0;
      if (saw.x >= 0) {
        guess = smoothstep(0, 0.1, dot(normalize(position - world), flat));
        sees = max(sees, 1e-5 * guess);
      }
      // To another probe, one that has not looked yet is dark. Rooms get lighter with each round then, and never glow.
      float knows = frame.probe_look ? 1 : arrives.a;
      // Probes behind the surface count less, but never nothing.
      float facing = dot(normalize(position - world), normal) * 0.5 + 0.5;
      float weight = share * sees * knows * (facing * facing + 0.2);
      sum += arrives.rgb * weight;
      weights += weight;
      // One that sees this place is enough, however near the others are. Those may all be within a wall.
      known = max(known, max(sees, guess) * knows * saturate(share * 10000));
    }
    covers *= smoothstep(0.01, 0.1, known) * (1 - result.a);
    result += float4(sum / max(weights, 1e-7), 1) * covers;
  }
  // Ready for lerp().
  result.rgb /= max(result.a, 1e-5);
  return result;
}

// Some of the lights near a place, one bit for each. Probes look without clusters, at all lights.
uint lights_near(uint first, uint word)
{
  if (frame.clusters == no_index) {
    uint left = frame.light_count - word * 32;
    return left >= 32 ? ~0u : (1u << left) - 1;
  }
  StructuredBuffer<uint> clusters = ResourceDescriptorHeap[frame.clusters];
  return clusters[first + word];
}

// Lights and decals near a place, in the buffer of clusters.
uint cluster_of(SurfacePoint at)
{
  uint2 tile = min(uint2(at.pixel / frame.size * cluster_grid.xy), cluster_grid.xy - 1);
  return ((cluster_slice(at.depth) * cluster_grid.y + tile.y) * cluster_grid.x + tile.x) * cluster_words;
}

void paint_decals(inout Surface surface, SurfacePoint at)
{
  if (!frame.decal_count) {
    return;
  }
  uint first = cluster_of(at);
  StructuredBuffer<uint> clusters = ResourceDescriptorHeap[frame.clusters];
  StructuredBuffer<Decal> decals = ResourceDescriptorHeap[frame.decals];
  // Taken before any branch, where neighbouring pixels still agree.
  float3 right = ddx(at.world);
  float3 down = ddy(at.world);
  for (uint part = 0; part * 32 < frame.decal_count; ++part) {
    uint bits = clusters[first + light_words + part];
    while (bits) {
      Decal decal = decals[part * 32 + firstbitlow(bits)];
      bits &= bits - 1;
      float3 inside = mul(decal.inverse, float4(at.world, 1));
      float facing = smoothstep(0.1, 0.4, dot(surface.normal, decal.from));
      if (any(abs(inside) > 1) || facing <= 0) {
        continue;
      }
      float2 half_size = float2(0.5, -0.5) * exp2(frame.mip_bias);
      float2 uv = inside.xy * float2(0.5, -0.5) + 0.5;
      float2 uv_right = mul((float2x3)decal.inverse, right) * half_size;
      float2 uv_down = mul((float2x3)decal.inverse, down) * half_size;
      float4 paint = decal.color;
      if (decal.color_map != no_index) {
        Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(decal.color_map)];
        paint *= map.SampleGrad(anisotropic_clamp, uv, uv_right, uv_down);
      }
      float amount = paint.a * facing;
      surface.color = lerp(surface.color, paint.rgb, amount);
      surface.roughness = lerp(surface.roughness, decal.roughness, amount);
      surface.metalness = lerp(surface.metalness, decal.metalness, amount);
      if (any(decal.emission > 0)) {
        float3 glow = decal.emission * facing;
        if (decal.emission_map != no_index) {
          Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(decal.emission_map)];
          glow *= map.SampleGrad(anisotropic_clamp, uv, uv_right, uv_down).rgb;
        } else {
          glow *= paint.a;
        }
        surface.emission += glow;
      }
      if (decal.normal_map != no_index) {
        Texture2D<float4> map = ResourceDescriptorHeap[NonUniformResourceIndex(decal.normal_map)];
        float2 slope = map.SampleGrad(anisotropic_clamp, uv, uv_right, uv_down).xy * 2 - 1;
        // The sides of the picture, as they lie on the surface.
        float3 side = normalize(decal.inverse[0].xyz - at.normal * dot(at.normal, decal.inverse[0].xyz));
        float3 up = normalize(decal.inverse[1].xyz - at.normal * dot(at.normal, decal.inverse[1].xyz));
        float3 bent = side * slope.x + up * slope.y + at.normal * sqrt(saturate(1 - dot(slope, slope)));
        surface.normal = normalize(lerp(surface.normal, bent, amount));
      }
    }
  }
}

// Light that a surface sends to the camera. What got in and came out again is apart, because in skin it comes out
// somewhere else: multiply it by its colour and add it to the rest.
struct Lit {
  float3 light;
  float3 inside;
  float3 inner_color;
};

// Light from everywhere on a surface. Open is the part of the sky that other things leave.
Lit light_on(Surface surface, SurfacePoint at, float open)
{
  float3 normal = surface.normal;
  float3 flat = at.normal;
  float metalness = saturate(surface.metalness);
  float roughness = clamp(surface.roughness, 0.045, 1);
  Lit output;
  output.inner_color = surface.color * (1 - metalness);
  Shading s;
  s.normal = normal;
  s.view = at.view;
  s.specular = lerp(0.04 * surface.specular, surface.color, metalness);
  s.edge = lerp(surface.specular, 1, metalness);
  s.alpha = roughness * roughness;
  s.n_v = max(abs(dot(normal, s.view)), 1e-4);
  float coat_roughness = clamp(surface.coat_roughness, 0.045, 1);
  s.coat_normal = flat;
  s.coat = surface.coat;
  s.coat_alpha = coat_roughness * coat_roughness;
  s.coat_n_v = max(abs(dot(flat, s.view)), 1e-4);
  float sheen_roughness = clamp(surface.sheen_roughness, 0.3, 1);
  float sheen_part = any(surface.sheen > 0) ? fibres_of_all(s.n_v, sheen_roughness) : 0;
  s.sheen = surface.sheen;
  s.sheen_alpha = sheen_roughness * sheen_roughness;
  s.below_sheen = 1 - saturate(max(s.sheen.r, max(s.sheen.g, s.sheen.b)) * sheen_part);
  bool strands = surface.hair > 0;
  float3 strand = strands ? normalize(surface.strand) : 0;
  bool thin = strands || any(surface.translucency > 0);

  float3 light = surface.emission;
  float3 inside = 0;
  float sun_left = surface.sunlight * cloud_light(at.world);
  Reflected sun = reflect_light(s, frame.sun_direction);
  // Light from behind has to reach the other side of something thin.
  float sun_facing = dot(normal, frame.sun_direction);
  // Shadows belong to the real surface. Going by a bent normal would let it shadow itself in stripes.
  float3 sun_side = thin && dot(flat, frame.sun_direction) < 0 ? -flat : flat;
  float sun_shows = sun_left * sun_visibility(at.world, sun_side, at.depth);
  if (sun_shows > 0 && frame.contact > 0) {
    sun_shows *= sun_contact(at.world, sun_side, at.view, at.depth, at.pixel);
  }
  if (strands) {
    // Nothing is known about how much hair is behind this, so some light always gets through.
    light += hair_light(strand, at.view, frame.sun_direction, surface.color, roughness, 0.5) * frame.sun_color * sun_shows;
  } else {
    light += sun.gloss * frame.sun_color * sun_shows;
    inside += sun.diffuse * frame.sun_color * sun_shows;
  }
  if (thin && !strands) {
    light += surface.translucency * frame.sun_color * (saturate(-sun_facing) / pi * sun_shows);
  }
  if (any(surface.scatter > 0)) {
    inside += sun_through(surface.scatter, at.world, normal, at.depth) * frame.sun_color * sun_left;
  }

  if (frame.light_count) {
    uint first = cluster_of(at);
    StructuredBuffer<Light> lights = ResourceDescriptorHeap[frame.lights];
    for (uint word = 0; word * 32 < frame.light_count; ++word) {
      uint bits = lights_near(first, word);
      while (bits) {
        Light source = lights[word * 32 + firstbitlow(bits)];
        bits &= bits - 1;
        float3 apart = source.position - at.world;
        float3 direction;
        float strength = lamp_strength(source, apart, 1e-4, direction);
        float facing = dot(normal, direction);
        if (strength > 0 && source.shadow != no_place) {
          float3 side = thin && dot(flat, direction) < 0 ? -flat : flat;
          strength *= light_visibility(source, at.world, side, apart, length(apart));
        }
        if (strands) {
          light += hair_light(strand, at.view, direction, surface.color, roughness, 0.5) * source.color * strength;
          continue;
        }
        Reflected reflected = reflect_light(s, direction);
        light += reflected.gloss * source.color * strength;
        inside += reflected.diffuse * source.color * strength;
        if (thin) {
          light += surface.translucency * source.color * (saturate(-facing) / pi * strength);
        }
      }
    }
  }

  // The sky lights the rest. Rough surfaces see a wide part of it.
  float3 around = sky_light(normal);
  // What mirrors show is the sky, so they have to get darker in rooms too.
  float sky_open = open;
  float4 probed = probes_at(at.world, flat, normal);
  if (probed.a > 0) {
    float3 grey = float3(0.2126, 0.7152, 0.0722);
    sky_open *= lerp(1, saturate(dot(probed.rgb, grey) / max(dot(around, grey), 1e-5)), probed.a);
    around = lerp(around, probed.rgb, probed.a);
  }
  around *= open;
  if (thin && !strands) {
    float4 behind = probes_at(at.world, -flat, -normal);
    light += surface.translucency * lerp(sky_light(-normal), behind.rgb, behind.a) * open;
  }
  if (frame.bounced != no_index) {
    float4 bounced = bounced_light(at.pixel / frame.size, at.world, normal);
    around = lerp(around, bounced.rgb * surface.occlusion, bounced.a);
  }
  if (strands) {
    // A strand sees the sky on all sides, and little of it straight ahead.
    output.light = light + around * surface.color * 0.9 + around * 0.02;
    output.inside = 0;
    return output;
  }
  float coat_part = s.coat > 0 ? coat_strength(s.coat, s.coat_n_v) : 0;
  float below = (1 - coat_part) * s.below_sheen;
  float3 mirrored = mirrored_light(
    at.world, normal, flat, reflect(-s.view, normal), roughness, sky_open, around, probed.a, at.pixel, at.depth);
  float2 part = mirrored_part(roughness, s.n_v);
  light += (s.specular * part.x + s.edge * part.y) * mirrored * below;
  light += s.sheen * around * (sheen_part * (1 - coat_part));
  inside += around * below;
  if (s.coat > 0) {
    float3 coat_mirrored = mirrored_light(
      at.world, flat, flat, reflect(-s.view, flat), coat_roughness, sky_open, around, probed.a, at.pixel, at.depth);
    float2 share = mirrored_part(coat_roughness, s.coat_n_v);
    light += s.coat * (0.04 * share.x + share.y) * coat_mirrored;
  }
  output.light = light;
  output.inside = inside;
  return output;
}

} // namespace dazzle
