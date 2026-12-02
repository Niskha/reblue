/**
 * @file    platform/block_hashes.cpp
 * @brief   Integrity checks for game files read in pieces: SHA-256 per 64 KiB block.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "platform/block_hashes.h"

#include <algorithm>
#include <cstring>
#include <limits>

#include <picosha2.h>

namespace bd::platform {

bool ParseHexDigest(std::string_view hex, Digest& out) {
  if (hex.size() != 2 * kDigestBytes) {
    return false;
  }
  auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    return -1;
  };
  for (size_t i = 0; i < kDigestBytes; ++i) {
    const int high = nibble(hex[2 * i]);
    const int low = nibble(hex[2 * i + 1]);
    if (high < 0 || low < 0) {
      return false;
    }
    out[i] = static_cast<uint8_t>(high << 4 | low);
  }
  return true;
}

uint64_t HashBlockCount(uint64_t file_size) {
  return file_size / kHashBlockBytes + (file_size % kHashBlockBytes != 0 ? 1 : 0);
}

Digest DigestOf(const uint8_t* data, size_t size) {
  Digest digest{};
  picosha2::hash256(data, data + size, digest.begin(), digest.end());
  return digest;
}

std::vector<uint8_t> MakeBlockList(const uint8_t* data, size_t size) {
  std::vector<uint8_t> list;
  list.reserve(static_cast<size_t>(HashBlockCount(size)) * kDigestBytes);
  for (size_t start = 0; start < size; start += kHashBlockBytes) {
    const size_t length = static_cast<size_t>(std::min<uint64_t>(kHashBlockBytes, size - start));
    const Digest digest = DigestOf(data + start, length);
    list.insert(list.end(), digest.begin(), digest.end());
  }
  return list;
}

BlockRange AlignToBlocks(uint64_t offset, uint64_t length, uint64_t file_size) {
  // offset + length <= file_size, so neither sum overflows.
  const uint64_t end = offset + length;
  const uint64_t aligned_end = end % kHashBlockBytes == 0 ? end : end - end % kHashBlockBytes + kHashBlockBytes;
  return {offset - offset % kHashBlockBytes, std::min(aligned_end, file_size)};
}

bool BlockHashes::Assign(std::vector<uint8_t> list, uint64_t file_size, const Digest& root) {
  const uint64_t count = HashBlockCount(file_size);
  if (count > std::numeric_limits<size_t>::max() / kDigestBytes || list.size() != count * kDigestBytes ||
      DigestOf(list.data(), list.size()) != root) {
    return false;
  }
  list_ = std::move(list);
  file_size_ = file_size;
  return true;
}

bool BlockHashes::Check(uint64_t start, const uint8_t* data, size_t length, uint64_t* bad_block) const {
  if (start % kHashBlockBytes != 0 || start > file_size_ || length > file_size_ - start) {
    return false;
  }
  const uint64_t end = start + length;
  if (end % kHashBlockBytes != 0 && end != file_size_) {
    return false;
  }
  for (uint64_t position = start; position < end; position += kHashBlockBytes) {
    const uint64_t block = position / kHashBlockBytes;
    const size_t block_length = static_cast<size_t>(std::min<uint64_t>(kHashBlockBytes, end - position));
    const Digest digest = DigestOf(data + (position - start), block_length);
    if (std::memcmp(digest.data(), list_.data() + block * kDigestBytes, kDigestBytes) != 0) {
      if (bad_block != nullptr) {
        *bad_block = block;
      }
      return false;
    }
  }
  return true;
}

bool BlockHashes::Read(uint64_t offset, size_t length, uint8_t* out, const RangeFetchFn& fetch,
                       uint64_t* bad_block) const {
  if (offset > file_size_ || length > file_size_ - offset) {
    return false;
  }
  if (length == 0) {
    return true;
  }
  const BlockRange range = AlignToBlocks(offset, length, file_size_);
  if (range.start == offset && range.end == offset + length) {
    // Already whole blocks: fetched straight into out.
    return fetch(offset, length, out) && Check(offset, out, length, bad_block);
  }
  std::vector<uint8_t> blocks(static_cast<size_t>(range.end - range.start));
  if (!fetch(range.start, blocks.size(), blocks.data()) || !Check(range.start, blocks.data(), blocks.size(), bad_block)) {
    return false;
  }
  std::memcpy(out, blocks.data() + (offset - range.start), length);
  return true;
}

}  // namespace bd::platform
