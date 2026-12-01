/**
 * @file    gpu/vertex_input_format.h
 * @brief   The host vertex format each backend binds a guest declaration
 *          element as.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * Kept free of the device and the SDK so it can be tested on its own
 * (tests/reblue-web in the re:Blue Web repository). The recompiled shaders
 * declare every vertex input float4 except BLENDINDICES (uint4), and Vulkan
 * and WebGPU check a format's numeric class against its input.
 */
#pragma once

#include <plume_render_interface_types.h>

#include "gpu/d3d_decl.h"

namespace bd::gpu {

enum class VertexInputBackend { kD3D12, kVulkan, kMoltenVK, kWebGPU };

struct VertexInputFormat {
  plume::RenderFormat format = plume::RenderFormat::UNKNOWN;
  // A signed 16-bit TEXCOORD the shader recovers in sintTexcoord(): sign
  // extension of raw bits on D3D12, a 32767 scale of SNORM on WebGPU.
  bool sintTexcoord = false;
};

// X360 D3DDECLTYPE dword -> plume vertex format, before any backend's
// adjustment.
plume::RenderFormat ConvertDeclType(D3DDeclType type);

VertexInputFormat ResolveVertexInputFormat(D3DDeclType type, D3DDeclUsage usage,
                                           VertexInputBackend backend);

} // namespace bd::gpu
