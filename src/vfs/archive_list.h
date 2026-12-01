/**
 * @file    vfs/archive_list.h
 * @brief   The archive list a browser deployment's pack index ends with.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * A deployment index (scripts/make-browser-pack-index.py in re:Blue Web) names
 * archives by their place in the list it was made from, and ends with that
 * list: magic "BDPKARC1", u32 count, then per archive u64 size, u32 path
 * length and the path relative to the game folder (little-endian). Kept free
 * of the SDK so it can be tested on its own.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace bd::vfs {

inline constexpr char kArchiveListMagic[8] = {'B', 'D', 'P', 'K',
                                              'A', 'R', 'C', '1'};
inline constexpr uint32_t kMaxArchivePathBytes = 1024;

// Matches the list against the archives found here, by normalized path
// (normalize: a path to its lookup key) and size, each found archive used
// once: remap[i] is the found position of the list's archive i. False on any
// difference (count, a path not found or found twice, a size, a malformed or
// trailing byte).
bool MatchArchiveList(std::span<const uint8_t> list,
                      const std::vector<std::string> &found_keys,
                      const std::vector<uint64_t> &found_sizes,
                      const std::function<std::string(std::string_view)> &normalize,
                      std::vector<uint32_t> &remap);

} // namespace bd::vfs
