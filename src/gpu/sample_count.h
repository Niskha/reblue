/**
 * @file    gpu/sample_count.h
 * @brief   The MSAA sample count a bd.msaa request gets on a device.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * Kept free of the device and the SDK so it can be tested on its own
 * (tests/reblue-web in the re:Blue Web repository).
 */
#pragma once

#include <cstdint>

namespace bd::gpu {

// supported is a mask of the counts the device draws with (bit n set for
// 2^n samples: 0x1 one, 0x2 two, 0x4 four, 0x8 eight). A request of 0 or 1 is
// off. Otherwise the count asked for when the device has it, else the highest
// count below it, else the lowest above it: WebGPU guarantees only 1x and 4x,
// so 2x and 8x (the Ultra preset) both get 4x there instead of falling to none.
// Returns 1 when nothing above one sample is supported.
constexpr std::uint32_t NearestSampleCount(std::uint32_t supported,
                                           std::int32_t requested) {
  if (requested <= 1)
    return 1;
  std::uint32_t want = 1;
  while (want < 8 && want < static_cast<std::uint32_t>(requested))
    want <<= 1;
  for (std::uint32_t count = want; count > 1; count >>= 1)
    if (supported & count)
      return count;
  for (std::uint32_t count = want << 1; count <= 8; count <<= 1)
    if (supported & count)
      return count;
  return 1;
}

// Whether a menu choice of `samples` is drawn as asked on this device, rather
// than as the nearest count it has.
constexpr bool SampleCountExact(std::uint32_t supported, std::int32_t samples) {
  return samples <= 1 || NearestSampleCount(supported, samples) ==
                             static_cast<std::uint32_t>(samples);
}

} // namespace bd::gpu
