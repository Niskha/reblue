/**
 * @file    platform/block_fetch.h
 * @brief   Game files read in fixed 1 MiB blocks, each fetched at a URL of its own.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
//
// A hashed game file (one whose manifest line gives its root) is read in kFetchBlockBytes blocks:
// block i is bytes [i * kFetchBlockBytes, ...), the last one shorter. A read fetches the blocks it
// covers that aren't cached, as runs of up to kMaxRunBlocks consecutive blocks, one request a run at
// <file URL>&b=<first>&n=<count>. Every URL names the same bytes for every player, so a CDN caches
// them whole; a range request on a cache miss could make it fetch the whole file first
// (docs/experiments/cdn-delivery.md in the re:Blue Web repository). Fetched runs are checked against
// the file's block hashes (platform/block_hashes.h) before any byte is used or cached. Kept free of
// Emscripten so it can be tested natively.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <span>
#include <vector>

#include "platform/block_hashes.h"

namespace bd::platform {

// A multiple of kHashBlockBytes, so a block's bytes are whole hash blocks.
inline constexpr uint64_t kFetchBlockBytes = uint64_t{1} << 20;
inline constexpr uint64_t kMaxRunBlocks = 8;
static_assert(kFetchBlockBytes % kHashBlockBytes == 0);

struct BlockRun {
  uint64_t first = 0;
  uint64_t count = 0;
};

// Bytes in the run of a file of file_size bytes (its last block may be short); 0 if it starts past
// the end.
uint64_t BlockRunBytes(const BlockRun& run, uint64_t file_size);

// The runs to fetch for bytes [offset, offset + length) of a file of file_size bytes (the range must
// lie inside the file and not be empty): the blocks it covers that cached(index) says aren't held,
// grouped into runs of consecutive blocks of at most kMaxRunBlocks, in order.
std::vector<BlockRun> PlanBlockRuns(uint64_t offset, uint64_t length, uint64_t file_size,
                                    const std::function<bool(uint64_t index)>& cached);

// Checked blocks kept in memory, the least recently used dropped first. Thread-safe.
class BlockCache {
 public:
  using Block = std::shared_ptr<const std::vector<uint8_t>>;

  explicit BlockCache(uint64_t capacity_bytes) : capacity_(capacity_bytes) {}

  // Block index of file file_id, or null.
  Block Find(uint64_t file_id, uint64_t index);
  void Put(uint64_t file_id, uint64_t index, Block block);
  uint64_t bytes() const;
  uint64_t capacity() const { return capacity_; }

 private:
  struct Entry {
    uint64_t file_id;
    uint64_t index;
    Block block;
  };
  const uint64_t capacity_;
  mutable std::mutex mutex_;
  std::list<Entry> entries_;  // most recently used first
  uint64_t bytes_ = 0;
};

// Where a fetched run's bytes go: pieces filled in order, the run's first bytes into the first. A
// read has the blocks it covers whole fetched straight into its output and only the others (its
// first and last, when it covers part of them) into buffers of their own, so a large read isn't
// held in memory twice on its way to the game.
struct FetchPiece {
  uint8_t* data = nullptr;
  size_t length = 0;
};

// Bytes in the pieces together.
inline size_t PiecesBytes(std::span<const FetchPiece> pieces) {
  size_t total = 0;
  for (const FetchPiece& piece : pieces) {
    total += piece.length;
  }
  return total;
}

// bytes [0, length) into the pieces, in order; false, with nothing copied, unless length is exactly
// their total.
inline bool CopyIntoPieces(std::span<const FetchPiece> pieces, const uint8_t* bytes, size_t length) {
  if (length != PiecesBytes(pieces)) {
    return false;
  }
  size_t at = 0;
  for (const FetchPiece& piece : pieces) {
    std::memcpy(piece.data, bytes + at, piece.length);
    at += piece.length;
  }
  return true;
}

// Fills the pieces with the run's bytes (BlockRunBytes of them: PiecesBytes of the pieces), false on
// failure.
using BlockRunFetchFn = std::function<bool(const BlockRun& run, std::span<const FetchPiece> pieces)>;

// A read no larger than this share of the cache keeps the blocks it covers whole in it too (a copy);
// a larger one would push out the blocks other reads are near for blocks the game has just been
// given whole, and copy them all. The blocks a read covers in part are always kept.
inline constexpr uint64_t kCacheWholeBlocksDivisor = 4;

// Bytes [offset, offset + length) of file file_id (file_size bytes, block hashes hashes) into out:
// cached blocks as they are, the others fetched in runs and checked. Blocks the read covers whole
// are fetched into out and checked there; the others into buffers of their own. With a cache, the
// blocks covered in part are kept in it, and those covered whole too when the read is no larger
// than the cache's capacity / kCacheWholeBlocksDivisor; without one (streams, read once), nothing is
// kept. False if the range leaves the file, a fetch fails or a run doesn't match its hashes
// (bad_block, if given, then names the first bad hash block); nothing from a failed run is cached,
// and out's contents are then unspecified (it may hold the bytes of a run that failed its check).
bool ReadThroughBlocks(uint64_t file_id, uint64_t file_size, const BlockHashes& hashes, BlockCache* cache,
                       uint64_t offset, size_t length, uint8_t* out, const BlockRunFetchFn& fetch,
                       uint64_t* bad_block = nullptr);

}  // namespace bd::platform
