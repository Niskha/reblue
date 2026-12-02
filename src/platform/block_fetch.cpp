/**
 * @file    platform/block_fetch.cpp
 * @brief   Game files read in fixed 1 MiB blocks, each fetched at a URL of its own.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "platform/block_fetch.h"

#include <algorithm>
#include <cstring>

namespace bd::platform {

uint64_t BlockRunBytes(const BlockRun& run, uint64_t file_size) {
  const uint64_t blocks_in_file = file_size / kFetchBlockBytes + (file_size % kFetchBlockBytes != 0 ? 1 : 0);
  if (run.first >= blocks_in_file) {
    return 0;
  }
  // run.first < blocks_in_file, so neither product overflows and start < file_size.
  const uint64_t left = file_size - run.first * kFetchBlockBytes;
  return run.count > left / kFetchBlockBytes ? left : run.count * kFetchBlockBytes;
}

std::vector<BlockRun> PlanBlockRuns(uint64_t offset, uint64_t length, uint64_t file_size,
                                    const std::function<bool(uint64_t index)>& cached) {
  std::vector<BlockRun> runs;
  if (length == 0 || offset > file_size || length > file_size - offset) {
    return runs;
  }
  const uint64_t first = offset / kFetchBlockBytes;
  const uint64_t last = (offset + length - 1) / kFetchBlockBytes;
  for (uint64_t index = first; index <= last; ++index) {
    if (cached(index)) {
      continue;
    }
    if (!runs.empty() && runs.back().first + runs.back().count == index && runs.back().count < kMaxRunBlocks) {
      ++runs.back().count;
    } else {
      runs.push_back({index, 1});
    }
  }
  return runs;
}

BlockCache::Block BlockCache::Find(uint64_t file_id, uint64_t index) {
  std::lock_guard lock(mutex_);
  for (auto it = entries_.begin(); it != entries_.end(); ++it) {
    if (it->file_id == file_id && it->index == index) {
      entries_.splice(entries_.begin(), entries_, it);
      return entries_.front().block;
    }
  }
  return nullptr;
}

void BlockCache::Put(uint64_t file_id, uint64_t index, Block block) {
  if (!block) {
    return;
  }
  std::lock_guard lock(mutex_);
  for (auto it = entries_.begin(); it != entries_.end(); ++it) {
    if (it->file_id == file_id && it->index == index) {
      bytes_ -= it->block->size();
      entries_.erase(it);
      break;
    }
  }
  bytes_ += block->size();
  entries_.push_front({file_id, index, std::move(block)});
  // The newest block stays even if it alone exceeds the capacity.
  while (bytes_ > capacity_ && entries_.size() > 1) {
    bytes_ -= entries_.back().block->size();
    entries_.pop_back();
  }
}

uint64_t BlockCache::bytes() const {
  std::lock_guard lock(mutex_);
  return bytes_;
}

bool ReadThroughBlocks(uint64_t file_id, uint64_t file_size, const BlockHashes& hashes, BlockCache* cache,
                       uint64_t offset, size_t length, uint8_t* out, const BlockRunFetchFn& fetch,
                       uint64_t* bad_block) {
  if (offset > file_size || length > file_size - offset) {
    return false;
  }
  if (length == 0) {
    return true;
  }
  const uint64_t first = offset / kFetchBlockBytes;
  const uint64_t last = (offset + length - 1) / kFetchBlockBytes;
  std::vector<BlockCache::Block> blocks(static_cast<size_t>(last - first + 1));
  if (cache != nullptr) {
    for (uint64_t index = first; index <= last; ++index) {
      blocks[index - first] = cache->Find(file_id, index);
    }
  }
  const auto runs =
      PlanBlockRuns(offset, length, file_size, [&](uint64_t index) { return blocks[index - first] != nullptr; });
  for (const BlockRun& run : runs) {
    const size_t run_length = static_cast<size_t>(BlockRunBytes(run, file_size));
    std::vector<uint8_t> data(run_length);
    const uint64_t start = run.first * kFetchBlockBytes;
    if (run_length == 0 || !fetch(run, run_length, data.data()) ||
        !hashes.Check(start, data.data(), run_length, bad_block)) {
      return false;
    }
    for (uint64_t k = 0; k < run.count; ++k) {
      const size_t from = static_cast<size_t>(k * kFetchBlockBytes);
      const size_t to = std::min<size_t>(from + static_cast<size_t>(kFetchBlockBytes), run_length);
      auto block = std::make_shared<const std::vector<uint8_t>>(data.begin() + from, data.begin() + to);
      if (cache != nullptr) {
        cache->Put(file_id, run.first + k, block);
      }
      blocks[run.first + k - first] = std::move(block);
    }
  }
  for (uint64_t index = first; index <= last; ++index) {
    const BlockCache::Block& block = blocks[index - first];
    const uint64_t block_start = index * kFetchBlockBytes;
    const uint64_t from = std::max(offset, block_start);
    const uint64_t to = std::min<uint64_t>(offset + length, block_start + block->size());
    if (to <= from) {
      return false;  // a cached block shorter than the file says: not ours
    }
    std::memcpy(out + (from - offset), block->data() + (from - block_start), static_cast<size_t>(to - from));
  }
  return true;
}

}  // namespace bd::platform
