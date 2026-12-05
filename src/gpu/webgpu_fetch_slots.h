/**
 * @file    gpu/webgpu_fetch_slots.h
 * @brief   The WebGPU backend's fetch-slot bookkeeping, apart from the device.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * What gpu/webgpu_bindings.cpp needs to turn a draw's 16 fetch slots into
 * fixed bindings, kept free of the device and the SDK so it can be tested on
 * its own: the recording bindless heaps, the slot indices and their checks,
 * the cache key, and the texture formats CreateHostTexture records.
 */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <plume_render_interface.h>

namespace bd::gpu::fetch_slots {

inline constexpr uint32_t kSlots = 16;
inline constexpr uint32_t kDimensions = 3; // 2D, 3D, cube

// A descriptor set that only records what each index is set to (the bindless
// heaps on WebGPU, which has no binding arrays). setBuffer and
// setAccelerationStructure are not used on the heaps and are refused.
class RecordingDescriptorSet final : public plume::RenderDescriptorSet {
public:
  struct Texture {
    const plume::RenderTexture *texture = nullptr;
    const plume::RenderTextureView *view = nullptr;
    plume::RenderTextureLayout layout = plume::RenderTextureLayout::UNKNOWN;
  };

  explicit RecordingDescriptorSet(uint32_t count)
      : textures_(count), samplers_(count), generations_(count, 0) {}

  void setBuffer(uint32_t, const plume::RenderBuffer *, uint64_t,
                 const plume::RenderBufferStructuredView *,
                 const plume::RenderBufferFormattedView *) override {
    assert(false && "the bindless heaps hold no buffers");
  }

  void setTexture(uint32_t index, const plume::RenderTexture *texture,
                  plume::RenderTextureLayout layout,
                  const plume::RenderTextureView *view) override {
    if (index >= textures_.size())
      return;
    textures_[index] = {texture, view, layout};
    generations_[index] = ++next_generation_;
  }

  void setSampler(uint32_t index, const plume::RenderSampler *sampler) override {
    if (index >= samplers_.size())
      return;
    samplers_[index] = sampler;
    generations_[index] = ++next_generation_;
  }

  void setAccelerationStructure(
      uint32_t, const plume::RenderAccelerationStructure *) override {
    assert(false && "the bindless heaps hold no acceleration structures");
  }

  uint32_t count() const { return static_cast<uint32_t>(textures_.size()); }
  const Texture &texture(uint32_t index) const { return textures_[index]; }
  const plume::RenderSampler *sampler(uint32_t index) const {
    return samplers_[index];
  }
  // Changes each time the index is set, so a cached set naming an index that
  // now holds something else is never found.
  uint64_t generation(uint32_t index) const { return generations_[index]; }
  // Changes each time any index is set: equal across two reads, nothing in the
  // set changed between them.
  uint64_t changes() const { return next_generation_; }

private:
  std::vector<Texture> textures_;
  std::vector<const plume::RenderSampler *> samplers_;
  std::vector<uint64_t> generations_;
  uint64_t next_generation_ = 0;
};

// The texture indices per dimension and the sampler index of each slot.
struct SlotIndices {
  uint32_t textures[kDimensions][kSlots];
  uint32_t samplers[kSlots];
};

// An index past its heap becomes that dimension's null texture (null_textures)
// or sampler 0, so nothing outside the heaps is ever read.
void Sanitize(SlotIndices &indices, uint32_t texture_count,
              uint32_t sampler_count,
              const uint32_t (&null_textures)[kDimensions]);

// The fetch slots a draw's shaders read, a bit per slot. A slot keeps the last
// texture the game bound to it (as the Xbox 360's GPU does), so a shader that
// reads two slots still finds the other fourteen holding whatever earlier
// draws left there; keyed on those, nearly every draw made a new set, and each
// new set a new 48-texture bind group (110 to 130 a second walking or in
// cutscenes, which Firefox on D3D12 couldn't free fast enough: its descriptor
// heap filled and the device was lost). Blanking the slots the shaders don't
// read lets draws with the same real textures share a set.
inline constexpr uint16_t kAllSlots = 0xFFFF;

// The slots a WGSL module declares: a texture binding (0-47, any dimension) in
// texture_group or a sampler binding (0-15) in sampler_group marks its slot.
// XenosRecomp's modules declare only what they read (dxc drops the rest), so
// this is what the shader reads. Text that isn't a module marks nothing.
uint16_t DeclaredSlots(std::string_view wgsl, uint32_t texture_group,
                       uint32_t sampler_group);

// Every slot outside `slots` binds its dimension's null texture and sampler 0.
void KeepSlots(SlotIndices &indices, uint16_t slots,
               const uint32_t (&null_textures)[kDimensions]);

// What a cached set holds: every index with its generation, so a set naming an
// index set to something else since is never found again.
using SetKey = std::array<uint64_t, 2 * kSlots * (kDimensions + 1)>;
SetKey MakeKey(const SlotIndices &indices,
               const RecordingDescriptorSet &textures,
               const RecordingDescriptorSet &samplers);

struct SetKeyHash {
  size_t operator()(const SetKey &key) const;
};

// Texture formats as CreateHostTexture records them (plume's textures don't
// expose theirs). A later texture at the same address replaces the entry.
class TextureFormats {
public:
  void Note(const plume::RenderTexture *texture, plume::RenderFormat format);
  bool IsDepth(const plume::RenderTexture *texture) const;

private:
  mutable std::mutex mutex_;
  std::unordered_map<const plume::RenderTexture *, plume::RenderFormat>
      formats_;
};

// The sampler slot `slot` binds: point_sampler if any of its textures is depth
// (WebGPU binds depth as unfilterable, which only a non-filtering sampler may
// sample), else the one its index names.
const plume::RenderSampler *
SlotSampler(const SlotIndices &indices, uint32_t slot,
            const RecordingDescriptorSet &textures,
            const RecordingDescriptorSet &samplers,
            const TextureFormats &formats,
            const plume::RenderSampler *point_sampler);

} // namespace bd::gpu::fetch_slots
