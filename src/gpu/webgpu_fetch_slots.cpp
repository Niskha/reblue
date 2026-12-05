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

namespace {

// A decimal number at text[pos] (at most 6 digits), moving pos past it.
bool ReadNumber(std::string_view text, size_t &pos, uint32_t &value) {
  size_t digits = 0;
  value = 0;
  while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
    if (++digits > 6)
      return false;
    value = value * 10 + uint32_t(text[pos] - '0');
    ++pos;
  }
  return digits > 0;
}

bool ReadLiteral(std::string_view text, size_t &pos, std::string_view literal) {
  if (text.substr(pos, literal.size()) != literal)
    return false;
  pos += literal.size();
  return true;
}

} // namespace

uint16_t DeclaredSlots(std::string_view wgsl, uint32_t texture_group,
                       uint32_t sampler_group) {
  // naga writes each resource as "@group(G) @binding(B)" before its var.
  constexpr std::string_view kGroup = "@group(";
  uint16_t slots = 0;
  for (size_t at = wgsl.find(kGroup); at != std::string_view::npos;
       at = wgsl.find(kGroup, at + 1)) {
    size_t pos = at + kGroup.size();
    uint32_t group = 0;
    uint32_t binding = 0;
    if (!ReadNumber(wgsl, pos, group) || !ReadLiteral(wgsl, pos, ")"))
      continue;
    while (pos < wgsl.size() && (wgsl[pos] == ' ' || wgsl[pos] == '\n' ||
                                 wgsl[pos] == '\t' || wgsl[pos] == '\r'))
      ++pos;
    if (!ReadLiteral(wgsl, pos, "@binding(") || !ReadNumber(wgsl, pos, binding) ||
        !ReadLiteral(wgsl, pos, ")"))
      continue;
    if (group == texture_group && binding < kDimensions * kSlots)
      slots |= uint16_t(1u << (binding % kSlots));
    else if (group == sampler_group && binding < kSlots)
      slots |= uint16_t(1u << binding);
  }
  return slots;
}

void KeepSlots(SlotIndices &indices, uint16_t slots,
               const uint32_t (&null_textures)[kDimensions]) {
  for (uint32_t i = 0; i < kSlots; ++i) {
    if (slots & (1u << i))
      continue;
    for (uint32_t d = 0; d < kDimensions; ++d)
      indices.textures[d][i] = null_textures[d];
    indices.samplers[i] = 0;
  }
}

SetKey MakeKey(const SlotIndices &indices,
               const RecordingDescriptorSet &textures,
               const RecordingDescriptorSet &samplers) {
  // Every word is written below (2 for each of the 16 slots' 3 dimensions and
  // their samplers: the key's 128), so it isn't zeroed first: 1 KiB cleared on
  // every draw that missed the last bind's sets.
  SetKey key;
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
  static_assert(std::tuple_size_v<SetKey> == 2 * kSlots * (kDimensions + 1),
                "every word written");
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
