/**
 * @file    gpu/constant_groups.h
 * @brief   Comparing a shader constant block with the one last bound, by the groups that changed.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * Kept free of the device and the SDK so it can be tested on its own
 * (tests/reblue-web in the re:Blue Web repository).
 */
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace bd::gpu {

// A constant block's 256 registers of 16 bytes, in groups of 4 registers. The engine flags the groups it
// writes in a 64-bit mask, group 0 (c0 to c3) in the top bit.
inline constexpr std::size_t kConstantGroupBytes = 4 * 16;
inline constexpr std::size_t kConstantGroupCount = 64;

constexpr std::uint64_t ConstantGroupBit(std::size_t group) { return 1ull << (63 - group); }

// A few bytes of a block set to fixed values (re:Blue pins c50.xy of the blur pixel shader): the block
// compared is the one these bytes are written over. length 0, or a null bytes, is no patch.
struct ConstantPatch {
  std::size_t offset = 0;
  std::size_t length = 0;
  const void *bytes = nullptr;
};

// Whether block (a constant block, with patch written over it) equals bound in every group set in
// groups. When bound equalled the block before the groups changed, that is whether the two are still
// equal: a draw's constants compared by the few groups the engine wrote rather than all 4 KB (the
// whole compare was 10% of the render thread's time in a frame of 2,800 draws, 2026-12-03). A patch
// must lie inside one group.
inline bool ConstantGroupsEqual(const std::uint8_t *bound, const std::uint8_t *block, std::uint64_t groups,
                                const ConstantPatch &patch = {}) {
  const bool patched = (patch.length > 0) && (patch.bytes != nullptr);
  const std::size_t patch_group = patch.offset / kConstantGroupBytes;
  while (groups != 0) {
    const std::size_t group = static_cast<std::size_t>(std::countl_zero(groups));
    groups &= ~ConstantGroupBit(group);
    const std::size_t at = group * kConstantGroupBytes;
    if (patched && (group == patch_group)) {
      std::uint8_t expected[kConstantGroupBytes];
      std::memcpy(expected, block + at, kConstantGroupBytes);
      std::memcpy(expected + (patch.offset - at), patch.bytes, patch.length);
      if (std::memcmp(bound + at, expected, kConstantGroupBytes) != 0)
        return false;
    } else if (std::memcmp(bound + at, block + at, kConstantGroupBytes) != 0) {
      return false;
    }
  }
  return true;
}

// Copies the groups set in groups from block to bound, patch written over its group as in
// ConstantGroupsEqual: when bound equalled the block before those groups changed, bound equals it again
// after, without copying all 4 KB (an upload's copy into the block kept as bound, twice for a pixel
// block, was most of the render thread's memory copies, 2026-12-05).
inline void CopyConstantGroups(std::uint8_t *bound, const std::uint8_t *block, std::uint64_t groups,
                               const ConstantPatch &patch = {}) {
  const bool patched = (patch.length > 0) && (patch.bytes != nullptr);
  const std::size_t patch_group = patch.offset / kConstantGroupBytes;
  while (groups != 0) {
    const std::size_t group = static_cast<std::size_t>(std::countl_zero(groups));
    groups &= ~ConstantGroupBit(group);
    const std::size_t at = group * kConstantGroupBytes;
    std::memcpy(bound + at, block + at, kConstantGroupBytes);
    if (patched && (group == patch_group))
      std::memcpy(bound + patch.offset, patch.bytes, patch.length);
  }
}

}  // namespace bd::gpu
