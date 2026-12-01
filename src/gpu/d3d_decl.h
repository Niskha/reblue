/**
 * @file    gpu/d3d_decl.h
 * @brief   The guest's vertex declaration enums.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * Apart from gpu/format.h, which needs the SDK, so that gpu/vertex_input_format
 * can be tested on its own.
 */
#pragma once

#include <cstdint>

namespace bd::gpu {

// D3DDECLUSAGE mirrors the X360 enum (mapped 1:1 to D3D9). Shared by
// ConvertDeclUsage and CreateVertexDeclaration.
// Sized to the one-byte GuestVertexElement::usage field it is read from.
enum class D3DDeclUsage : std::uint8_t {
  kPosition = 0,
  kBlendWeight = 1,
  kBlendIndices = 2,
  kNormal = 3,
  kPSize = 4,
  kTexCoord = 5,
  kTangent = 6,
  kBinormal = 7,
  kTessFactor = 8,
  kPositionT = 9,
  kColor = 10,
  kFog = 11,
  kDepth = 12,
  kSample = 13,
};

// D3DDECLTYPE holds the X360 D3DDECLTYPE values, not the desktop D3D9 enum.
// Shared by ConvertDeclType and CreateVertexDeclaration.
enum class D3DDeclType : std::uint32_t {
  kFloat1 = 0x2C83A4,
  kFloat2 = 0x2C23A5,
  kFloat3 = 0x2A23B9,
  kFloat4 = 0x1A23A6,
  kD3DColor = 0x182886,
  kUByte4 = 0x1A2286,
  kUByte4Alt = 0x1A2386,
  kShort2 = 0x2C2359,
  kShort4 = 0x1A235A,
  kUByte4N = 0x1A2086,
  kUByte4NAlt = 0x1A2186,
  kShort2N = 0x2C2159,
  kShort4N = 0x1A215A,
  kUShort2N = 0x2C2059,
  kUShort4N = 0x1A205A,
  kUInt1 = 0x2C82A1,
  kUDec3 = 0x2A2287,
  kDec3N = 0x2A2187,
  kDec3NAlt = 0x2A2190,
  kDec3NAlt2 = 0x2A2390,
  kFloat16_2 = 0x2C235F,
  kFloat16_4 = 0x1A2360,
  kUnused = 0xFFFFFFFF,
};

} // namespace bd::gpu
