/**
 * @file    platform/block_hashes.h
 * @brief   Integrity checks for game files read in pieces: SHA-256 per 64 KiB block.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
//
// The browser build reads small ranges of large archives, so a hash of a whole file can't check a
// read. Instead a file is hashed in kHashBlockBytes blocks (the last one shorter): its block list is
// the blocks' SHA-256 digests one after another, and its root is the SHA-256 of that list. The
// manifest gives the root; the list is fetched beside the file and checked against it; every read is
// widened to whole blocks, each checked against the list before any byte is used. Kept free of
// Emscripten so it can be tested natively (tests/reblue-web in the re:Blue Web repository).
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

namespace bd::platform {

inline constexpr uint64_t kHashBlockBytes = 64 * 1024;
inline constexpr size_t kDigestBytes = 32;

using Digest = std::array<uint8_t, kDigestBytes>;

// 64 lower-case hex digits into out; false for anything else.
bool ParseHexDigest(std::string_view hex, Digest& out);

// Blocks in a file of file_size bytes: none for an empty file.
uint64_t HashBlockCount(uint64_t file_size);

// The block list of data (a whole file), and its root: for making fixtures and checking servers.
std::vector<uint8_t> MakeBlockList(const uint8_t* data, size_t size);
Digest DigestOf(const uint8_t* data, size_t size);

// [start, end) widened from [offset, offset + length) to whole blocks of a file of file_size bytes;
// the range must lie inside the file.
struct BlockRange {
  uint64_t start = 0;
  uint64_t end = 0;
};
BlockRange AlignToBlocks(uint64_t offset, uint64_t length, uint64_t file_size);

// Fills out with bytes [offset, offset + length) of the file, false on failure.
using RangeFetchFn = std::function<bool(uint64_t offset, size_t length, uint8_t* out)>;

// A file's block list, once checked against its root.
class BlockHashes {
 public:
  // Takes list if it holds exactly HashBlockCount(file_size) digests and hashes to root; false (and
  // nothing kept) otherwise.
  bool Assign(std::vector<uint8_t> list, uint64_t file_size, const Digest& root);

  bool empty() const { return list_.empty(); }

  // Whether data, bytes [start, start + length) of the file, matches the list: start on a block
  // boundary and the range ending on one or at the end of the file. bad_block, if given, receives the
  // first block that doesn't match.
  bool Check(uint64_t start, const uint8_t* data, size_t length, uint64_t* bad_block = nullptr) const;

  // Bytes [offset, offset + length) into out, fetched as whole blocks (one fetch) and checked. False
  // if the range leaves the file, the fetch fails or a block doesn't match; out is then undefined.
  bool Read(uint64_t offset, size_t length, uint8_t* out, const RangeFetchFn& fetch,
            uint64_t* bad_block = nullptr) const;

 private:
  std::vector<uint8_t> list_;
  uint64_t file_size_ = 0;
};

}  // namespace bd::platform
