// Lens-flare sun-visibility counter (128x128 quad). [earlydepthstencil] counts only
// depth-passing fragments, so the atomic == visible sun pixels (0..16384).
// D3D12: root UAV u0/space5. Vulkan: main-layout descriptor set 4 (device.h note).
// WebGPU: group 1, its four bind groups leaving no room for a fifth set.
#if defined(__WEBGPU__)
[[vk::binding(0, 1)]]
#elif defined(__spirv__)
[[vk::binding(0, 4)]]
#endif
RWByteAddressBuffer g_OcclusionCounter : register(u0, space5);

[earlydepthstencil]
float4 main(float4 pos : SV_Position) : SV_Target
{
    uint old;
    g_OcclusionCounter.InterlockedAdd(0, 1u, old);
    return float4(0.0, 0.0, 0.0, 0.0);
}
