#include "copy_common.hlsli"

#ifdef __WEBGPU__
// WebGPU has no binding arrays: the source is one texture in group 1 and the
// sampler one sampler in group 2.
Texture2D<float4> g_SourceTexture : register(t0, space1);
SamplerState g_SourceSampler : register(s0, space2);
#define SOURCE_TEXTURE g_SourceTexture
#define SOURCE_SAMPLER g_SourceSampler
#else
Texture2D<float4> g_Texture2DDescriptorHeap[] : register(t0, space0);
SamplerState     g_SamplerDescriptorHeap[]   : register(s0, space3);
#define SOURCE_TEXTURE g_Texture2DDescriptorHeap[g_PushConstants.ResourceDescriptorIndex]
#define SOURCE_SAMPLER g_SamplerDescriptorHeap[0]
#endif

float4 main(in float4 position : SV_Position, in float2 texCoord : TEXCOORD) : SV_Target
{
    float4 sampled = SOURCE_TEXTURE.Sample(SOURCE_SAMPLER, texCoord);
    // max() guards pow() against NaN on negative HDR values (source RT may be R16F).
    float3 ramp = pow(max(sampled.rgb, 0.0), g_PushConstants.Param0);
    // X360 scanout: the system reshapes the app ramp for the display before upload
    // (D3D::GammaRampCorrected 0x8246F538): for display-gamma type 2 (TV) the
    // hardware LUT is Rec709_encode(sRGB_decode(app_ramp)). Xenia measurably
    // displays the UNCORRECTED front buffer (its DC LUT stays linear), so
    // Param1 (display correction strength) blends between the two references.
    float3 lin = lerp(ramp / 12.92, pow((ramp + 0.055) / 1.055, 2.4),
                      step(0.04045, ramp));
    float3 corrected = lerp(lin * 4.5, 1.099 * pow(lin, 0.45) - 0.099,
                            step(0.018, lin));
    sampled.rgb = lerp(ramp, corrected, g_PushConstants.Param1);
    return float4(sampled.rgb, 1.0);
}
