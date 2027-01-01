#include "meshlets.hpp"
#include <algorithm>
#include <cmath>
#include <ranges>

namespace dazzle::detail {

namespace {

/// Smaller levels are drawn whole.
constexpr u32 fewest_meshlets = 16;
/// A meshlet with fewer triangles than this takes any that come next, even if they do not touch it.
constexpr u32 fewest_triangles = 32;
constexpr u32 nowhere = ~0u;

/// Grows meshlets triangle by triangle, always by the neighbour that brings the fewest new vertices.
class Builder {
public:
  Builder(std::span<const Vertex> vertices, std::span<const u32> indices)
      : vertices_(vertices), indices_(indices), first_use_(vertices.size() + 1), slots_(vertices.size(), nowhere),
        used_(indices.size() / 3), seen_(indices.size() / 3)
  {
    for (auto index : indices) {
      ++first_use_[index + 1];
    }
    for (std::size_t i = 1; i < first_use_.size(); ++i) {
      first_use_[i] += first_use_[i - 1];
    }
    uses_.resize(indices.size());
    auto next = first_use_;
    for (u32 i = 0; i < indices.size(); ++i) {
      uses_[next[indices[i]]++] = i / 3;
    }
  }

  /// Take the next meshlet. Afterwards its parts are in vertices and triangles. False once nothing is left.
  bool grow()
  {
    for (auto vertex : vertices) {
      slots_[vertex] = nowhere;
    }
    for (auto triangle : nearby_) {
      seen_[triangle] = false;
    }
    vertices.clear();
    triangles.clear();
    nearby_.clear();
    while (triangles.size() < meshlet_triangle_limit) {
      auto next = best_neighbour();
      if (next == nowhere && triangles.size() < fewest_triangles) {
        while (oldest_ < used_.size() && used_[oldest_]) {
          ++oldest_;
        }
        next = oldest_ < used_.size() ? oldest_ : nowhere;
      }
      if (next == nowhere || vertices.size() + new_vertices(next) > meshlet_vertex_limit) {
        break;
      }
      add(next);
    }
    return !triangles.empty();
  }

  /// Numbers of vertices in the mesh, and three numbers within those for each triangle.
  std::vector<u32> vertices;
  std::vector<std::array<u32, 3>> triangles;

private:
  u32 new_vertices(u32 triangle) const
  {
    u32 count = 0;
    for (u32 i = 0; i < 3; ++i) {
      count += slots_[indices_[triangle * 3 + i]] == nowhere;
    }
    return count;
  }

  u32 best_neighbour()
  {
    std::erase_if(nearby_, [&](u32 triangle) {
      return used_[triangle];
    });
    auto center = sum_ * (1 / std::max(static_cast<f32>(vertices.size()), 1.0f));
    u32 best = nowhere;
    u32 fewest = 4;
    f32 nearest = 0;
    for (auto triangle : nearby_) {
      auto count = new_vertices(triangle);
      if (count > fewest) {
        continue;
      }
      auto apart = middle(triangle) - center;
      auto distance = dot(apart, apart);
      if (count < fewest || distance < nearest) {
        best = triangle;
        fewest = count;
        nearest = distance;
      }
    }
    return best;
  }

  Vec3 middle(u32 triangle) const
  {
    auto place = [&](u32 corner) {
      return vertices_[indices_[triangle * 3 + corner]].position;
    };
    return (place(0) + place(1) + place(2)) * (1.0f / 3);
  }

  void add(u32 triangle)
  {
    if (triangles.empty()) {
      sum_ = {};
    }
    used_[triangle] = true;
    std::array<u32, 3> corners{};
    for (u32 i = 0; i < 3; ++i) {
      auto vertex = indices_[triangle * 3 + i];
      if (slots_[vertex] == nowhere) {
        slots_[vertex] = static_cast<u32>(vertices.size());
        vertices.push_back(vertex);
        sum_ = sum_ + vertices_[vertex].position;
        for (auto j = first_use_[vertex]; j < first_use_[vertex + 1]; ++j) {
          auto other = uses_[j];
          if (!used_[other] && !seen_[other]) {
            seen_[other] = true;
            nearby_.push_back(other);
          }
        }
      }
      corners[i] = slots_[vertex];
    }
    triangles.push_back(corners);
  }

  std::span<const Vertex> vertices_;
  std::span<const u32> indices_;
  /// The triangles around each vertex, and where those of each begin.
  std::vector<u32> first_use_;
  std::vector<u32> uses_;
  /// The number of each vertex within this meshlet.
  std::vector<u32> slots_;
  std::vector<bool> used_;
  std::vector<bool> seen_;
  /// Triangles that touch this meshlet.
  std::vector<u32> nearby_;
  Vec3 sum_;
  u32 oldest_ = 0;
};

GpuMeshlet bounds_of(std::span<const Vertex> vertices, const Builder &builder)
{
  auto place = [&](u32 slot) {
    return vertices[builder.vertices[slot]].position;
  };
  auto low = place(0);
  auto high = low;
  for (u32 i = 0; i < builder.vertices.size(); ++i) {
    auto p = place(i);
    low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
    high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
  }
  GpuMeshlet out{.center = (low + high) * 0.5f};
  for (u32 i = 0; i < builder.vertices.size(); ++i) {
    out.radius = std::max(out.radius, length(place(i) - out.center));
  }
  std::vector<Vec3> normals;
  Vec3 sum;
  for (auto &triangle : builder.triangles) {
    auto normal = cross(place(triangle[1]) - place(triangle[0]), place(triangle[2]) - place(triangle[0]));
    auto size = length(normal);
    if (size > 0) {
      normals.push_back(normal * (1 / size));
      sum = sum + normals.back();
    }
  }
  if (auto size = length(sum); size > 1e-3f) {
    out.axis = sum * (1 / size);
    out.spread = 1;
    for (auto normal : normals) {
      out.spread = std::min(out.spread, dot(normal, out.axis));
    }
    // A cone of half a turn or more never faces away.
    out.spread = out.spread > 0.02f ? out.spread : -1;
  }
  return out;
}

/// A meshlet with its triangles, until all of them are in order.
struct Piece {
  GpuMeshlet meshlet;
  std::vector<u32> indices;
};

/// Put pieces that lie together and face the same way next to each other, so that most of what the GPU leaves out
/// follows each other too.
void order(std::span<Piece> pieces, f32 size)
{
  if (pieces.size() <= 2) {
    return;
  }
  auto key = [size](const Piece &piece, u32 axis) {
    auto center = piece.meshlet.center;
    auto way = piece.meshlet.axis * (size * 0.25f);
    f32 values[] = {center.x, center.y, center.z, way.x, way.y, way.z};
    return values[axis];
  };
  u32 widest = 0;
  f32 width = -1;
  for (u32 axis = 0; axis < 6; ++axis) {
    auto [low, high] = std::ranges::minmax(pieces | std::views::transform([&](const Piece &piece) {
      return key(piece, axis);
    }));
    if (high - low > width) {
      widest = axis;
      width = high - low;
    }
  }
  // Whole groups stay together.
  auto half = (pieces.size() + 1) / 2;
  if (pieces.size() > meshlet_group) {
    half = (half + meshlet_group - 1) / meshlet_group * meshlet_group;
  }
  std::ranges::nth_element(pieces, pieces.begin() + static_cast<std::ptrdiff_t>(half), {}, [&](const Piece &piece) {
    return key(piece, widest);
  });
  order(pieces.first(half), size);
  order(pieces.subspan(half), size);
}

} // namespace

Meshlets build_meshlets(std::span<const Vertex> vertices, std::span<u32> indices, std::span<const MeshLevel> levels)
{
  Meshlets out;
  out.levels.resize(levels.size());
  for (std::size_t i = 0; i < levels.size(); ++i) {
    auto first = levels[i].first_index;
    auto count = levels[i].index_count;
    bool shared = false;
    for (std::size_t j = 0; j < levels.size(); ++j) {
      shared |= i != j && levels[j].first_index < first + count &&
        first < levels[j].first_index + levels[j].index_count;
    }
    if (shared || count <= (fewest_meshlets - 1) * meshlet_triangle_limit * 3) {
      continue;
    }
    auto part = indices.subspan(first, count);
    std::vector<Piece> pieces;
    Builder builder(vertices, part);
    auto low = vertices[part[0]].position;
    auto high = low;
    while (builder.grow()) {
      Piece piece{.meshlet = bounds_of(vertices, builder)};
      for (auto &triangle : builder.triangles) {
        for (auto slot : triangle) {
          piece.indices.push_back(builder.vertices[slot]);
        }
      }
      auto center = piece.meshlet.center;
      low = {std::min(low.x, center.x), std::min(low.y, center.y), std::min(low.z, center.z)};
      high = {std::max(high.x, center.x), std::max(high.y, center.y), std::max(high.z, center.z)};
      pieces.push_back(std::move(piece));
    }
    order(pieces, length(high - low));
    out.levels[i] = {static_cast<u32>(out.all.size()), static_cast<u32>(pieces.size())};
    auto next = first;
    for (auto &piece : pieces) {
      piece.meshlet.first_index = next;
      piece.meshlet.index_count = static_cast<u32>(piece.indices.size());
      std::ranges::copy(piece.indices, indices.begin() + next);
      next += piece.meshlet.index_count;
      out.all.push_back(piece.meshlet);
    }
  }
  return out;
}

} // namespace dazzle::detail
