/**
 * @file    gpu/primitive_expansion.h
 * @brief   Index patterns that draw a Xenos primitive type the host lacks as a
 *          triangle list: triangle fans on WebGPU.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * Kept free of the device and the SDK so it can be tested on its own
 * (tests/reblue-web in the re:Blue Web repository).
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace bd::gpu {

// Triangles the fan expansion index buffer holds: fans of up to
// kFanMaxTriangles + 2 vertices draw whole; longer ones are clamped.
inline constexpr std::uint32_t kFanMaxTriangles = 16384;

// Triangles a fan of vertex_count vertices draws: one per vertex past the
// first two, none for fewer than three.
std::uint32_t FanTriangles(std::uint32_t vertex_count);

// Fills out with the fan pattern {0, k+1, k+2} for each triangle k, so an
// indexed triangle list with the fan's first vertex as base vertex draws the
// fan. out.size() must be a multiple of 3.
void FillFanIndices(std::span<std::uint32_t> out);

} // namespace bd::gpu
