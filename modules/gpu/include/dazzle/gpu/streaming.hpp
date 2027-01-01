#pragma once

#include <dazzle/gpu/pipeline.hpp>

namespace dazzle {

/// How a sparse texture is cut into tiles of 64 KB.
struct SparseLayout {
  /// Texels along the sides of a tile.
  u32 tile_width = 0;
  u32 tile_height = 0;
  u32 tile_depth = 0;
  /// Levels from the first on that are made of whole tiles. The smaller ones share a few tiles and always have memory.
  u32 tiled_mips = 0;
};

/// A box of tiles in one level of one layer, counted in tiles.
struct TileRegion {
  u32 mip = 0;
  u32 layer = 0;
  u32 x = 0;
  u32 y = 0;
  u32 z = 0;
  u32 width = 1;
  u32 height = 1;
  u32 depth = 1;
};

/// Shaders that start each other on the GPU. Needs Capabilities::work_graphs.
using WorkGraph = Handle<struct WorkGraphTag>;

struct WorkGraphDesc {
  /// From an entry that ends in RT, compiled with MODEL 6_8.
  Shader library;
  std::string name;
};

} // namespace dazzle
