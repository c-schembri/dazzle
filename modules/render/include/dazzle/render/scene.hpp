#pragma once

#include <dazzle/gpu/resource.hpp>
#include <dazzle/render/math.hpp>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace dazzle {

class Frame;

using Mesh = Handle<struct MeshTag>;
using Material = Handle<struct MaterialTag>;
using Environment = Handle<struct EnvironmentTag>;
/// A function of the program for the colour of the sky.
using SkyShader = Handle<struct SkyShaderTag>;
/// What a picture remembers of the one before it.
using View = Handle<struct ViewTag>;
/// Meshes that show a thing together and at different distances.
using Model = Handle<struct ModelTag>;
/// Any number of things that stay on the GPU.
using InstanceSet = Handle<struct InstanceSetTag>;
/// Places in a box that know the light around them.
using LightProbes = Handle<struct LightProbesTag>;
/// Functions of the program that place vertices and say what surfaces look like.
using SurfaceShader = Handle<struct SurfaceShaderTag>;

struct Vertex {
  Vec3 position;
  Vec3 normal{0, 1, 0};
  /// Along u, with the sign of the third axis in w. Only normal maps need it.
  Vec4 tangent{1, 0, 0, 1};
  Vec2 uv;
};

/// One level of detail: a part of the indices of a mesh.
struct MeshLevel {
  u32 first_index = 0;
  u32 index_count = 0;
  /// How far this level strays from the finest one, in the units of the mesh.
  f32 error = 0;
};

/// The joints of a skeleton that move a vertex. The weights add up to 1.
struct SkinVertex {
  std::array<u16, 4> joints{};
  std::array<f32, 4> weights{1, 0, 0, 0};
};

/// How far a morph target moves a vertex.
struct MorphVertex {
  Vec3 position;
  Vec3 normal{0, 0, 0};
};

/// Triangles whose front is counter-clockwise.
struct MeshDesc {
  std::span<const Vertex> vertices;
  std::span<const u32> indices;
  /// One for each vertex, or none for a mesh without a skeleton.
  std::span<const SkinVertex> skin;
  /// All vertices of the first morph target, then all of the second, and so on.
  std::span<const MorphVertex> morphs;
  /// Up to 8, from fine to coarse. None means that all indices are the only level.
  std::vector<MeshLevel> levels;
  /// Draw the triangles in this order, which shows where a blended material covers itself. Parts of the mesh are then
  /// never left out on their own.
  bool keep_order = false;
  /// Anything that a surface shader of the program wants to know about each vertex, for mesh_extra<T>() there: the same
  /// number of bytes for each, which is a multiple of 4.
  std::span<const std::byte> extra;
  /// Instead of vertices, as for patches of land or water: how many of them the vertex function of a surface shader
  /// makes from their numbers. Indices below this are still needed, but one such mesh serves any number of instances.
  /// Rays do not see it, and materials without such a function do not show it.
  u32 generated = 0;
  /// A ball around all of those, before the transform of an instance.
  Vec3 center;
  f32 radius = 1;
};

enum class Surface : u8 {
  solid,
  /// Holes where alpha is below MaterialDesc::cutoff.
  cutout,
  /// Soft edges without an order, for hair, grass and fur: alpha is the part of the pixels that show, others in each
  /// picture, and antialiasing blends them. Shadows and rays treat it like a cutout.
  soft,
  /// Mixed with what is behind it. Casts no shadow, and shows no scattering. Rays go through up to four of them.
  blended,
};

/// A metal and roughness material. Every texture multiplies the value beside it.
struct MaterialDesc {
  std::array<f32, 4> color{1, 1, 1, 1};
  /// Should have an srgb format.
  Texture color_map;
  f32 roughness = 0.5f;
  f32 metalness = 0;
  /// Occlusion, roughness and metalness in red, green and blue.
  Texture surface_map;
  /// Only red and green are read, so bc5_unorm suits it. Green points up.
  Texture normal_map;
  Vec3 emission;
  Texture emission_map;
  /// Carves the surface: white is level with it, and black lies deepest. Only red is read, so bc4_unorm suits it. The
  /// picture shifts with the view as if it were deep, and the sun casts shadows in there, but edges, other shadows and
  /// the holes of cutouts stay as they are. Costs more the flatter the view.
  Texture height_map;
  /// How deep black lies, as a part of the width of the texture.
  f32 height = 0.03f;
  /// How much of a clear layer lies on top, from 0 to 1, as on painted cars and wet or varnished things. It mirrors on
  /// its own, and follows the surface without its normal map.
  f32 clear_coat = 0;
  f32 clear_coat_roughness = 0.05f;
  /// Colour of fibres that stand up from cloth and catch light at flat angles. Black means none. Try the colour of the
  /// cloth, or a lighter one for velvet.
  Vec3 sheen;
  /// From 0.3 to 1. Smaller keeps it closer to the edges.
  f32 sheen_roughness = 0.5f;
  /// Metres within which most of the light that gets in comes out again, for skin, wax and marble. About 0.004 suits
  /// skin. Zero means that it comes out where it got in. The sun also shines through thin parts, if it casts shadows.
  /// Light spreads only between places that the picture shows, so very wide scattering comes out too dark at edges.
  /// Blended surfaces ignore it.
  f32 scatter_distance = 0;
  /// How far each colour gets, as a part of that distance. This is for skin.
  Vec3 scatter_color{1, 0.37f, 0.19f};
  /// The part of the light from behind that comes through something thin, such as a leaf, as a factor on its colour.
  /// Black means none. Needs two_sided or a cutout, because such things have no inside.
  Vec3 translucency;
  /// Shine like strands of hair, with a white highlight and one in the colour of the hair beside it. The strands run
  /// along v, with their roots at the top of the textures. Metalness, clear coat and sheen do nothing then. Most hair
  /// has a roughness of 0.2 to 0.5, and is soft.
  bool hair = false;
  Surface surface = Surface::solid;
  f32 cutoff = 0.5f;
  /// Show the back of triangles too. Cutouts and soft surfaces always do.
  bool two_sided = false;
  /// Let Scene::decals paint it. Turn this off for characters, so that marks on the ground stay there.
  bool decals = true;
  /// Draw with functions of the program. All members above reach the pixel function as numbers, and with their textures
  /// if it calls standard_surface(), but scatter_distance does nothing. Rays see the surface as if there were no
  /// shader: the members above on a mesh that the vertex function has not moved.
  SurfaceShader shader;
  /// For material_constants<T>() in that shader, such as indices of more textures. Copied. Members lie as in C++,
  /// without the padding of constant buffers.
  std::span<const std::byte> constants;
};

/// A mesh somewhere in the world. Mirroring transforms need a two-sided material.
struct Instance {
  Mesh mesh;
  Material material;
  Transform transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  /// Where it was in the last picture, if it moves. Without this it leaves a trail.
  std::optional<Transform> last_transform;
  /// For each joint, how it moves the mesh away from the pose it was made in: the joint now, after the inverse of the
  /// joint in that pose. A skinned mesh without them keeps its pose.
  std::span<const Transform> joints;
  /// The joints of the last picture, as many as above. None means that they have not moved.
  std::span<const Transform> last_joints;
  /// How much each morph target counts. Missing ones count nothing.
  std::span<const f32> morph_weights;
  /// For a surface shader of the program.
  std::array<f32, 4> values{};
};

/// One mesh of a model, or one of its levels of detail.
struct ModelPart {
  Mesh mesh;
  /// Any but a blended one.
  Material material;
  /// Shows it between these distances from the camera, in metres, for a thing of scale 1. One that is twice as large
  /// shows it up to twice as far. Zero as the second one means that it never goes.
  f32 near_distance = 0;
  f32 far_distance = 0;
  /// Light probes also see only what casts shadows.
  bool shadows = true;
};

/// What the things in an instance set look like. Parts that end where others begin are levels of detail, and so are the
/// levels of each mesh, which change by themselves. Both fade into each other.
struct ModelDesc {
  /// A tree may have a trunk and leaves up close, and a flat picture far away.
  std::span<const ModelPart> parts;
  /// The part of each distance that a change takes. Pixels of both levels mix meanwhile, and antialiasing blends them.
  f32 fade = 0.1f;
};

/// One thing in an instance set. Shaders know it as dazzle::SetInstance.
struct SetInstance {
  Transform transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  /// For a surface shader of the program.
  std::array<f32, 4> values{};
  /// Model::index, or no_place for nothing at all.
  u32 model = no_place;
};

struct InstanceSetDesc {
  /// The first things in it. Copied in the background.
  std::span<const SetInstance> instances;
  /// Room for so many. Zero means that there is only room for those above.
  u32 capacity = 0;
  /// Instead of both, things that a compute shader of the program writes, in a buffer with the stride of SetInstance.
  /// It must stay until the set is destroyed.
  Buffer buffer;
  /// How many there are, in a buffer with a stride of 4, at this place counted in numbers. Empty means as many as fit.
  Buffer count;
  u32 count_place = 0;
  std::string name = "Instance set";
};

/// A light with a place. It is a spotlight if the outer angle is above zero.
struct Light {
  Vec3 position;
  /// Nothing beyond this is lit. Smaller is faster.
  f32 range = 10;
  Vec3 color{1, 1, 1};
  f32 intensity = 1;
  /// Where a spotlight points, with length 1.
  Vec3 direction{0, -1, 0};
  /// Half angles in radians, between which the light fades out.
  f32 inner_angle = 0;
  f32 outer_angle = 0;
  /// A spotlight takes one shadow map of RendererOptions::light_shadows, and any other light takes six. Lights that
  /// find none left, in the order of the scene, shine without shadows.
  bool shadows = false;
};

/// A picture thrown onto whatever surfaces lie in a box, such as a bullet hole, a road marking or a circle of light.
struct Decal {
  /// Places a box from -1 to 1 on every axis. The picture lies in its x and y, upright, and falls along its z axis onto
  /// surfaces that face the positive side.
  Transform transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  /// Replaces the colour of the surface, as far as alpha says.
  std::array<f32, 4> color{1, 1, 1, 1};
  Texture color_map;
  f32 roughness = 0.8f;
  f32 metalness = 0;
  /// Bends the surface, as far as alpha says. Like MaterialDesc::normal_map, with green towards the top of the picture.
  Texture normal_map;
  /// Light it gives off on top of what the surface does. With a map that says where, and without one alpha does.
  Vec3 emission;
  /// Should have an srgb format. Multiplies emission.
  Texture emission_map;
};

/// A flat picture that turns towards the camera, for smoke, sparks and the like. Light does not change it.
struct Particle {
  Vec3 position;
  /// Half of its width.
  f32 size = 0.1f;
  /// The light it gives off or sends on, and how much it covers.
  std::array<f32, 4> color{1, 1, 1, 1};
  /// Empty draws a soft round spot.
  Texture map;
  /// Around the line of sight, in radians.
  f32 rotation = 0;
  /// 0 covers what is behind it, and 1 only adds light, like fire.
  f32 glow = 0;
  /// Fade out this close to a surface behind it. Zero cuts off hard.
  f32 softness = 0.2f;
};

struct Sun {
  /// From the ground to the sun, of any length.
  Vec3 direction{0.4f, 0.8f, 0.5f};
  Vec3 color{1, 0.96f, 0.9f};
  f32 intensity = 3;
  bool shadows = true;
  /// How far from the camera shadows reach.
  f32 shadow_distance = 150;
  /// With RendererOptions::contact_shadows: how far away in metres a thing can be and still cast one.
  f32 contact_distance = 0.25f;
};

/// A picture of the light from everywhere, such as an HDR photo of a place.
struct EnvironmentDesc {
  /// Linear light, in rows from the top. It wraps around the world: the middle lies along the negative z axis, the top
  /// edge straight up, and the right half towards positive x.
  std::span<const Vec3> pixels;
  u32 width = 0;
  u32 height = 0;
  /// Texels along each side of the cube it is kept in, rounded up to a power of two.
  u32 size = 512;
};

/// Places spread evenly through a box that look around and remember the light there. Surfaces in the box then get light
/// that comes from other surfaces, and rooms and caves are as dark as they should be, on every card. What moves gets
/// that light too, but sends none on.
struct LightProbesDesc {
  /// Places a box from -1 to 1 on every axis, such as around a house or a cave. Make it as large as the house is from
  /// outside, and fade as thick as the walls. Then the rooms get all of this light and the outside none. Each probe
  /// stands in the middle of its share of the box. Those that end up within walls count for nothing.
  Transform transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  /// How many along each side, and up to 4096 together. One every one or two metres suits rooms.
  std::array<u32, 3> counts{8, 3, 8};
  /// Metres inside the faces of the box within which it gives way to other probes, or to the sky.
  f32 fade = 0.5f;
  /// How far they look, in metres. Behind that is the sky.
  f32 reach = 50;
  std::string name = "Light probes";
};

/// Shown behind everything, and lights what the sun and the lights do not.
struct Sky {
  Vec3 zenith{0.15f, 0.3f, 0.7f};
  Vec3 horizon{0.6f, 0.7f, 0.85f};
  Vec3 ground{0.2f, 0.18f, 0.16f};
  /// Takes the place of the three colours and of the environment, once it has been compiled.
  SkyShader shader;
  /// Takes the place of the three colours.
  Environment environment;
  f32 environment_strength = 1;
  /// Turns it around the y axis, in radians.
  f32 environment_turn = 0;
};

/// A layer of clouds that the sun and the sky light. The camera and everything else may be in front of them, among them
/// or above. Mirrors and bounced light show a sky without them.
struct Clouds {
  /// About how much of the sky they fill, from 0 to 1. Zero means none.
  f32 cover = 0;
  /// Heights in metres.
  f32 bottom = 1500;
  f32 top = 3500;
  /// Part of the light that one metre takes away.
  f32 density = 0.02f;
  /// Metres after which their shapes repeat.
  f32 size = 12000;
  /// Moves them. Use the wind multiplied by the time.
  Vec3 offset;
  /// How dark their shadows are, from 0 to 1. Within about 15 kilometres each cloud casts its own, and beyond that only
  /// their average counts.
  f32 shadows = 1;
};

/// Haze that gets thinner with height.
struct Fog {
  /// Part of the light that one metre takes away at height zero. Zero means clear air.
  f32 density = 0;
  /// How fast it thins out: at 1 / falloff metres up, about a third is left.
  f32 falloff = 0.05f;
  Vec3 color{0.6f, 0.7f, 0.85f};
  /// Part of the light of the sun that the haze sends on, most of it straight ahead.
  f32 sun = 0.05f;
  /// How much the haze takes on the colour of the sky behind it, from 0 to 1, instead of its own.
  f32 sky = 0;
  /// Part of the light of the sun that the haze sends to all sides alike. Shafts of light show from the side with it.
  f32 sun_sides = 0;
  /// With RendererOptions::volumetric_fog: the part of the light of lamps that the haze sends on.
  f32 lamps = 0.08f;
  /// And how far from the camera in metres shadows and lamps show in it. Smaller is sharper.
  f32 reach = 150;
};

/// Where in a picture a pass of the program runs.
enum class Stage : u8 {
  /// The depth of all solid things and all shadows are there, and the sky behind everything. What a pass draws here
  /// with depth hides what is behind it, but casts no shadow and darkens no corners.
  before_surfaces,
  /// Solid things are there, and nothing see-through yet.
  after_surfaces,
  /// The finished picture, for an interface. There is no depth any more that fits its pixels.
  after_tone_mapping,
};

/// What a pass of the program can use.
struct StageInput {
  /// Linear light in rgba16_float, motion in rg16_float and depth in d32_float, all of the same size. Motion says how
  /// far each place moved since the last picture, as a part of the width and height, to the right and down. Draw into
  /// all three with Load::load. Empty after tone mapping.
  ///
  /// Antialiasing averages many pictures, in which sparks and other small quick things would all but vanish. Draw them
  /// with ColorOutput::lowers_alpha to keep them as they are. Alpha has no other use here unless the picture is
  /// transparent.
  Texture light;
  Texture motion;
  Texture depth;
  /// Copies of light and depth to read while drawing, as light_behind() and depth_behind() do. Only in
  /// Stage::after_surfaces.
  Texture solid_light;
  Texture solid_depth;
  /// What draw() draws into. Only after tone mapping.
  Texture target;
  u32 width = 0;
  u32 height = 0;
  /// Give this to Pass::uniforms(1) for everything in <dazzle/render/lighting.hlsli>, and declare the uses below for it
  /// in the pass. Depth is one of them, so such a pass has to set DepthTarget::read_only.
  u64 frame_data = 0;
  std::span<const Use> uses;
};

/// Passes that the program records in the middle of a picture.
struct ScenePass {
  Stage stage = Stage::after_surfaces;
  /// Called within draw(), once, on the same thread. It may begin any number of passes of the frame, and must end them.
  void (*record)(void *context, Frame &frame, const StageInput &input) = nullptr;
  void *context = nullptr;
};

/// A source of particles that the GPU moves, such as a fire or a fountain. Where each of them is follows from the time
/// alone, so a scene can be skipped or drawn twice. They pass through surfaces.
struct Emitter {
  Vec3 position;
  /// Particles begin anywhere this close to it.
  f32 radius = 0;
  /// How the emitter itself moves, so that what it gave off earlier stays behind.
  Vec3 velocity;
  /// Where particles go, with length 1, and the half angle of the cone around that.
  Vec3 direction{0, 1, 0};
  f32 spread = 0.3f;
  f32 speed = 1;
  /// How much speed, size and life differ between particles, from 0 to 1.
  f32 variety = 0.3f;
  Vec3 acceleration;
  /// How fast they become as slow as the air, as a part for each second.
  f32 drag = 0;
  Vec3 wind;
  /// Particles for each second, and the seconds that each of them stays. Up to a million at once.
  f32 rate = 100;
  f32 life = 1;
  /// Seconds since it began, and after how many it gives off no more. Zero never stops.
  f64 time = 0;
  f32 duration = 0;
  /// Emitters with the same seed look the same.
  u32 seed = 0;
  /// Half of the width, and the colour, at the start and at the end of a life. As for Particle.
  f32 start_size = 0.1f;
  f32 end_size = 0.1f;
  std::array<f32, 4> start_color{1, 1, 1, 1};
  std::array<f32, 4> end_color{1, 1, 1, 0};
  Texture map;
  /// The fastest turning in radians for each second, in both directions.
  f32 spin = 0;
  f32 glow = 0;
  f32 softness = 0.2f;
};

/// How colours change at the very end, for the mood of a place or an hour. Costs next to nothing. Does nothing without
/// RendererOptions::tone_mapping.
struct Grading {
  /// Multiplies all light, such as {1.1, 1, 0.85} for a warmer picture.
  Vec3 tint{1, 1, 1};
  /// Above 1 makes dark places darker and bright ones brighter. Middle grey stays.
  f32 contrast = 1;
  /// Zero leaves only grey.
  f32 saturation = 1;
  /// A table with a new colour for each, as most programs for pictures can make it. A volume with as many texels along
  /// each side: red grows along the width, green along the height and blue along the depth. What goes in and comes out
  /// is encoded like sRGB, so its format must not be an srgb one. Empty changes nothing.
  Texture table;
  /// Another one to change over to, and how far that has come, from 0 to 1.
  Texture next_table;
  f32 next = 0;
};

/// On the way from one to the other, as far as part says, such as between two places. Takes the table of each.
inline Grading mix(const Grading &from, const Grading &to, f32 part) noexcept
{
  auto between = [&](f32 a, f32 b) {
    return a + (b - a) * part;
  };
  return {
    .tint = from.tint * (1 - part) + to.tint * part,
    .contrast = between(from.contrast, to.contrast),
    .saturation = between(from.saturation, to.saturation),
    .table = from.table,
    .next_table = to.table,
    .next = part,
  };
}

struct Camera {
  Vec3 position;
  Quat rotation;
  /// From the lower to the upper edge, in radians.
  f32 field_of_view = 1.0f;
  f32 near_distance = 0.05f;
};

/// Everything to draw, once. The renderer keeps no part of it, so one thread can prepare the next scene while another
/// draws this one. What its spans point at must stay until draw() returns.
struct Scene {
  Camera camera;
  std::span<const Instance> instances;
  /// Thousands of resting things, such as plants and stones, or those that compute shaders place. The GPU alone looks
  /// at each of them, so their number costs the processor nothing. Rays do not see them.
  std::span<const InstanceSet> sets;
  /// Up to 1024. Any number of them may shine on one place.
  std::span<const Light> lights;
  /// Any number. Later ones cover earlier ones. Of those in view the 1024 nearest show.
  std::span<const Decal> decals;
  /// In any order.
  std::span<const Particle> particles;
  /// Drawn from far to near, in front of all particles above.
  std::span<const Emitter> emitters;
  Sun sun;
  Sky sky;
  /// Up to 32. Earlier ones cover later ones, so name a house before the land around it. Costs time for each that the
  /// picture shows. The renderer looks around from a few of them in each picture: RendererOptions::probe_rate.
  std::span<const LightProbes> probes;
  Clouds clouds;
  Fog fog;
  /// Multiplies all light before it becomes a colour, on top of what automatic exposure finds.
  f32 exposure = 1;
  Grading grading;
  /// Since the last picture, for automatic exposure and the libraries of card makers.
  f32 seconds = 1.0f / 60;
  /// Draw this part of the width and height, from 0.25 to 1, and let antialiasing fill in the rest over a few pictures.
  /// May change all the time. Without antialiasing it is always 1.
  f32 render_scale = 1;
  /// This picture has nothing to do with the last one, as when the camera jumps.
  bool cut = false;
  /// For scene_constants<T>() in surface shaders of the program, such as the time and the wind. The renderer keeps them
  /// for one more picture, to find out how far things moved.
  std::span<const std::byte> constants;
  /// Textures and buffers that passes write and surface shaders read.
  std::span<const Use> uses;
  /// Passes of the program within this picture. Those of one stage run in this order.
  std::span<const ScenePass> passes;
  /// Keep a copy of what is solid for light_behind() and depth_behind() in surface shaders of blended materials, such
  /// as water and glass.
  bool refraction = false;
};

} // namespace dazzle
