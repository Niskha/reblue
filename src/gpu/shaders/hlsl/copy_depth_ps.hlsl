#include "copy_common.hlsli"

#ifdef __WEBGPU__
// WebGPU has no binding arrays: the source is one texture in group 1 and the
// sampler one sampler in group 2.
Texture2D<float> g_SourceTexture : register(t0, space1);
SamplerState g_SourceSampler : register(s0, space2);
#define SOURCE_TEXTURE g_SourceTexture
#define SOURCE_SAMPLER g_SourceSampler
#else
Texture2D<float> g_Texture2DDescriptorHeap[] : register(t0, space0);
SamplerState     g_SamplerDescriptorHeap[]   : register(s0, space3);
#define SOURCE_TEXTURE g_Texture2DDescriptorHeap[g_PushConstants.ResourceDescriptorIndex]
#define SOURCE_SAMPLER g_SamplerDescriptorHeap[0]
#endif

float main(in float4 position : SV_Position, in float2 texCoord : TEXCOORD) : SV_Depth
{
    // Sample (not Load) so dim-mismatched depth resolves (672x720 -> 1280x720) stretch instead of pasting 1:1.
    return SOURCE_TEXTURE.Sample(SOURCE_SAMPLER, texCoord);
}
