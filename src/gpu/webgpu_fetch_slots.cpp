/**
 * @file    gpu/webgpu_fetch_slots.cpp
 * @brief   The WebGPU backend's fetch-slot bookkeeping, apart from the device.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 */
#include "gpu/webgpu_fetch_slots.h"

namespace bd::gpu::fetch_slots {

void Sanitize(SlotIndices &indices, uint32_t texture_count,
              uint32_t sampler_count,
              const uint32_t (&null_textures)[kDimensions]) {
  for (uint32_t d = 0; d < kDimensions; ++d) {
    for (uint32_t i = 0; i < kSlots; ++i) {
      if (indices.textures[d][i] >= texture_count)
        indices.textures[d][i] = null_textures[d];
    }
  }
  for (uint32_t i = 0; i < kSlots; ++i) {
    if (indices.samplers[i] >= sampler_count)
      indices.samplers[i] = 0;
  }
}

SetKey MakeKey(const SlotIndices &indices,
               const RecordingDescriptorSet &textures,
               const RecordingDescriptorSet &samplers) {
  SetKey key{};
  size_t k = 0;
  for (uint32_t d = 0; d < kDimensions; ++d) {
    for (uint32_t i = 0; i < kSlots; ++i) {
      key[k++] = indices.textures[d][i];
      key[k++] = textures.generation(indices.textures[d][i]);
    }
  }
  for (uint32_t i = 0; i < kSlots; ++i) {
    key[k++] = indices.samplers[i];
    key[k++] = samplers.generation(indices.samplers[i]);
  }
  return key;
}

size_t SetKeyHash::operator()(const SetKey &key) const {
  // FNV-1a over the words: the keys are small integers and counters.
  uint64_t hash = 0xcbf29ce484222325ull;
  for (const uint64_t word : key) {
    hash ^= word;
    hash *= 0x100000001b3ull;
  }
  return static_cast<size_t>(hash ^ (hash >> 32));
}

void TextureFormats::Note(const plume::RenderTexture *texture,
                          plume::RenderFormat format) {
  if (!texture)
    return;
  std::lock_guard lock(mutex_);
  formats_[texture] = format;
}

bool TextureFormats::IsDepth(const plume::RenderTexture *texture) const {
  if (!texture)
    return false;
  std::lock_guard lock(mutex_);
  const auto it = formats_.find(texture);
  return it != formats_.end() && plume::RenderFormatIsDepth(it->second);
}

const plume::RenderSampler *
SlotSampler(const SlotIndices &indices, uint32_t slot,
            const RecordingDescriptorSet &textures,
            const RecordingDescriptorSet &samplers,
            const TextureFormats &formats,
            const plume::RenderSampler *point_sampler) {
  bool depth = false;
  for (uint32_t d = 0; d < kDimensions; ++d)
    depth = depth || formats.IsDepth(textures.texture(indices.textures[d][slot]).texture);
  return depth && point_sampler ? point_sampler
                                : samplers.sampler(indices.samplers[slot]);
}

} // namespace bd::gpu::fetch_slots
