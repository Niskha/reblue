// WebGPU form of pfx_occlusion_count_ps.hlsl, written by hand: naga 22 can't
// read the SPIR-V atomics dxc emits for it. Same binding as the HLSL's WebGPU
// branch (group 0, binding 3: root descriptor 3).
//
// Unlike the HLSL's [earlydepthstencil], core WGSL can't force the depth test
// before this shader runs, so a browser may count fragments the depth test
// would reject. The WebGPU backend should count with an occlusion query instead.
@group(0) @binding(3) var<storage, read_write> g_OcclusionCounter: array<atomic<u32>>;

@fragment
fn main() -> @location(0) vec4<f32> {
    atomicAdd(&g_OcclusionCounter[0], 1u);
    return vec4<f32>(0.0);
}
