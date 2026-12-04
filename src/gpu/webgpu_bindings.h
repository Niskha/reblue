/**
 * @file    gpu/webgpu_bindings.h
 * @brief   Texture and sampler binding for the WebGPU backend.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * Core WebGPU has no binding arrays, so the bindless heaps the D3D12 and
 * Vulkan backends index from shaders don't exist there. The heaps stay as
 * re:Blue's registry of what each descriptor index holds (a recording
 * RenderDescriptorSet), and every draw binds the textures and samplers its 16
 * fetch slots name as fixed bindings, as the shaders' __WEBGPU__ path declares
 * them (XenosRecomp's shader_common.h):
 * - group 1: 2D textures at bindings 0-15, 3D at 16-31, cubes at 32-47;
 * - group 2: samplers at bindings 0-15.
 * Group 0 holds the constant buffers (root descriptors) and group 3 the push
 * constants.
 */
#pragma once

#include <memory>

#include <plume_render_interface.h>
#include <rex/types.h>

namespace bd::gpu {

struct SharedConstants;
struct VideoState;

// Group indices of the fixed fetch-slot bindings.
inline constexpr u32 kFetchTextureGroup = 1;
inline constexpr u32 kFetchSamplerGroup = 2;

// A descriptor set that only records what each index is set to, for
// BindFetchSlots to read back. setBuffer and setAccelerationStructure are not
// used on the bindless heaps and are refused.
std::unique_ptr<plume::RenderDescriptorSet>
CreateRecordingDescriptorSet(u32 count);

// The layouts of groups 1 and 2, for the main pipeline layout.
plume::RenderDescriptorSetDesc FetchTextureSetDesc();
plume::RenderDescriptorSetDesc FetchSamplerSetDesc();

// Binds groups 1 and 2 for a guest draw from the shared constants' texture and
// sampler indices. An index past the heap binds that dimension's null texture
// (or the default sampler).
// Only the slots of the last UseFetchSlots are bound as the game set them; the
// rest bind the null textures (gpu/webgpu_fetch_slots.h, KeepSlots).
void BindFetchSlots(VideoState &s, const SharedConstants &shared);

// The fetch slots the pipeline drawn with from now on reads (a bit each: its
// shaders' ShaderFetchSlots), for BindFetchSlots.
void UseFetchSlots(u16 slots);

// Binds groups 1 and 2 for a host pass (copy, resolve, present) whose shader
// reads one source texture and sampler in slot 0.
void BindCopySource(VideoState &s, u32 textureIndex, u32 samplerIndex);

// Drops the cached fetch-slot sets, before the device goes.
void ReleaseFetchSlotSets();

// Tells plume's WebGPU backend, once at device creation, every stage the fixed
// bindings are read from: plume learns them from the shaders it is given, by
// binding number, and each new (binding, stage) pair it meets rebuilds every
// bind group layout and pipeline layout made so far. Declaring them all up
// front (vertex for the constant buffers at 0-3, fragment for the fetch slots)
// keeps a shader first seen in gameplay from doing that.
void RegisterBindingStages(plume::RenderDevice &device);

// Records a texture's format as CreateHostTexture makes it: plume's textures
// don't expose it, and a slot whose texture is depth must be sampled without
// filtering on WebGPU (it binds as unfilterable), so BindFetchSlots gives such
// a slot the point sampler. A later texture at the same address replaces it.
void NoteTextureFormat(const plume::RenderTexture *texture,
                       plume::RenderFormat format);

} // namespace bd::gpu
