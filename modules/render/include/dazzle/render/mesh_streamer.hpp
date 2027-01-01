#pragma once

#include <dazzle/render.hpp>
#include <dazzle/workers.hpp>

namespace dazzle {

using StreamedMesh = Handle<struct StreamedMeshTag>;

/// Where versions of meshes come from: files, or anything else.
struct MeshLoader {
  /// Make one version with Renderer::create_mesh(). Runs on a worker, several at once.
  Result<Mesh> (*load)(void *context, Renderer &renderer, u64 name, u32 version) = nullptr;
  void *context = nullptr;
};

struct StreamedMeshDesc {
  /// Tells the loader which mesh it is. Dazzle does not look at it.
  u64 name = 0;
  /// How far each version strays from the finest one in the units of the mesh, from fine to coarse. The last version
  /// always stays in memory.
  std::vector<f32> errors;
};

struct MeshStreamerOptions {
  /// Video memory for all versions together. Only the coarsest ones may exceed it, and for a moment a version that loads
  /// for the first time, because its size is a guess until then.
  u64 budget = 512ull << 20;
  /// Versions that load at once.
  u32 in_flight = 4;
  /// Keep a version for at least so many updates after it was last wanted.
  u32 patience = 60;
  /// Without them, update() loads one version itself, which blocks.
  Workers workers;
};

struct MeshStreamerStats {
  u32 meshes = 0;
  u32 loading = 0;
  /// Meshes that are coarser than they should be.
  u32 waiting = 0;
  /// Versions that could not be loaded. They are not tried again.
  u32 failed = 0;
  u64 used = 0;
};

/// Keeps the versions of many meshes in video memory that the program needs now, within a budget. For worlds that do
/// not fit there as a whole: MeshDesc::levels alone are simpler, but always take all of their memory.
///
/// add(), remove(), want() and mesh() may be called on any thread. Call update() once for each frame. The Renderer must
/// stay where it is and outlive it.
class MeshStreamer {
public:
  MeshStreamer(Renderer &renderer, const MeshLoader &loader, const MeshStreamerOptions &options = {});
  /// Waits for what is loading, and destroys all meshes.
  ~MeshStreamer();
  MeshStreamer(MeshStreamer &&) noexcept;
  MeshStreamer &operator=(MeshStreamer &&) noexcept;

  /// Load the coarsest version, which blocks.
  Result<StreamedMesh> add(const StreamedMeshDesc &desc);
  void remove(StreamedMesh mesh);

  /// Say how far a mesh may stray from the truth in its own units: pixel_size() divided by the scale of the instance.
  /// The smallest number between two updates counts.
  void want(StreamedMesh mesh, f32 error);
  /// The best version for that right now. Scenes may name it until the fourth update() from now.
  Mesh mesh(StreamedMesh mesh) const;

  /// Start to load what is wanted, and drop what was not wanted for longest if there is no room.
  void update();

  MeshStreamerStats stats() const;

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

/// What one pixel covers at a distance from a camera, in metres, in a picture with so many rows.
f32 pixel_size(const Camera &camera, f32 distance, u32 height) noexcept;

} // namespace dazzle
