/**
 * @file    gpu/vertex_input_format.cpp
 * @brief   The host vertex format each backend binds a guest declaration
 *          element as.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "gpu/vertex_input_format.h"

namespace bd::gpu {

plume::RenderFormat ConvertDeclType(D3DDeclType type) {
  switch (type) {
  case D3DDeclType::kFloat1:
    return plume::RenderFormat::R32_FLOAT;
  case D3DDeclType::kFloat2:
    return plume::RenderFormat::R32G32_FLOAT;
  case D3DDeclType::kFloat3:
    return plume::RenderFormat::R32G32B32_FLOAT;
  case D3DDeclType::kFloat4:
    return plume::RenderFormat::R32G32B32A32_FLOAT;
  case D3DDeclType::kD3DColor:
    return plume::RenderFormat::B8G8R8A8_UNORM;
  case D3DDeclType::kUByte4:
  case D3DDeclType::kUByte4Alt:
    return plume::RenderFormat::R8G8B8A8_UINT;
  case D3DDeclType::kShort2:
    return plume::RenderFormat::R16G16_SINT;
  // SHORT4 (non-normalized) binds as SNORM, not SINT: the recompiled BD
  // shaders declare every SHORT4 input as float4, and an integer class IA
  // format against a float class shader input is a D3D12 contract violation.
  case D3DDeclType::kShort4:
    return plume::RenderFormat::R16G16B16A16_SNORM;
  case D3DDeclType::kUByte4N:
  case D3DDeclType::kUByte4NAlt:
    return plume::RenderFormat::R8G8B8A8_UNORM;
  case D3DDeclType::kShort2N:
    return plume::RenderFormat::R16G16_SNORM;
  case D3DDeclType::kShort4N:
    return plume::RenderFormat::R16G16B16A16_SNORM;
  case D3DDeclType::kUShort2N:
    return plume::RenderFormat::R16G16_UNORM;
  case D3DDeclType::kUShort4N:
    return plume::RenderFormat::R16G16B16A16_UNORM;
  case D3DDeclType::kUInt1:
    return plume::RenderFormat::R32_UINT;
  case D3DDeclType::kDec3NAlt:
  case D3DDeclType::kDec3NAlt2:
    return plume::RenderFormat::R32_UINT;
  case D3DDeclType::kFloat16_2:
    return plume::RenderFormat::R16G16_FLOAT;
  case D3DDeclType::kFloat16_4:
    return plume::RenderFormat::R16G16B16A16_FLOAT;
  default:
    return plume::RenderFormat::UNKNOWN;
  }
}

VertexInputFormat ResolveVertexInputFormat(D3DDeclType type, D3DDeclUsage usage,
                                           VertexInputBackend backend) {
  // MoltenVK is a Vulkan backend too.
  const bool vulkan = backend == VertexInputBackend::kVulkan ||
                      backend == VertexInputBackend::kMoltenVK;
  const bool mvk = backend == VertexInputBackend::kMoltenVK;
  const bool webgpu = backend == VertexInputBackend::kWebGPU;
  VertexInputFormat result{ConvertDeclType(type), false};

  // MoltenVK forces an integer-typed shader input only for the unsigned
  // 8/16-bit classes (rdar://45922847). Signed 16-bit escapes that, so plain
  // SINT survives against XenosRecomp's float4 input and Metal does the
  // non-normalized int->float conversion itself. UByte4/UByte4Alt has no such
  // dodge: check Graine25 if that class ever renders wrong.
  if (mvk && usage != D3DDeclUsage::kBlendIndices) {
    if (type == D3DDeclType::kShort2)
      result.format = plume::RenderFormat::R16G16_SINT;
    else if (type == D3DDeclType::kShort4)
      result.format = plume::RenderFormat::R16G16B16A16_SINT;
  }

  switch (usage) {
  // The tangent basis decodes identically for all three semantics. The shader
  // inputs are float4 and 32-bit attribute fetches are raw bit copies in
  // either numeric class, but Vulkan validates the class against the shader
  // input (VUID 08733) and WebGPU refuses the pipeline, so bind FLOAT3/DEC3N
  // as float there. D3D12 keeps UINT. DEC3N's one 32-bit lane is decoded by
  // the kSpecConstantR11G11B10Normal branch in tfetchR11G11B10.
  case D3DDeclUsage::kNormal:
  case D3DDeclUsage::kTangent:
  case D3DDeclUsage::kBinormal:
    if (type == D3DDeclType::kFloat3) {
      result.format = vulkan || webgpu ? plume::RenderFormat::R32G32B32_FLOAT
                                       : plume::RenderFormat::R32G32B32_UINT;
    } else if ((type == D3DDeclType::kDec3NAlt ||
                type == D3DDeclType::kDec3NAlt2) &&
               (vulkan || webgpu)) {
      result.format = plume::RenderFormat::R32_FLOAT;
    }
    break;
  // Metal and Vulkan SSCALED convert raw signed 16-bit to float in the fetch,
  // so neither needs shader-side recovery. D3D12 keeps UINT plus shader-side
  // sign extension. WebGPU has no SSCALED and refuses an integer format at a
  // float input, so it binds SNORM and the shader scales it back by 32767
  // (sintTexcoord() under __WEBGPU__).
  case D3DDeclUsage::kTexCoord:
    if (type == D3DDeclType::kShort2) {
      if (webgpu) {
        result = {plume::RenderFormat::R16G16_SNORM, true};
      } else if (vulkan && !mvk) {
        result.format = plume::RenderFormat::R16G16_SSCALED;
      } else if (!mvk) {
        result = {plume::RenderFormat::R16G16_UINT, true};
      }
    } else if (type == D3DDeclType::kShort4) {
      if (webgpu) {
        result = {plume::RenderFormat::R16G16B16A16_SNORM, true};
      } else if (vulkan && !mvk) {
        result.format = plume::RenderFormat::R16G16B16A16_SSCALED;
      } else if (!mvk) {
        result = {plume::RenderFormat::R16G16B16A16_UINT, true};
      }
    }
    break;
  default:
    break;
  }
  return result;
}

} // namespace bd::gpu
