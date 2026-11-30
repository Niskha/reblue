// Host DXIL substitute for the engine's 2D blit VS: it's built at runtime via
// hcgVertexShaderCreateByHlsl (0x82286630) from HLSL text the recompiler can't see.
// Y-flipped (top-left origin).

#ifdef __WEBGPU__
#define WEBGPU_SPEC_CONSTANTS 0u
#endif

#include "thirdparty/XenosRecomp/XenosRecomp/shader_common.h"

#if defined(__WEBGPU__)
// naga's WGSL drops member offsets, so the gap before c21 is an explicit member.
cbuffer SharedConstants : register(b2, CONSTANT_BUFFER_SPACE)
{
    float4 webgpuPadding0[21] : packoffset(c0);
    float2 g_BlitHalfPixelOffset : packoffset(c21.x);
};
#elif defined(__spirv__)
#define g_BlitHalfPixelOffset \
    vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + 336)
#else
cbuffer SharedConstants : register(b2, space4)
{
    float2 g_BlitHalfPixelOffset : packoffset(c21.x);
};
#endif

// Locations must match REBLUE_VERTEX_INPUT_LOCATIONS: this VS is bound against
// a guest vertex declaration, whose input layout is numbered from that table.
struct VS_IN
{
    [[vk::location(0)]]  float2 Position : POSITION;
    [[vk::location(7)]]  float2 UV       : TEXCOORD0;
    [[vk::location(10)]] float4 Color    : COLOR;
};

struct VS_OUT
{
    float4 Position : SV_Position;
    float4 Color    : COLOR0;
    float2 UV       : TEXCOORD0;
};

VS_OUT main(VS_IN In)
{
    VS_OUT Out;
    Out.Position.x =  (In.Position.x * 2.0f - 1.0f);
    Out.Position.y = -(In.Position.y * 2.0f - 1.0f);
    Out.Position.z = 0.0f;
    Out.Position.w = 1.0f;
    Out.Position.xy += g_BlitHalfPixelOffset;
    Out.Color = In.Color;
    Out.UV    = In.UV;
    return Out;
}
