// ImGui overlay pixel shader (bindless). reblue_compile_shader passes -all-resources-bound
// + HV 2021 so the unbounded arrays compile under SM6.0.
#ifdef __WEBGPU__
// WebGPU has no binding arrays: each draw binds its one texture (group 1) and
// sampler (group 2), so the pixel stage needs no slots.
Texture2D    gTexture : register(t0, space1);
SamplerState gSampler : register(s0, space2);
#else
Texture2D    gTextures[] : register(t0, space0);
SamplerState gSamplers[] : register(s0, space1);
#endif

// See the vertex shader's Ortho block for why this needs vk::push_constant. The
// pipeline layout places this pixel range after the vertex range's 16 bytes in
// the shared push-constant space, and vk::offset(16) matches that placement.
#if defined(__WEBGPU__)
#elif defined(__spirv__)
struct SlotsData {
  [[vk::offset(16)]] uint uTexSlot;
  uint uSampSlot;
};
[[vk::push_constant]] ConstantBuffer<SlotsData> gSlots : register(b1, space2);
#define uTexSlot gSlots.uTexSlot
#define uSampSlot gSlots.uSampSlot
#else
cbuffer Slots : register(b1, space2) {
  uint uTexSlot;
  uint uSampSlot;
};
#endif

struct PS_IN {
  float4 pos : SV_Position;
  float4 col : COLOR0;
  float2 uv  : TEXCOORD0;
};

float4 main(PS_IN i) : SV_Target {
  // uTexSlot/uSampSlot uniform per draw (push constant) -> no NonUniformResourceIndex.
  // LOD 0: ImGui textures are single-mip.
#ifdef __WEBGPU__
  float4 texel = gTexture.SampleLevel(gSampler, i.uv, 0.0);
#else
  float4 texel = gTextures[uTexSlot].SampleLevel(gSamplers[uSampSlot], i.uv, 0.0);
#endif
  return texel * i.col;
}
