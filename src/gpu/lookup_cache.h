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

inline constexpr std::size_t kLookupSlots = 256;

// A guest address's slot: resources are 16-byte aligned and often a fixed stride apart, so the low bits
// are dropped and a multiplicative hash spreads the rest.
constexpr std::size_t LookupSlotOf(std::uint32_t key) {
  return static_cast<std::size_t>(((key >> 4) * 2654435761u) >> 16) & (kLookupSlots - 1);
}

// How many times each slot's keys have changed in a table. The table's writers call Changed(key) under
// the table's lock, after the change; a reader reads Now(key) under the same lock with its lookup, so an
// answer is tagged with the state it came from. Per slot, not per table: the game makes and frees
// resources every frame, and one count for the whole table retired every answer at each, so the cache
// mostly missed (2026-12-05); now a change retires only the answers in its key's slot.
class TableGeneration {
public:
  TableGeneration() {
    for (auto &generation : generations_)
      generation.store(1, std::memory_order_relaxed);
  }
  std::uint64_t Now(std::uint32_t key) const {
    return generations_[LookupSlotOf(key)].load(std::memory_order_acquire);
  }
  void Changed(std::uint32_t key) { generations_[LookupSlotOf(key)].fetch_add(1, std::memory_order_acq_rel); }

private:
  std::atomic<std::uint64_t> generations_[kLookupSlots];
};

// Answers looked up in a locked table, by key (a guest address), each with its slot's generation when it
// was looked up: one counts only while that generation is unchanged, so a change to a key retires its
// answer (and the answers of keys sharing its slot). The game's render thread sets the same textures and
// buffers draw after draw, and each was a locked hash lookup, two for a texture: about 8% of the
// thread's time looking at the night village in Firefox (2026-12-05). Direct-mapped, with the
// generations' slots: a slot holds the last key to land there. For one thread (thread_local); the
// generations are the only shared state.
template <typename Value>
class LookupCache {
public:
  // The answer for key while its slot is at generation (TableGeneration::Now(key)), or null.
  const Value *Find(std::uint32_t key, std::uint64_t generation) const {
    const Entry &entry = entries_[LookupSlotOf(key)];
    return entry.generation == generation && entry.key == key ? &entry.value : nullptr;
  }

  // The answer looked up for key at generation (read under the table's lock with the lookup).
  void Store(std::uint32_t key, std::uint64_t generation, const Value &value) {
    entries_[LookupSlotOf(key)] = Entry{key, generation, value};
  }

private:
  struct Entry {
    std::uint32_t key = 0;
    std::uint64_t generation = 0; // 0: empty (generations start at 1)
    Value value{};
  };

  Entry entries_[kLookupSlots];
};

}  // namespace bd::gpu
