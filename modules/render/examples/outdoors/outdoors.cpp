// A lake between hills, with everything that a large outdoor scene needs: land without a stored mesh, 500,000 plants in
// the wind, grass that a compute shader places, water that bends light, a skinned character with hair, and a portrait
// of it in a second view. Nearby stands a hut with a lamp. Options:
//   --offscreen         Draw without a window.
//   --size W H          Of the picture, 2560 by 1440 if nothing else is said.
//   --frames N          Stop after N frames.
//   --seconds N         Stop after N seconds.
//   --plants N          How many plants rest in the scene.
//   --camera NAME       orbit goes around the character, walk follows the shore, hut looks around in there, still does
//                       nothing of that.
//   --speed S           How fast the camera moves. 1 is a walk.
//   --calm              No wind.
//   --evening           A low sun.
//   --turn              Let the sun move.
//   --rays              Follow light with rays.
//   --haze              Thicker haze, with shafts of light.
//   --contact           Shadows right where things touch.
//   --probes N          Light probes in the hut, N of which look around in each picture.
//   --mood              Other colours.
//   --scale S           Draw this part of the width and height and let antialiasing fill in the rest.
//   --pictures PREFIX   Save the last frames as PREFIX-0.png and so on.
//   --count N           How many of those, 1 if nothing else is said.
//   --freeze N          Let time stand still after N frames, which shows what a moving picture should have looked like.
//   --validation        Check every Direct3D call.
#include <dazzle/gpu/image.hpp>
#include <dazzle/gpu/swapchain.hpp>
#include <dazzle/render.hpp>
#include <dazzle/window.hpp>
#include <dazzle/workers.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string_view>
#include <thread>

using namespace dazzle;

namespace {

using Clock = std::chrono::steady_clock;

constexpr f32 pi = 3.14159265f;

struct Options {
  bool offscreen = false;
  u32 width = 2560;
  u32 height = 1440;
  u64 frames = 0;
  f64 seconds = 0;
  u32 plants = 500'000;
  std::string camera = "orbit";
  f32 speed = 1;
  bool calm = false;
  bool evening = false;
  bool turn = false;
  bool rays = false;
  bool haze = false;
  bool contact = false;
  bool probes = false;
  u32 probe_rate = 0;
  bool mood = false;
  f32 scale = 1;
  std::string pictures;
  u32 count = 1;
  u64 freeze = ~0ull;
  bool validation = false;
};

/// The same as in outdoors.hlsl.
struct World {
  Vec3 camera;
  f32 time = 0;
  Vec2 wind;
  f32 pixel = 0;
  f32 unused = 0;
};

f32 smooth(f32 from, f32 to, f32 x)
{
  auto part = std::clamp((x - from) / (to - from), 0.0f, 1.0f);
  return part * part * (3 - 2 * part);
}

/// The same as in outdoors.hlsl, to know where plants stand.
f32 land_height(f32 x, f32 z)
{
  auto away = std::sqrt(x * x + z * z);
  auto height = 5 + 6 * std::sin(x * 0.011f + 1) * std::cos(z * 0.013f) + 3 * std::sin(x * 0.031f + z * 0.017f);
  height += 1.2f * std::sin(z * 0.067f - x * 0.041f + 2) + 0.35f * std::sin(x * 0.19f + 3) * std::sin(z * 0.17f);
  height -= 14 * std::exp(-away * away / 7200);
  return height + 90 * smooth(300, 1500, away) * (0.5f + 0.5f * std::sin(x * 0.004f) * std::cos(z * 0.0037f));
}

struct Shape {
  std::vector<Vertex> vertices;
  std::vector<u32> indices;
  std::vector<SkinVertex> skin;

  void quad(u32 a, u32 b, u32 c, u32 d)
  {
    for (auto index : {a, b, c, a, c, d}) {
      indices.push_back(index);
    }
  }
};

/// A rectangle with a texture, whose light is that of a surface facing the given way.
void add_card(Shape &out, Vec3 center, Vec3 right, Vec3 up, Vec3 normal)
{
  auto first = static_cast<u32>(out.vertices.size());
  for (auto corner : {Vec2{-1, -1}, Vec2{1, -1}, Vec2{1, 1}, Vec2{-1, 1}}) {
    auto side = normalize(right);
    out.vertices.push_back({
      .position = center + right * corner.x + up * corner.y,
      .normal = normal,
      .tangent = {side.x, side.y, side.z, 1},
      .uv = {corner.x * 0.5f + 0.5f, 0.5f - corner.y * 0.5f},
    });
  }
  out.quad(first, first + 1, first + 2, first + 3);
}

/// From -1 to 1 on every axis.
Shape block()
{
  Shape out;
  Vec3 axes[] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
  for (u32 face = 0; face < 6; ++face) {
    auto normal = axes[face / 2] * (face % 2 ? -1.0f : 1.0f);
    auto right = axes[(face / 2 + 1) % 3];
    add_card(out, normal, right, cross(normal, right), normal);
  }
  return out;
}

/// Cards of leaves in a crown, for a tree that is 1 high.
Shape crown(u32 cards, f32 size)
{
  Shape out;
  std::mt19937 random(7);
  std::uniform_real_distribution<f32> any(-1, 1);
  while (out.vertices.size() < std::size_t{cards} * 4) {
    Vec3 place{any(random), any(random), any(random)};
    auto away = length(place);
    if (away > 1 || away < 0.35f) {
      continue;
    }
    auto normal = normalize(place + Vec3{0, 0.35f, 0});
    auto right = normalize(cross(normalize(Vec3{any(random), any(random), any(random)}), normal)) * size;
    auto up = normalize(cross(normal, right)) * size;
    add_card(out, {place.x * 0.25f, 0.64f + place.y * 0.3f, place.z * 0.25f}, right, up, normal);
  }
  return out;
}

Shape trunk(u32 sides)
{
  Shape out;
  for (u32 ring = 0; ring < 3; ++ring) {
    for (u32 i = 0; i <= sides; ++i) {
      auto angle = static_cast<f32>(i) / static_cast<f32>(sides) * 2 * pi;
      auto high = static_cast<f32>(ring) * 0.36f;
      auto wide = 0.024f * (1 - high * 0.9f);
      Vec3 normal{std::sin(angle), 0, std::cos(angle)};
      out.vertices.push_back({
        .position = {normal.x * wide, high - 0.02f, normal.z * wide},
        .normal = normal,
        .tangent = {normal.z, 0, -normal.x, 1},
        .uv = {static_cast<f32>(i) / static_cast<f32>(sides), 1 - high},
      });
    }
  }
  for (u32 ring = 0; ring < 2; ++ring) {
    for (u32 i = 0; i < sides; ++i) {
      auto corner = ring * (sides + 1) + i;
      out.quad(corner, corner + 1, corner + sides + 2, corner + sides + 1);
    }
  }
  return out;
}

/// Upright cards through one middle, 1 high.
Shape bush(u32 cards)
{
  Shape out;
  for (u32 i = 0; i < cards; ++i) {
    auto angle = static_cast<f32>(i) * pi / static_cast<f32>(cards);
    Vec3 right{std::cos(angle) * 0.5f, 0, std::sin(angle) * 0.5f};
    add_card(out, {0, 0.47f, 0}, right, {0, 0.5f, 0}, normalize(Vec3{right.z, 1.2f, -right.x}));
  }
  return out;
}

/// The joints of the character, each after the one it hangs on.
enum Joint : u16 {
  hips,
  chest,
  head,
  left_arm,
  left_hand,
  right_arm,
  right_hand,
  left_leg,
  right_leg,
  joint_count
};

struct Bone {
  u32 parent = 0;
  Vec3 pivot;
};

constexpr std::array<Bone, joint_count> bones{{
  {hips, {0, 0.95f, 0}},
  {hips, {0, 1.05f, 0}},
  {chest, {0, 1.5f, 0}},
  {chest, {0.2f, 1.42f, 0}},
  {left_arm, {0.3f, 1.15f, 0}},
  {chest, {-0.2f, 1.42f, 0}},
  {right_arm, {-0.3f, 1.15f, 0}},
  {hips, {0.1f, 0.92f, 0}},
  {hips, {-0.1f, 0.92f, 0}},
}};

/// A rounded tube that follows one joint, and its parent at the near end.
void add_limb(Shape &out, u16 joint, Vec3 from, Vec3 to, f32 wide, f32 narrow, Vec2 flat = {1, 1})
{
  constexpr u32 sides = 32;
  constexpr u32 rings = 24;
  auto first = static_cast<u32>(out.vertices.size());
  auto way = to - from;
  auto tall = length(way);
  auto up = way * (1 / tall);
  auto side = normalize(cross(std::abs(up.y) > 0.5f ? Vec3{0, 0, 1} : Vec3{0, 1, 0}, up));
  auto other = cross(side, up);
  for (u32 ring = 0; ring <= rings; ++ring) {
    auto along = static_cast<f32>(ring) / rings;
    auto slope = along * pi;
    auto part = 0.5f - 0.5f * std::cos(slope);
    auto thick = wide + (narrow - wide) * part;
    // Two half balls with a tube between them.
    auto height = part * tall - std::cos(slope) * thick;
    auto radius = thick * std::pow(std::sin(slope), 0.6f);
    for (u32 i = 0; i <= sides; ++i) {
      auto angle = static_cast<f32>(i) / sides * 2 * pi;
      auto round = side * (std::sin(angle) * flat.x) + other * (std::cos(angle) * flat.y);
      auto normal = side * (std::sin(angle) / flat.x) + other * (std::cos(angle) / flat.y);
      normal = normalize(normal * std::sin(slope) + up * (-std::cos(slope) * std::abs(std::cos(slope))));
      auto tangent = normalize(side * std::cos(angle) - other * std::sin(angle));
      out.vertices.push_back({
        .position = from + up * height + round * radius,
        .normal = normal,
        .tangent = {tangent.x, tangent.y, tangent.z, 1},
        .uv = {static_cast<f32>(i) / sides, along},
      });
      auto own = std::clamp(0.5f + height / (tall * 0.3f), 0.0f, 1.0f);
      out.skin.push_back({{joint, static_cast<u16>(bones[joint].parent), 0, 0}, {own, 1 - own, 0, 0}});
    }
  }
  for (u32 ring = 0; ring < rings; ++ring) {
    for (u32 i = 0; i < sides; ++i) {
      auto corner = first + ring * (sides + 1) + i;
      out.quad(corner, corner + 1, corner + sides + 2, corner + sides + 1);
    }
  }
}

constexpr Vec3 head_center{0, 1.63f, 0.01f};
constexpr Vec3 head_size{0.082f, 0.118f, 0.1f};

Shape skin_shape()
{
  Shape out;
  add_limb(out, head, {0, 1.6f, 0.01f}, {0, 1.66f, 0.01f}, 0.078f, 0.09f, {0.95f, 1.1f});
  add_limb(out, head, {0, 1.56f, 0.045f}, {0, 1.62f, 0.05f}, 0.042f, 0.055f);
  add_limb(out, head, {0, 1.608f, 0.112f}, {0, 1.655f, 0.1f}, 0.012f, 0.007f);
  add_limb(out, head, {0, 1.45f, 0}, {0, 1.56f, 0.005f}, 0.052f, 0.05f);
  for (auto mirror : {1.0f, -1.0f}) {
    u16 hand = mirror > 0 ? left_hand : right_hand;
    add_limb(out, hand, {0.3f * mirror, 1.15f, 0}, {0.34f * mirror, 0.9f, 0.06f}, 0.04f, 0.028f);
    add_limb(out, hand, {0.345f * mirror, 0.88f, 0.065f}, {0.35f * mirror, 0.8f, 0.09f}, 0.034f, 0.026f, {0.6f, 1});
  }
  return out;
}

Shape clothes_shape()
{
  Shape out;
  add_limb(out, chest, {0, 1.02f, 0}, {0, 1.36f, 0}, 0.13f, 0.155f, {1.1f, 0.72f});
  add_limb(out, hips, {0, 0.9f, 0}, {0, 1.02f, 0}, 0.15f, 0.13f, {1.1f, 0.8f});
  for (auto mirror : {1.0f, -1.0f}) {
    add_limb(
      out,
      mirror > 0 ? left_arm : right_arm,
      {0.18f * mirror, 1.41f, 0},
      {0.3f * mirror, 1.14f, 0},
      0.065f,
      0.048f);
    add_limb(
      out,
      mirror > 0 ? left_leg : right_leg,
      {0.1f * mirror, 0.9f, 0},
      {0.13f * mirror, 0.1f, 0},
      0.095f,
      0.055f);
    add_limb(
      out,
      mirror > 0 ? left_leg : right_leg,
      {0.13f * mirror, 0.05f, 0},
      {0.14f * mirror, 0.045f, 0.16f},
      0.05f,
      0.04f);
  }
  return out;
}

Shape eye_shape()
{
  Shape out;
  for (auto mirror : {1.0f, -1.0f}) {
    add_limb(out, head, {0.031f * mirror, 1.645f, 0.07f}, {0.031f * mirror, 1.645f, 0.096f}, 0.014f, 0.014f);
  }
  return out;
}

/// Strips that grow out of the head, fall, and lie on it where they touch.
Shape hair_shape()
{
  Shape out;
  std::mt19937 random(3);
  std::uniform_real_distribution<f32> any(-1, 1);
  constexpr u32 parts = 12;
  for (u32 card = 0; card < 620;) {
    auto away = normalize(Vec3{any(random), any(random), any(random)});
    // Not on the face.
    bool grows = away.y > -0.25f && (away.z < 0.2f || away.y > 0.5f);
    if (!grows) {
      continue;
    }
    ++card;
    auto at = [&](Vec3 d, f32 out_by) {
      return head_center + Vec3{d.x * head_size.x, d.y * head_size.y, d.z * head_size.z} * out_by;
    };
    auto lift = 1.1f + 0.05f * any(random);
    auto place = at(away, lift);
    // Combed back from a parting.
    auto way = normalize(away * 0.4f + Vec3{away.x * 1.5f, 0.1f, -0.9f});
    auto piece = (0.34f + 0.08f * any(random)) / parts;
    auto wide = 0.011f + 0.004f * any(random);
    auto first = static_cast<u32>(out.vertices.size());
    for (u32 i = 0; i <= parts; ++i) {
      auto along = static_cast<f32>(i) / parts;
      auto from_head = place - head_center;
      auto normal = normalize(Vec3{from_head.x, from_head.y * 0.3f, from_head.z});
      normal = normalize(normal - way * dot(normal, way));
      // Roots are at the top of the texture, and the third axis points there.
      auto right = cross(normal, way);
      for (auto side : {-1.0f, 1.0f}) {
        out.vertices.push_back({
          .position = place + right * (side * wide * (1 - 0.5f * along)),
          .normal = normalize(normal + right * (side * 0.5f)),
          .tangent = {right.x, right.y, right.z, 1},
          .uv = {(side * 0.5f + 0.5f + static_cast<f32>(card % 4)) / 4, along},
        });
        out.skin.push_back({{head, chest, 0, 0}, {1 - 0.5f * along * along, 0.5f * along * along, 0, 0}});
      }
      way = normalize(way + Vec3{0.05f * any(random), -0.45f, 0.05f * any(random)});
      place = place + way * piece;
      auto inside = place - head_center;
      auto depth = length({inside.x / head_size.x, inside.y / head_size.y, inside.z / head_size.z});
      if (inside.y > -head_size.y && depth < lift) {
        place = head_center + inside * (lift / depth);
      }
    }
    for (u32 i = 0; i < parts; ++i) {
      auto corner = first + i * 2;
      out.quad(corner, corner + 2, corner + 3, corner + 1);
    }
  }
  return out;
}

constexpr u32 texture_size = 256;

u32 color_of(f32 shade, f32 alpha)
{
  auto byte = [](f32 value) {
    return static_cast<u32>(std::clamp(value, 0.0f, 1.0f) * 255 + 0.5f);
  };
  return byte(shade) * 0x010101u | byte(alpha) << 24;
}

/// Pointed leaves all over, or growing from the bottom like a fern.
std::vector<u32> leaf_texture(bool fern)
{
  std::vector<u32> out(texture_size * texture_size, color_of(0.7f, 0));
  std::mt19937 random(fern ? 5 : 11);
  std::uniform_real_distribution<f32> any(0, 1);
  for (u32 leaf = 0; leaf < (fern ? 46u : 34u); ++leaf) {
    auto angle = fern ? (any(random) - 0.5f) * 2.4f - pi / 2 : any(random) * 2 * pi;
    auto away = std::sqrt(any(random)) * 0.36f;
    Vec2 middle{0.5f + away * std::cos(angle * 3.1f), 0.5f + away * std::sin(angle * 3.1f)};
    auto tall = fern ? 0.42f + 0.1f * any(random) : 0.13f;
    auto wide = fern ? 0.02f : 0.05f;
    if (fern) {
      middle = {0.5f + std::cos(angle) * tall * 0.95f, 0.99f + std::sin(angle) * tall * 0.95f};
    }
    auto shade = 0.55f + 0.45f * any(random);
    for (u32 y = 0; y < texture_size; ++y) {
      for (u32 x = 0; x < texture_size; ++x) {
        Vec2 apart{
          (static_cast<f32>(x) + 0.5f) / texture_size - middle.x,
          (static_cast<f32>(y) + 0.5f) / texture_size - middle.y};
        auto along = (apart.x * std::cos(angle) + apart.y * std::sin(angle)) / tall;
        auto across = (apart.y * std::cos(angle) - apart.x * std::sin(angle)) / wide;
        auto edge = 1 - along * along;
        if (std::abs(along) < 1 && std::abs(across) < edge) {
          auto vein = std::abs(across) < 0.1f ? 0.85f : 1.0f;
          out[y * texture_size + x] = color_of(shade * vein, 1);
        }
      }
    }
  }
  return out;
}

/// Four cards of strands side by side, which get thinner towards the tips.
std::vector<u32> hair_texture()
{
  std::vector<u32> out(texture_size * texture_size);
  std::mt19937 random(9);
  std::uniform_real_distribution<f32> any(0, 1);
  for (u32 x = 0; x < texture_size; ++x) {
    auto across = static_cast<f32>(x % (texture_size / 4)) / (texture_size / 4) * 2 - 1;
    auto shade = 0.6f + 0.4f * any(random);
    auto full = (0.55f + 0.65f * any(random)) * (1 - across * across * across * across);
    auto end = 0.55f + 0.45f * any(random);
    for (u32 y = 0; y < texture_size; ++y) {
      auto along = static_cast<f32>(y) / texture_size;
      auto alpha = full * (1 - smooth(end - 0.25f, end, along));
      out[y * texture_size + x] = color_of(shade * (0.55f + 0.45f * smooth(0, 0.3f, along)), alpha);
    }
  }
  return out;
}

/// First b, then a.
Transform chain(const Transform &a, const Transform &b)
{
  Transform out{};
  for (u32 row = 0; row < 3; ++row) {
    for (u32 column = 0; column < 4; ++column) {
      auto sum = column == 3 ? a[row * 4 + 3] : 0.0f;
      for (u32 i = 0; i < 3; ++i) {
        sum += a[row * 4 + i] * b[i * 4 + column];
      }
      out[row * 4 + column] = sum;
    }
  }
  return out;
}

/// How each joint moves the character away from the shape it was made in.
std::array<Transform, joint_count> pose(f32 time)
{
  std::array<Quat, joint_count> turns{};
  turns[chest] = rotation({0, 1, 0}, 0.08f * std::sin(time * 0.7f)) *
    rotation({1, 0, 0}, 0.03f * std::sin(time * 1.3f));
  turns[head] = rotation({0, 1, 0}, 0.5f * std::sin(time * 0.9f)) * rotation({1, 0, 0}, 0.08f * std::sin(time * 1.1f));
  turns[left_arm] = rotation({1, 0, 0}, 0.25f * std::sin(time * 1.5f));
  turns[right_arm] = rotation({1, 0, 0}, -0.25f * std::sin(time * 1.5f));
  turns[left_hand] = rotation({1, 0, 0}, -0.2f - 0.15f * std::sin(time * 1.5f));
  turns[right_hand] = rotation({1, 0, 0}, -0.2f + 0.15f * std::sin(time * 1.5f));
  std::array<Transform, joint_count> out{};
  for (u32 i = 0; i < joint_count; ++i) {
    auto pivot = bones[i].pivot;
    auto own = transform(pivot - rotate(turns[i], pivot), turns[i]);
    out[i] = i ? chain(out[bones[i].parent], own) : own;
  }
  return out;
}

int fail_with(std::string_view what, std::error_code error)
{
  std::fprintf(stderr, "%.*s: %s\n", static_cast<int>(what.size()), what.data(), error.message().c_str());
  return 1;
}

/// Makes things, and remembers what went wrong first.
struct Maker {
  Device &device;
  Renderer &renderer;
  std::error_code error;

  template <class T>
  T keep(Result<T> made)
  {
    if (!made && !error) {
      error = made.error();
    }
    return made ? std::move(*made) : T{};
  }

  Mesh mesh(const Shape &shape)
  {
    return keep(renderer.create_mesh({.vertices = shape.vertices, .indices = shape.indices, .skin = shape.skin}));
  }

  SurfaceShader surface(const char *name, f32 reach)
  {
    auto code = SurfaceCode::load(name);
    if (!code) {
      error = error ? error : code.error();
      return {};
    }
    return keep(renderer.create_surface_shader({.code = *code, .reach = reach, .name = name}));
  }

  Pipeline pipeline(const char *vertex, const char *pixel, Format target)
  {
    auto corners = Shader::load(vertex);
    auto pixels = Shader::load(pixel);
    if (!corners || !pixels) {
      error = error ? error : corners ? pixels.error() : corners.error();
      return {};
    }
    return keep(device.create_pipeline(
      GraphicsPipelineDesc{
        .vertex = *corners,
        .pixel = *pixels,
        .colors = {{target, Blend::alpha}},
        .cull = Cull::none,
        .name = "Portrait",
      }));
  }

  /// A picture with all its smaller levels, which the first frame makes.
  Texture texture(const std::vector<u32> &pixels, const char *name, std::vector<Texture> &unfinished)
  {
    auto made = keep(device.create_texture({
      .format = Format::rgba8_srgb,
      .width = texture_size,
      .height = texture_size,
      .mips = 9,
      .storage = true,
      .name = name,
    }));
    if (made) {
      if (auto filled = device.upload(made, std::as_bytes(std::span(pixels))); !filled) {
        error = error ? error : filled.error();
      }
      unfinished.push_back(made);
    }
    return made;
  }
};

/// Puts the portrait into the corner of the finished picture.
struct Panel {
  Device *device = nullptr;
  Pipeline pipeline;
  Texture picture;

  static void record(void *context, Frame &frame, const StageInput &input)
  {
    auto &self = *static_cast<Panel *>(context);
    auto pass = frame.render({
      .name = "Interface",
      .colors = {{.texture = input.target, .load = Load::load}},
      .uses = {{self.picture, Access::sampled}},
    });
    if (pass.bind(self.pipeline)) {
      struct {
        std::array<f32, 4> place;
        u32 picture;
      } constants{{0.02f, 0.62f, 0.02f + 0.34f * 0.75f * 9 / 16, 0.96f}, self.device->sampled(self.picture)};

      pass.constants(constants);
      pass.draw(6);
    }
  }
};

struct Times {
  std::string name;
  f64 gpu = 0;
  f64 cpu = 0;
};

int run(const Options &options)
{
  ThreadPool threads;
  Result<Window> window = fail(Errc::invalid_argument);
  if (!options.offscreen) {
    window = Window::create({.title = "Dazzle outdoors", .width = options.width, .height = options.height});
    if (!window) {
      return fail_with("Window", window.error());
    }
  }
  auto made_device = Device::create({.validation = options.validation, .workers = threads.workers()});
  if (!made_device) {
    return fail_with("Device", made_device.error());
  }
  auto &device = *made_device;
  Result<Swapchain> swapchain = fail(Errc::invalid_argument);
  if (window) {
    swapchain = Swapchain::create(device, window->native_handle());
    if (!swapchain) {
      return fail_with("Swapchain", swapchain.error());
    }
  }
  auto format = swapchain ? swapchain->format() : Format::rgba8_srgb;
  auto made_renderer = Renderer::create(
    device,
    {
      .target = format,
      .shadow_size = 2048,
      .contact_shadows = options.contact,
      .volumetric_fog = options.haze,
      .ray_traced_light = options.rays,
      .ray_traced_reflections = options.rays,
      .probe_rate = options.probe_rate,
    });
  if (!made_renderer) {
    return fail_with("Renderer", made_renderer.error());
  }
  auto &renderer = *made_renderer;
  Maker maker{device, renderer};

  // Land: one patch for all, with more and larger ones farther away. None of them has any vertices.
  std::vector<u32> grid;
  for (u32 y = 0; y < 64; ++y) {
    for (u32 x = 0; x < 64; ++x) {
      auto corner = y * 65 + x;
      for (auto index : {corner, corner + 65, corner + 1, corner + 1, corner + 65, corner + 66}) {
        grid.push_back(index);
      }
    }
  }
  auto patch = maker.keep(renderer.create_mesh({.indices = grid, .generated = 65 * 65, .radius = 1}));
  auto land = maker.keep(renderer.create_material({.shader = maker.surface("Land", 0)}));

  // Water: a square from four numbers.
  u32 square[] = {0, 2, 1, 1, 2, 3};
  auto surface = maker.keep(renderer.create_mesh({.indices = square, .generated = 4, .radius = 1.5f}));
  auto water = maker.keep(
    renderer.create_material({.roughness = 0.05f, .surface = Surface::blended, .shader = maker.surface("Water", 0)}));

  // Plants.
  std::vector<Texture> unfinished;
  auto leaves = maker.texture(leaf_texture(false), "Leaves", unfinished);
  auto fern = maker.texture(leaf_texture(true), "Fern", unfinished);
  auto strands = maker.texture(hair_texture(), "Strands", unfinished);
  auto sway = maker.surface("Plant", 1.5f);
  auto leaf_material = maker.keep(renderer.create_material({
    .color = {0.13f, 0.24f, 0.05f, 1},
    .color_map = leaves,
    .roughness = 0.6f,
    .translucency = {0.7f, 0.8f, 0.3f},
    .surface = Surface::soft,
    .shader = sway,
  }));
  auto fern_material = maker.keep(renderer.create_material({
    .color = {0.14f, 0.26f, 0.06f, 1},
    .color_map = fern,
    .roughness = 0.6f,
    .translucency = {0.7f, 0.8f, 0.3f},
    .surface = Surface::soft,
    .shader = sway,
  }));
  auto bark = maker.keep(
    renderer.create_material({.color = {0.13f, 0.09f, 0.06f, 1}, .roughness = 0.9f, .shader = sway}));
  ModelPart tree_parts[] = {
    {maker.mesh(trunk(10)), bark, 0, 4},
    {maker.mesh(crown(150, 0.085f)), leaf_material, 0, 4},
    {maker.mesh(trunk(4)), bark, 4, 40},
    {maker.mesh(crown(44, 0.155f)), leaf_material, 4, 140},
  };
  ModelPart bush_parts[] = {
    {maker.mesh(bush(5)), fern_material, 0, 22},
    {maker.mesh(bush(2)), fern_material, 22, 110, false},
  };
  auto tree = maker.keep(renderer.create_model({.parts = tree_parts, .fade = 0.15f}));
  auto shrub = maker.keep(renderer.create_model({.parts = bush_parts, .fade = 0.15f}));

  // Grass: a compute shader writes where it is.
  std::vector<u32> tuft;
  constexpr u32 blades = 9;
  for (u32 blade = 0; blade < blades; ++blade) {
    auto first = blade * 7;
    for (u32 index : {0, 1, 2, 2, 1, 3, 2, 3, 4, 4, 3, 5, 4, 5, 6}) {
      tuft.push_back(first + index);
    }
  }
  auto grass_mesh = maker.keep(
    renderer.create_mesh({.indices = tuft, .generated = blades * 7, .center = {0, 0.25f, 0}, .radius = 0.6f}));
  auto grass_material = maker.keep(
    renderer.create_material({.two_sided = true, .shader = maker.surface("Grass", 0.3f)}));
  ModelPart grass_part{grass_mesh, grass_material, 0, 0, false};
  auto grass_model = maker.keep(renderer.create_model({.parts = {&grass_part, 1}}));
  constexpr u32 grass_limit = 140'000;
  auto grass_buffer = maker.keep(device.create_buffer({
    .size = grass_limit * sizeof(SetInstance),
    .stride = sizeof(SetInstance),
    .storage = true,
    .name = "Grass",
  }));
  auto grass_count = maker.keep(
    device.create_buffer({.size = 4, .stride = 4, .storage = true, .name = "Count of grass"}));
  auto place_code = Shader::load("PlaceCS");
  auto place_grass = place_code ? maker.keep(device.create_pipeline(ComputePipelineDesc{*place_code, "Place grass"}))
                                : Pipeline{};

  // The character stands at the shore and looks at the land.
  f32 shore = 40;
  while (land_height(0, shore) < 1.7f && shore < 200) {
    shore += 0.25f;
  }
  Vec3 stand{0, land_height(0, shore), shore};
  auto skin = maker.keep(renderer.create_material({
    .color = {0.62f, 0.4f, 0.3f, 1},
    .roughness = 0.45f,
    .scatter_distance = 0.004f,
  }));
  auto clothes = maker.keep(
    renderer.create_material({.color = {0.09f, 0.12f, 0.2f, 1}, .roughness = 0.9f, .sheen = {0.04f, 0.04f, 0.05f}}));
  auto eyes = maker.keep(renderer.create_material({.color = {0.02f, 0.015f, 0.01f, 1}, .roughness = 0.05f}));
  auto hair = maker.keep(renderer.create_material({
    .color = {0.34f, 0.15f, 0.06f, 1},
    .color_map = strands,
    .roughness = 0.35f,
    .hair = true,
    .surface = Surface::soft,
    .cutoff = 0.35f,
    .two_sided = true,
  }));
  std::array<Instance, 4> body{{
    {maker.mesh(skin_shape()), skin, transform(stand)},
    {maker.mesh(clothes_shape()), clothes, transform(stand)},
    {maker.mesh(eye_shape()), eyes, transform(stand)},
    {maker.mesh(hair_shape()), hair, transform(stand)},
  }};

  // A hut with a door towards the character and a window on its other side.
  Vec3 hut{stand.x - 9, 0, stand.z + 5};
  hut.y = land_height(hut.x, hut.z) + 0.6f;
  auto wood = maker.keep(renderer.create_material({.color = {0.42f, 0.3f, 0.2f, 1}, .roughness = 0.85f}));
  auto plaster = maker.keep(renderer.create_material({.color = {0.72f, 0.68f, 0.6f, 1}, .roughness = 0.95f}));
  auto cloth = maker.keep(renderer.create_material({.color = {0.6f, 0.06f, 0.04f, 1}, .roughness = 1}));
  auto cube = maker.mesh(block());
  std::vector<Instance> house;
  auto add_block = [&](Material material, Vec3 center, Vec3 half) {
    house.push_back({cube, material, transform(hut + center, {}, half)});
  };
  add_block(wood, {0, -0.6f, 0}, {3.2f, 0.6f, 2.7f});
  add_block(wood, {0, 2.9f, 0}, {3.5f, 0.15f, 3});
  add_block(plaster, {0, 1.4f, -2.6f}, {3.2f, 1.4f, 0.1f});
  add_block(plaster, {0, 1.4f, 2.6f}, {3.2f, 1.4f, 0.1f});
  add_block(plaster, {3.1f, 1.4f, -1.55f}, {0.1f, 1.4f, 0.95f});
  add_block(plaster, {3.1f, 1.4f, 1.55f}, {0.1f, 1.4f, 0.95f});
  add_block(plaster, {3.1f, 2.5f, 0}, {0.1f, 0.3f, 0.6f});
  add_block(plaster, {-3.1f, 0.5f, 0}, {0.1f, 0.5f, 2.5f});
  add_block(plaster, {-3.1f, 2.4f, 0}, {0.1f, 0.4f, 2.5f});
  add_block(plaster, {-3.1f, 1.5f, -1.5f}, {0.1f, 0.5f, 1});
  add_block(plaster, {-3.1f, 1.5f, 1.5f}, {0.1f, 0.5f, 1});
  add_block(wood, {-1.2f, 0.4f, -1.4f}, {0.8f, 0.4f, 0.5f});
  add_block(cloth, {1.2f, 1.3f, -2.45f}, {0.8f, 0.9f, 0.03f});
  Light hearth{
    .position = hut + Vec3{-1.2f, 1.25f, -1.4f},
    .range = 7,
    .color = {1, 0.55f, 0.2f},
    .intensity = 5,
    .shadows = true,
  };
  LightProbes probes;
  if (options.probes) {
    probes = maker.keep(renderer.create_light_probes({
      .transform = transform(hut + Vec3{0, 1.4f, 0}, {}, {3.2f, 1.6f, 2.7f}),
      .counts = {5, 3, 4},
      .fade = 0.2f,
      .reach = 30,
      .name = "Hut",
    }));
  }
  // A circle of light around the character, as games use to show what is chosen.
  std::vector<u32> ring_texels;
  for (u32 i = 0; i < 128 * 128; ++i) {
    auto x = (static_cast<f32>(i % 128) + 0.5f) / 64 - 1;
    auto y = (static_cast<f32>(i / 128) + 0.5f) / 64 - 1;
    auto away = std::sqrt(x * x + y * y);
    auto bright = smooth(0.78f, 0.86f, away) * (1 - smooth(0.9f, 0.98f, away));
    ring_texels.push_back(color_of(bright, 1));
  }
  auto ring = maker.keep(
    device.create_texture({.format = Format::rgba8_srgb, .width = 128, .height = 128, .name = "Ring"}));
  if (ring) {
    if (auto filled = device.upload(ring, std::as_bytes(std::span(ring_texels))); !filled) {
      return fail_with("Ring", filled.error());
    }
  }
  Decal circle{
    .transform = transform(stand, rotation({1, 0, 0}, -pi / 2), {0.9f, 0.9f, 0.6f}),
    .color = {0, 0, 0, 0},
    .emission = {0.15f, 0.7f, 1.2f},
    .emission_map = ring,
  };

  // Every sixteenth plant is a tree.
  std::vector<SetInstance> plants;
  std::mt19937 random(1);
  std::uniform_real_distribution<f32> any(0, 1);
  while (plants.size() < options.plants) {
    bool is_tree = plants.size() % 16 == 0;
    auto away = std::sqrt(any(random)) * (is_tree ? 1100.0f : 420.0f);
    auto angle = any(random) * 2 * pi;
    Vec3 place{away * std::cos(angle), 0, away * std::sin(angle)};
    place.y = land_height(place.x, place.z);
    auto apart = length(Vec3{place.x - stand.x, 0, place.z - stand.z});
    bool in_hut = length(Vec3{place.x - hut.x, 0, place.z - hut.z}) < (is_tree ? 9.0f : 4.8f);
    if (place.y < (is_tree ? 1.6f : 0.7f) || apart < (is_tree ? 14.0f : 2.5f) || in_hut) {
      continue;
    }
    auto size = is_tree ? 6 + 6 * any(random) : 0.35f + 0.5f * any(random);
    plants.push_back({
      .transform = transform(place, rotation({0, 1, 0}, any(random) * 2 * pi), {size, size, size}),
      .values = {is_tree ? 0.35f : 0.12f, any(random) * 2 * pi, 0.8f + 0.6f * any(random), 0.7f + 0.6f * any(random)},
      .model = is_tree ? tree.index : shrub.index,
    });
  }
  std::vector<InstanceSet> sets;
  if (!plants.empty()) {
    sets.push_back(maker.keep(renderer.create_instance_set({.instances = plants, .name = "Plants"})));
  }
  sets.push_back(
    maker.keep(renderer.create_instance_set({.buffer = grass_buffer, .count = grass_count, .name = "Grass"})));

  // The sky, and the second view.
  auto sky_code = SkyCode::load("Outdoors");
  auto sky = sky_code ? maker.keep(renderer.create_sky_shader({.code = *sky_code})) : SkyShader{};
  constexpr u32 portrait_width = 540;
  constexpr u32 portrait_height = 720;
  auto portrait = maker.keep(device.create_texture({
    .format = format,
    .width = portrait_width,
    .height = portrait_height,
    .target = true,
    .name = "Portrait",
  }));
  auto view = maker.keep(renderer.create_view({.transparent = true}));
  Panel panel{&device, maker.pipeline("PanelVS", "PanelPS", format), portrait};
  Texture canvas;
  if (options.offscreen) {
    canvas = maker.keep(device.create_texture({
      .format = format,
      .width = options.width,
      .height = options.height,
      .target = true,
      .name = "Canvas",
    }));
  }
  if (!place_code || !sky_code) {
    return fail_with("Shaders", place_code ? sky_code.error() : place_code.error());
  }
  if (maker.error) {
    return fail_with("Scene", maker.error);
  }
  // Compare times and pictures only once everything is there.
  while (device.pipelines_compiling() || !device.uploads_finished()) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  std::vector<Readback> saved;
  Readback tufts;
  std::vector<Times> passes;
  std::vector<f64> draw_times;
  u64 timed = 0;
  f64 whole_gpu = 0;
  auto last_joints = pose(0);
  bool closed = false;
  auto start = Clock::now();
  auto seconds = [&] {
    return std::chrono::duration<f64>(Clock::now() - start).count();
  };
  u64 count = 0;
  for (;
    !closed && (!options.frames || count < options.frames) && (options.seconds <= 0 || seconds() < options.seconds);
    ++count) {
    if (window) {
      for (auto &event : window->take_events()) {
        closed = closed || event.type == EventType::close;
      }
      swapchain->wait();
    }
    auto began = device.begin_frame();
    if (!began) {
      return fail_with("Frame", began.error());
    }
    auto &frame = *began;
    Result<Texture> target = canvas;
    if (swapchain) {
      target = frame.acquire(*swapchain);
      if (!target) {
        return fail_with("Picture", target.error());
      }
    }
    for (auto texture : unfinished) {
      frame.generate_mips(texture);
    }
    unfinished.clear();
    if (*target) {
      auto size = device.description(*target);
      // One step for each frame, so that a picture always shows the same.
      auto time = static_cast<f32>(std::min(count, options.freeze)) / 60;
      auto moved = time * options.speed;

      Camera camera{.field_of_view = 0.9f, .near_distance = 0.05f};
      if (options.camera == "walk") {
        auto angle = pi / 2 + 0.25f + moved * 1.4f / 95;
        camera.position = {95 * std::cos(angle), 0, 95 * std::sin(angle)};
        camera.position.y = std::max(land_height(camera.position.x, camera.position.z), 0.3f) + 1.75f;
        auto ahead = angle + 0.35f;
        camera.rotation = look_at(camera.position, {80 * std::cos(ahead), 2.4f, 80 * std::sin(ahead)});
      } else if (options.camera == "hut") {
        auto turn = moved * 0.35f;
        camera.position = hut + Vec3{1.6f + 0.4f * std::sin(turn), 1.55f, 1.6f};
        camera.rotation = look_at(camera.position, hut + Vec3{-2 + 1.5f * std::sin(turn), 1.1f, -1.6f});
        camera.field_of_view = 1.1f;
      } else {
        auto angle = 0.75f + (options.camera == "still" ? 0 : moved * 0.25f);
        camera.position = stand + Vec3{4.2f * std::sin(angle), 0, 4.2f * std::cos(angle)};
        camera.position.y = std::max(land_height(camera.position.x, camera.position.z), 0.2f) + 1.9f;
        camera.rotation = look_at(camera.position, stand + Vec3{0, 1.15f, 0});
      }

      World world{
        .camera = camera.position,
        .time = time,
        .wind = options.calm ? Vec2{} : Vec2{0.8f, 0.45f},
        .pixel = 2 * std::tan(camera.field_of_view / 2) / static_cast<f32>(size.height),
      };
      auto hour = (options.evening ? 0.22f : 0.75f) + (options.turn ? time * 0.02f : 0.0f);
      Sun sun{.direction = normalize(Vec3{std::cos(hour) * 0.8f, std::sin(hour), std::cos(hour) * 0.6f})};
      auto low = 1 - smooth(0.05f, 0.5f, sun.direction.y);
      sun.color = {1, 1 - 0.45f * low, 1 - 0.75f * low};
      sun.intensity = 4 * smooth(-0.02f, 0.15f, sun.direction.y);

      // The character.
      auto joints = pose(time);
      for (auto &part : body) {
        part.joints = joints;
        part.last_joints = last_joints;
      }
      std::vector<Instance> instances(body.begin(), body.end());
      instances.insert(instances.end(), house.begin(), house.end());
      auto center = Vec3{std::round(camera.position.x / 32) * 32, 0, std::round(camera.position.z / 32) * 32};
      for (u32 level = 0; level < 7; ++level) {
        auto edge = static_cast<f32>(32u << level);
        for (i32 i = 0; i < 16; ++i) {
          auto x = i % 4 - 2;
          auto z = i / 4 - 2;
          // Finer patches are in the middle.
          if (level && x >= -1 && x < 1 && z >= -1 && z < 1) {
            continue;
          }
          Vec3 corner{center.x + static_cast<f32>(x) * edge, 0, center.z + static_cast<f32>(z) * edge};
          instances.push_back({
            .mesh = patch,
            .material = land,
            // Only for the ball around it.
            .transform = transform({corner.x + edge / 2, 40, corner.z + edge / 2}, {}, {edge, edge + 60, edge}),
            .values = {corner.x, corner.z, edge, edge * 2},
          });
        }
      }
      instances.push_back({.mesh = surface, .material = water, .transform = transform({}, {}, {900, 1, 900})});

      Use grass_uses[] = {{grass_buffer, Access::storage}, {grass_count, Access::storage}};
      {
        auto pass = frame.copy({.name = "Clear count", .uses = {{grass_count, Access::copy_destination}}});
        u32 nothing = 0;
        pass.write(grass_count, std::as_bytes(std::span(&nothing, 1)));
      }

      Scene portrait_scene{
        .camera =
          {
            .position = stand + Vec3{0.25f, 1.62f, 0.95f},
            .rotation = look_at(stand + Vec3{0.25f, 1.62f, 0.95f}, stand + Vec3{0, 1.56f, 0}),
            .field_of_view = 0.5f,
          },
        .instances = body,
        .sun = sun,
        .sky = {.shader = sky},
        .constants = std::as_bytes(std::span(&world, 1)),
      };
      Scene scene{
        .camera = camera,
        .instances = instances,
        .sets = sets,
        .sun = sun,
        .sky = {.shader = sky},
        .fog = {.density = options.haze ? 0.006f : 0.0006f, .falloff = 0.01f, .sky = 1},
        .render_scale = options.scale,
        .constants = std::as_bytes(std::span(&world, 1)),
        .refraction = true,
      };
      scene.lights = {&hearth, 1};
      scene.decals = {&circle, 1};
      if (options.probes) {
        scene.probes = {&probes, 1};
      }
      if (options.haze) {
        scene.fog.sun = 0.3f;
        scene.fog.sun_sides = 0.03f;
        scene.fog.reach = 120;
      }
      if (options.mood) {
        scene.grading = {.tint = {1.12f, 1, 0.84f}, .contrast = 1.12f, .saturation = 0.9f};
      }
      ScenePass interface{Stage::after_tone_mapping, &Panel::record, &panel};
      scene.passes = {&interface, 1};

      {
        // The land is a formula, so this needs nothing but the place of the camera.
        auto pass = frame.compute({.name = "Place grass", .uses = {grass_uses[0], grass_uses[1]}});
        pass.bind(place_grass);
        pass.uniforms(2, world);
        pass.constants(
          std::array<u32, 4>{
            device.storage(grass_buffer),
            device.storage(grass_count),
            grass_model.index,
            grass_limit,
          });
        pass.dispatch(48, 48);
      }
      auto before = Clock::now();
      auto drawn = renderer.draw(frame, portrait_scene, portrait, view);
      if (drawn) {
        drawn = renderer.draw(frame, scene, *target);
      }
      if (!drawn) {
        return fail_with("Draw", drawn.error());
      }
      draw_times.push_back(std::chrono::duration<f64, std::milli>(Clock::now() - before).count());
      last_joints = joints;
      if (!options.pictures.empty() && options.frames && count + options.count >= options.frames) {
        saved.push_back(frame.read_back(*target));
      }
    }
    if (options.frames && count + 1 == options.frames) {
      tufts = frame.read_back(grass_count);
    }
    if (auto submitted = device.submit(std::move(frame)); !submitted) {
      return fail_with("Submit", submitted.error());
    }
    // The first pictures still set things up.
    if (count >= 60) {
      ++timed;
      f64 end = 0;
      for (auto &pass : device.timings()) {
        auto found = std::ranges::find(passes, pass.name, &Times::name);
        if (found == passes.end()) {
          found = passes.insert(passes.end(), {pass.name});
        }
        found->gpu += pass.gpu_ms;
        found->cpu += pass.cpu_ms;
        end = std::max(end, pass.start_ms + pass.gpu_ms);
      }
      whole_gpu += end;
    }
  }
  auto passed = seconds();

  if (auto waited = device.wait_idle(); !waited) {
    return fail_with("Wait", waited.error());
  }
  for (std::size_t i = 0; i < saved.size(); ++i) {
    if (auto pixels = device.read(saved[i])) {
      auto width = canvas ? options.width : swapchain->width();
      auto height = canvas ? options.height : swapchain->height();
      if (auto done = save_png(options.pictures + "-" + std::to_string(i) + ".png", *pixels, width, height); !done) {
        return fail_with("Picture", done.error());
      }
    }
  }
  if (auto counted = device.read(tufts); counted && counted->size() >= 4) {
    u32 number = 0;
    std::memcpy(&number, counted->data(), 4);
    std::printf("%u tufts of grass around the camera\n", number);
  }
  auto stats = renderer.stats();
  std::printf(
    "%llu frames in %.1f s, %u plants, %u visible, %u triangles, %u lost\n",
    static_cast<unsigned long long>(count),
    passed,
    options.plants,
    stats.visible,
    stats.triangles,
    stats.lost);
  if (timed) {
    std::printf("%-24s %8s %8s\n", "Pass", "GPU ms", "CPU ms");
    for (auto &pass : passes) {
      std::printf("%-24s %8.3f %8.3f\n", pass.name.c_str(), pass.gpu / timed, pass.cpu / timed);
    }
    std::ranges::sort(draw_times);
    std::printf("%-24s %8.3f\n", "Whole frame", whole_gpu / timed);
    std::printf("%-24s %8s %8.3f\n", "Both draw(), median", "", draw_times[draw_times.size() / 2]);
  }
  std::printf("%u validation messages\n", device.validation_errors());
  return device.validation_errors() ? 1 : 0;
}

} // namespace

int main(int count, char **arguments)
{
  Options options;
  for (int i = 1; i < count; ++i) {
    std::string_view argument = arguments[i];
    auto left = count - i - 1;
    auto number = [&] {
      return std::strtod(arguments[++i], nullptr);
    };
    if (argument == "--offscreen") {
      options.offscreen = true;
    } else if (argument == "--size" && left >= 2) {
      options.width = static_cast<u32>(number());
      options.height = static_cast<u32>(number());
    } else if (argument == "--frames" && left) {
      options.frames = static_cast<u64>(number());
    } else if (argument == "--seconds" && left) {
      options.seconds = number();
    } else if (argument == "--plants" && left) {
      options.plants = static_cast<u32>(number());
    } else if (argument == "--camera" && left) {
      options.camera = arguments[++i];
    } else if (argument == "--speed" && left) {
      options.speed = static_cast<f32>(number());
    } else if (argument == "--scale" && left) {
      options.scale = static_cast<f32>(number());
    } else if (argument == "--pictures" && left) {
      options.pictures = arguments[++i];
    } else if (argument == "--count" && left) {
      options.count = static_cast<u32>(number());
    } else if (argument == "--freeze" && left) {
      options.freeze = static_cast<u64>(number());
    } else if (argument == "--calm") {
      options.calm = true;
    } else if (argument == "--evening") {
      options.evening = true;
    } else if (argument == "--turn") {
      options.turn = true;
    } else if (argument == "--rays") {
      options.rays = true;
    } else if (argument == "--haze") {
      options.haze = true;
    } else if (argument == "--contact") {
      options.contact = true;
    } else if (argument == "--probes" && left) {
      options.probes = true;
      options.probe_rate = static_cast<u32>(number());
    } else if (argument == "--mood") {
      options.mood = true;
    } else if (argument == "--validation") {
      options.validation = true;
    } else {
      std::fprintf(stderr, "Unknown option: %s\n", arguments[i]);
      return 1;
    }
  }
  return run(options);
}
