/**
 * @file    gpu/webgpu_bindings.cpp
 * @brief   Texture and sampler binding for the WebGPU backend: the recording
 *          bindless heaps and the per-draw fetch-slot sets.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "gpu/webgpu_bindings.h"

#include <array>
#include <cassert>
#include <cstring>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>


#include "core/logging.h"
#include "gpu/constant_buffers.h"
#include "gpu/device.h"
#include "gpu/webgpu_fetch_slots.h"

namespace bd::gpu {

namespace {

using fetch_slots::RecordingDescriptorSet;
using fetch_slots::SetKey;
using fetch_slots::SetKeyHash;
using fetch_slots::SlotIndices;
constexpr u32 kFetchSlots = fetch_slots::kSlots;
constexpr u32 kTextureDimensions = fetch_slots::kDimensions;

// A set unused for this many frames may go: the device thread has recorded
// every command that bound it by then.
constexpr u64 kSetRetireFrames = kNumFrames + 2;
// Cached sets kept before the unused ones are retired.
constexpr size_t kSetCacheSoftLimit = 4096;


struct CachedSets {
  std::unique_ptr<plume::RenderDescriptorSet> textures;
  std::unique_ptr<plume::RenderDescriptorSet> samplers;
  u64 lastUsedFrame = 0;
};

// What the last Bind was asked for and the sets it bound. Consecutive draws
// mostly bind the same textures (a model's parts, a batch of sprites), and
// finding their sets again (the indices checked, a 1 KiB key built, hashed and
// compared in the map) was 7% of the render thread's time in Firefox
// (2026-12-05). The same indices and slots, with neither heap changed since,
// name the same sets, so a repeat reuses them; it still binds them, as layout
// changes and new command lists drop what was bound.
struct LastBind {
  SlotIndices unchecked{};
  u16 slots = 0;
  u64 textureChanges = 0;
  u64 samplerChanges = 0;
  CachedSets *sets = nullptr; // null: nothing to reuse
};

struct FetchSlotState {
  std::unordered_map<SetKey, CachedSets, SetKeyHash> sets;
  LastBind last;
  u16 slots = fetch_slots::kAllSlots;
  u32 lastFrameSlot = ~u32{0};
  u64 frame = 0;
};

fetch_slots::TextureFormats &textureFormats() {
  static fetch_slots::TextureFormats &formats = *new fetch_slots::TextureFormats;
  return formats;
}

FetchSlotState &fetchSlots() {
  static FetchSlotState &state = *new FetchSlotState;
  return state;
}

const plume::RenderDescriptorRange kTextureRanges[] = {
    plume::RenderDescriptorRange(plume::RenderDescriptorRangeType::TEXTURE, 0,
                                 kFetchSlots),
    plume::RenderDescriptorRange(plume::RenderDescriptorRangeType::TEXTURE,
                                 kFetchSlots, kFetchSlots),
    plume::RenderDescriptorRange(plume::RenderDescriptorRangeType::TEXTURE,
                                 2 * kFetchSlots, kFetchSlots),
};
const plume::RenderDescriptorRange kSamplerRange(
    plume::RenderDescriptorRangeType::SAMPLER, 0, kFetchSlots);

RecordingDescriptorSet *Recording(plume::RenderDescriptorSet *set) {
  return static_cast<RecordingDescriptorSet *>(set);
}

// Counts frames by the frame slot changing, for retiring unused sets.
u64 CurrentFrame(VideoState &s, FetchSlotState &state) {
  const u32 slot = s.frame.load(std::memory_order_relaxed);
  if (slot != state.lastFrameSlot) {
    state.lastFrameSlot = slot;
    ++state.frame;
  }
  return state.frame;
}

void RetireUnusedSets(FetchSlotState &state) {
  if (state.sets.size() <= kSetCacheSoftLimit)
    return;
  for (auto it = state.sets.begin(); it != state.sets.end();) {
    if (state.frame - it->second.lastUsedFrame > kSetRetireFrames) {
      it = state.sets.erase(it);
    } else {
      ++it;
    }
  }
}

void Bind(VideoState &s, const SlotIndices &unchecked, u16 slots) {
  auto *textures = Recording(s.texture_descriptor_set.get());
  auto *samplers = Recording(s.sampler_descriptor_set.get());
  if (!textures || !samplers || !s.command_list)
    return;

  FetchSlotState &state = fetchSlots();
  const u64 frame = CurrentFrame(s, state);
  LastBind &last = state.last;
  if (last.sets && last.slots == slots &&
      last.textureChanges == textures->changes() &&
      last.samplerChanges == samplers->changes() &&
      std::memcmp(&last.unchecked, &unchecked, sizeof(SlotIndices)) == 0) {
    last.sets->lastUsedFrame = frame;
    s.command_list->setGraphicsDescriptorSet(last.sets->textures.get(),
                                             kFetchTextureGroup);
    s.command_list->setGraphicsDescriptorSet(last.sets->samplers.get(),
                                             kFetchSamplerGroup);
    return;
  }

  static constexpr u32 kNull[kTextureDimensions] = {
      kNullTexture2DDescriptorIndex, kNullTexture3DDescriptorIndex,
      kNullTextureCubeDescriptorIndex};
  SlotIndices indices = unchecked;
  fetch_slots::Sanitize(indices, textures->count(), samplers->count(), kNull);
  fetch_slots::KeepSlots(indices, slots, kNull);
  const SetKey key = fetch_slots::MakeKey(indices, *textures, *samplers);

  // A map change below can retire the sets the last bind names.
  last.sets = nullptr;
  auto [it, inserted] = state.sets.try_emplace(key);
  CachedSets &cached = it->second;
  if (inserted) {
    cached.textures =
        s.device->createDescriptorSet(FetchTextureSetDesc());
    cached.samplers =
        s.device->createDescriptorSet(FetchSamplerSetDesc());
    if (!cached.textures || !cached.samplers) {
      REXBD_ERROR("WebGPU: fetch-slot descriptor set creation failed");
      state.sets.erase(it);
      return;
    }
    for (u32 d = 0; d < kTextureDimensions; ++d) {
      for (u32 i = 0; i < kFetchSlots; ++i) {
        const auto &t = textures->texture(indices.textures[d][i]);
        cached.textures->setTexture(d * kFetchSlots + i, t.texture, t.layout,
                                    t.view);
      }
    }
    for (u32 i = 0; i < kFetchSlots; ++i) {
      cached.samplers->setSampler(
          i, fetch_slots::SlotSampler(indices, i, *textures, *samplers,
                                      textureFormats(), s.point_sampler.get()));
    }
    cached.lastUsedFrame = frame;
    RetireUnusedSets(state);
    it = state.sets.find(key);
  }
  it->second.lastUsedFrame = frame;
  last.unchecked = unchecked;
  last.slots = slots;
  last.textureChanges = textures->changes();
  last.samplerChanges = samplers->changes();
  last.sets = &it->second;
  s.command_list->setGraphicsDescriptorSet(it->second.textures.get(),
                                           kFetchTextureGroup);
  s.command_list->setGraphicsDescriptorSet(it->second.samplers.get(),
                                           kFetchSamplerGroup);
}

} // namespace

std::unique_ptr<plume::RenderDescriptorSet>
CreateRecordingDescriptorSet(u32 count) {
  return std::make_unique<RecordingDescriptorSet>(count);
}

plume::RenderDescriptorSetDesc FetchTextureSetDesc() {
  return plume::RenderDescriptorSetDesc(kTextureRanges,
                                        static_cast<u32>(std::size(kTextureRanges)));
}

plume::RenderDescriptorSetDesc FetchSamplerSetDesc() {
  return plume::RenderDescriptorSetDesc(&kSamplerRange, 1);
}

void BindFetchSlots(VideoState &s, const SharedConstants &shared) {
  SlotIndices indices;
  std::memcpy(indices.textures[0], shared.texture2DIndices,
              sizeof(shared.texture2DIndices));
  std::memcpy(indices.textures[1], shared.texture3DIndices,
              sizeof(shared.texture3DIndices));
  std::memcpy(indices.textures[2], shared.textureCubeIndices,
              sizeof(shared.textureCubeIndices));
  std::memcpy(indices.samplers, shared.samplerIndices,
              sizeof(shared.samplerIndices));
  Bind(s, indices, fetchSlots().slots);
}

void UseFetchSlots(u16 slots) { fetchSlots().slots = slots; }

void BindCopySource(VideoState &s, u32 textureIndex, u32 samplerIndex) {
  SlotIndices indices;
  for (u32 i = 0; i < kFetchSlots; ++i) {
    indices.textures[0][i] = kNullTexture2DDescriptorIndex;
    indices.textures[1][i] = kNullTexture3DDescriptorIndex;
    indices.textures[2][i] = kNullTextureCubeDescriptorIndex;
    indices.samplers[i] = 0;
  }
  indices.textures[0][0] = textureIndex;
  indices.samplers[0] = samplerIndex;
  Bind(s, indices, fetch_slots::kAllSlots);
}

void ReleaseFetchSlotSets() {
  fetchSlots().last.sets = nullptr;
  fetchSlots().sets.clear();
}

void RegisterBindingStages(plume::RenderDevice &device) {
  // Valid modules that declare the bindings and use none: plume reads the
  // stages from the source, and WebGPU accepts unused declarations.
  std::string vertex;
  for (u32 binding = 0; binding < 3; ++binding)
    vertex += "@group(0) @binding(" + std::to_string(binding) +
              ") var<uniform> c" + std::to_string(binding) + ": vec4<f32>;\n";
  vertex += "@vertex fn main() -> @builtin(position) vec4<f32> { return "
            "vec4<f32>(0.0); }\n";

  static constexpr const char *kDimensions[kTextureDimensions] = {
      "texture_2d<f32>", "texture_3d<f32>", "texture_cube<f32>"};
  std::string fragment;
  for (u32 d = 0; d < kTextureDimensions; ++d) {
    for (u32 i = 0; i < kFetchSlots; ++i) {
      const u32 binding = d * kFetchSlots + i;
      fragment += "@group(1) @binding(" + std::to_string(binding) + ") var t" +
                  std::to_string(binding) + ": " + kDimensions[d] + ";\n";
    }
  }
  for (u32 i = 0; i < kFetchSlots; ++i)
    fragment += "@group(2) @binding(" + std::to_string(i) + ") var s" +
                std::to_string(i) + ": sampler;\n";
  fragment += "@group(0) @binding(3) var<storage, read_write> counter: "
              "array<u32>;\n";
  fragment += "@fragment fn main() -> @location(0) vec4<f32> { return "
              "vec4<f32>(0.0); }\n";

  // The modules can go at once: only their creation is needed.
  for (const std::string &source : {vertex, fragment}) {
    device.createShader(source.c_str(), source.size() + 1, "main",
                        plume::RenderShaderFormat::WGSL);
  }
}

void NoteTextureFormat(const plume::RenderTexture *texture,
                       plume::RenderFormat format) {
  textureFormats().Note(texture, format);
}

} // namespace bd::gpu
