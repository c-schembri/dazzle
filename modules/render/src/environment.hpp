#pragma once

#include <dazzle/render/scene.hpp>

namespace dazzle::detail {

/// The light of a picture of the whole world on surfaces that face any way, as nine waves over the sphere. The
/// cosine of the surface is part of it, and even light of 1 gives 1.
std::array<std::array<f32, 4>, 9> environment_waves(std::span<const Vec3> pixels, u32 width, u32 height);

} // namespace dazzle::detail
