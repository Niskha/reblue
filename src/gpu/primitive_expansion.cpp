/**
 * @file    gpu/primitive_expansion.cpp
 * @brief   Index patterns for Xenos primitive types the host lacks.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "gpu/primitive_expansion.h"

namespace bd::gpu {

std::uint32_t FanTriangles(std::uint32_t vertex_count) {
  return vertex_count < 3 ? 0 : vertex_count - 2;
}

// D3D9's fan: triangle k is vertices 0, k+1, k+2. The winding stays the fan's,
// so culling sees the same front faces as a native fan.
void FillFanIndices(std::span<std::uint32_t> out) {
  for (std::size_t k = 0; k + 3 <= out.size(); k += 3) {
    const auto triangle = static_cast<std::uint32_t>(k / 3);
    out[k + 0] = 0;
    out[k + 1] = triangle + 1;
    out[k + 2] = triangle + 2;
  }
}

} // namespace bd::gpu
