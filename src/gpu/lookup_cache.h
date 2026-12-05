/**
 * @file    gpu/lookup_cache.h
 * @brief   A thread's small cache of a locked table's answers, valid while the table is unchanged.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * Kept free of the device and the SDK so it can be tested on its own
 * (tests/reblue-web in the re:Blue Web repository).
 */
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace bd::gpu {

// How many times a table has changed. The table's writers call Changed() under the table's lock, after
// the change; a reader reads Now() under the same lock with its lookup, so an answer is tagged with the
// state it came from.
class TableGeneration {
public:
  std::uint64_t Now() const { return generation_.load(std::memory_order_acquire); }
  void Changed() { generation_.fetch_add(1, std::memory_order_acq_rel); }

private:
  std::atomic<std::uint64_t> generation_{1};
};

// Answers looked up in a locked table, by key (a guest address), each with the generation it was looked
// up at: one counts only while the table's generation is still that, so a change to the table, any
// change, retires every answer at once. The game's render thread sets the same textures and buffers draw
// after draw, and each was a locked hash lookup, two for a texture: about 8% of the thread's time
// looking at the night village in Firefox (2026-12-05). Direct-mapped: a key's slot holds the last key
// to land there. For one thread (thread_local); the generation is the only shared state.
template <typename Value, std::size_t Slots = 256>
class LookupCache {
  static_assert(Slots > 0 && (Slots & (Slots - 1)) == 0, "a power of two");

public:
  // The answer for key while the table is at generation, or null.
  const Value *Find(std::uint32_t key, std::uint64_t generation) const {
    const Entry &entry = entries_[SlotOf(key)];
    return entry.generation == generation && entry.key == key ? &entry.value : nullptr;
  }

  // The answer looked up for key at generation (read under the table's lock with the lookup).
  void Store(std::uint32_t key, std::uint64_t generation, const Value &value) {
    entries_[SlotOf(key)] = Entry{key, generation, value};
  }

private:
  struct Entry {
    std::uint32_t key = 0;
    std::uint64_t generation = 0; // 0: empty (generations start at 1)
    Value value{};
  };

  // Guest resources are 16-byte aligned and often a fixed stride apart: the low bits are dropped and a
  // multiplicative hash spreads the rest.
  static std::size_t SlotOf(std::uint32_t key) {
    return static_cast<std::size_t>(((key >> 4) * 2654435761u) >> 16) & (Slots - 1);
  }

  Entry entries_[Slots];
};

}  // namespace bd::gpu
