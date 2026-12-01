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
#include <unordered_map>
#include <vector>

#include <rex/hash.h>

#include "core/logging.h"
#include "gpu/constant_buffers.h"
#include "gpu/device.h"

namespace bd::gpu {

namespace {

constexpr u32 kFetchSlots = 16;
constexpr u32 kTextureDimensions = 3; // 2D, 3D, cube

// A set unused for this many frames may go: the device thread has recorded
// every command that bound it by then.
constexpr u64 kSetRetireFrames = kNumFrames + 2;
// Cached sets kept before the unused ones are retired.
constexpr size_t kSetCacheSoftLimit = 4096;

class RecordingDescriptorSet final : public plume::RenderDescriptorSet {
public:
  struct Texture {
    const plume::RenderTexture *texture = nullptr;
    const plume::RenderTextureView *view = nullptr;
    plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  };

  explicit RecordingDescriptorSet(u32 count)
      : textures_(count), samplers_(count), generations_(count, 0) {}

  void setBuffer(u32, const plume::RenderBuffer *, u64,
                 const plume::RenderBufferStructuredView *,
                 const plume::RenderBufferFormattedView *) override {
    assert(false && "the bindless heaps hold no buffers");
  }

  void setTexture(u32 index, const plume::RenderTexture *texture,
                  plume::RenderTextureLayout layout,
                  const plume::RenderTextureView *view) override {
    if (index >= textures_.size())
      return;
    textures_[index] = {texture, view, layout};
    generations_[index] = ++next_generation_;
  }

  void setSampler(u32 index, const plume::RenderSampler *sampler) override {
    if (index >= samplers_.size())
      return;
    samplers_[index] = sampler;
    generations_[index] = ++next_generation_;
  }

  void setAccelerationStructure(
      u32, const plume::RenderAccelerationStructure *) override {
    assert(false && "the bindless heaps hold no acceleration structures");
  }

  u32 count() const { return static_cast<u32>(textures_.size()); }
  const Texture &texture(u32 index) const { return textures_[index]; }
  const plume::RenderSampler *sampler(u32 index) const {
    return samplers_[index];
  }
  // Changes each time the index is set, so a cached set naming an index that
  // now holds something else is never found.
  u64 generation(u32 index) const { return generations_[index]; }

private:
  std::vector<Texture> textures_;
  std::vector<const plume::RenderSampler *> samplers_;
  std::vector<u64> generations_;
  u64 next_generation_ = 0;
};

// What a fetch-slot set holds: per slot, the 2D, 3D and cube texture indices
// and the sampler index, each with its generation.
using SetKey = std::array<u64, 2 * kFetchSlots * (kTextureDimensions + 1)>;

struct SetKeyHash {
  size_t operator()(const SetKey &key) const {
    return static_cast<size_t>(rex::HashXXH3(std::span<const u8>(
        reinterpret_cast<const u8 *>(key.data()), sizeof(key))));
  }
};

struct CachedSets {
  std::unique_ptr<plume::RenderDescriptorSet> textures;
  std::unique_ptr<plume::RenderDescriptorSet> samplers;
  u64 lastUsedFrame = 0;
};

struct FetchSlotState {
  std::unordered_map<SetKey, CachedSets, SetKeyHash> sets;
  u32 lastFrameSlot = ~u32{0};
  u64 frame = 0;
};

struct TextureFormats {
  std::mutex mutex;
  std::unordered_map<const plume::RenderTexture *, plume::RenderFormat> formats;
};

TextureFormats &textureFormats() {
  static TextureFormats &formats = *new TextureFormats;
  return formats;
}

bool IsDepthTexture(const plume::RenderTexture *texture) {
  if (!texture)
    return false;
  TextureFormats &formats = textureFormats();
  std::lock_guard lock(formats.mutex);
  const auto it = formats.formats.find(texture);
  return it != formats.formats.end() && plume::RenderFormatIsDepth(it->second);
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

// The indices a draw's slots name (texture indices per dimension, sampler
// indices), validated against the heaps: one past the end binds the null
// texture of its dimension, or the default sampler.
struct SlotIndices {
  u32 textures[kTextureDimensions][kFetchSlots];
  u32 samplers[kFetchSlots];
};

void Sanitize(SlotIndices &indices, u32 textureCount, u32 samplerCount) {
  constexpr u32 kNull[kTextureDimensions] = {kNullTexture2DDescriptorIndex,
                                             kNullTexture3DDescriptorIndex,
                                             kNullTextureCubeDescriptorIndex};
  for (u32 d = 0; d < kTextureDimensions; ++d) {
    for (u32 i = 0; i < kFetchSlots; ++i) {
      if (indices.textures[d][i] >= textureCount)
        indices.textures[d][i] = kNull[d];
    }
  }
  for (u32 i = 0; i < kFetchSlots; ++i) {
    if (indices.samplers[i] >= samplerCount)
      indices.samplers[i] = 0;
  }
}

void Bind(VideoState &s, const SlotIndices &unchecked) {
  auto *textures = Recording(s.texture_descriptor_set.get());
  auto *samplers = Recording(s.sampler_descriptor_set.get());
  if (!textures || !samplers || !s.command_list)
    return;

  SlotIndices indices = unchecked;
  Sanitize(indices, textures->count(), samplers->count());

  SetKey key{};
  size_t k = 0;
  for (u32 d = 0; d < kTextureDimensions; ++d) {
    for (u32 i = 0; i < kFetchSlots; ++i) {
      key[k++] = indices.textures[d][i];
      key[k++] = textures->generation(indices.textures[d][i]);
    }
  }
  for (u32 i = 0; i < kFetchSlots; ++i) {
    key[k++] = indices.samplers[i];
    key[k++] = samplers->generation(indices.samplers[i]);
  }

  FetchSlotState &state = fetchSlots();
  const u64 frame = CurrentFrame(s, state);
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
      // A depth texture binds as unfilterable, which WebGPU only lets a
      // non-filtering sampler sample.
      bool depth = false;
      for (u32 d = 0; d < kTextureDimensions; ++d)
        depth = depth || IsDepthTexture(textures->texture(indices.textures[d][i]).texture);
      cached.samplers->setSampler(
          i, depth && s.point_sampler ? s.point_sampler.get()
                                      : samplers->sampler(indices.samplers[i]));
    }
    cached.lastUsedFrame = frame;
    RetireUnusedSets(state);
    it = state.sets.find(key);
  }
  it->second.lastUsedFrame = frame;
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
  Bind(s, indices);
}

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
  Bind(s, indices);
}

void ReleaseFetchSlotSets() { fetchSlots().sets.clear(); }

void NoteTextureFormat(const plume::RenderTexture *texture,
                       plume::RenderFormat format) {
  if (!texture)
    return;
  TextureFormats &formats = textureFormats();
  std::lock_guard lock(formats.mutex);
  formats.formats[texture] = format;
}

} // namespace bd::gpu
