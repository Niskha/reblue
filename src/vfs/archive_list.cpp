/**
 * @file    vfs/archive_list.cpp
 * @brief   The archive list a browser deployment's pack index ends with.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "vfs/archive_list.h"

#include <cstring>
#include <unordered_map>

namespace bd::vfs {

bool MatchArchiveList(std::span<const uint8_t> list,
                      const std::vector<std::string> &found_keys,
                      const std::vector<uint64_t> &found_sizes,
                      const std::function<std::string(std::string_view)> &normalize,
                      std::vector<uint32_t> &remap) {
  if (found_keys.size() != found_sizes.size())
    return false;
  size_t at = 0;
  const auto take = [&](void *out, size_t bytes) {
    if (list.size() - at < bytes)
      return false;
    std::memcpy(out, list.data() + at, bytes);
    at += bytes;
    return true;
  };
  char magic[sizeof(kArchiveListMagic)];
  uint32_t count = 0;
  if (!take(magic, sizeof(magic)) ||
      std::memcmp(magic, kArchiveListMagic, sizeof(magic)) != 0 ||
      !take(&count, sizeof(count)) || count != found_keys.size())
    return false;

  std::unordered_map<std::string_view, uint32_t> found;
  found.reserve(found_keys.size());
  for (uint32_t i = 0; i < found_keys.size(); ++i)
    found.emplace(found_keys[i], i);

  std::vector<bool> used(found_keys.size(), false);
  remap.assign(count, 0);
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t size = 0;
    uint32_t length = 0;
    if (!take(&size, sizeof(size)) || !take(&length, sizeof(length)) ||
        length == 0 || length > kMaxArchivePathBytes ||
        list.size() - at < length)
      return false;
    const std::string key = normalize(std::string_view(
        reinterpret_cast<const char *>(list.data()) + at, length));
    at += length;
    const auto it = found.find(key);
    if (it == found.end() || used[it->second] ||
        found_sizes[it->second] != size)
      return false;
    used[it->second] = true;
    remap[i] = it->second;
  }
  return at == list.size();
}

} // namespace bd::vfs
