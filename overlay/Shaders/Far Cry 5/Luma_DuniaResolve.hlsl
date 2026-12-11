// FarCry Enhanced: experimental post-DLSS vector blur.
// Based on HenDGS Far Cry 5 DLSS / Luma Framework by Filippo Tarpini.
#include "HDR_Color.hlsl"
cbuffer ResolveCB : register(b0)
{
    float4 ResolveParams;
    float4 MotionParams;
};
Texture2D<float4> Resolved : register(t0);
Texture2D<float2> Motion : register(t1);
Texture2D<float> Depth : register(t2);
SamplerState ColorSampler : register(s0);
int2 RenderPixel(float2 uv, uint2 size)
{
    return clamp(int2(uv * float2(size)), int2(0,0), int2(size)-1);
}
float2 VelocityUV(float2 uv, uint2 size)
{
    return Motion.Load(int3(RenderPixel(uv,size),0)) * MotionParams.xy / float2(size);
}
float3 ResolveVector(float4 position)
{
    int2 p = int2(position.xy);
    float3 center = Resolved.Load(int3(p,0)).rgb;
    if (ResolveParams.w < 0.5) return center;
    uint mw,mh,dw,dh;
    Motion.GetDimensions(mw,mh); Depth.GetDimensions(dw,dh);
    if (mw == 0 || mh == 0 || mw != dw || mh != dh) return center;
    uint2 size = uint2(mw,mh);
    float2 uv = position.xy / ResolveParams.xy;
    float2 v = VelocityUV(uv,size);
    if (!all(isfinite(v))) return center;
    if (ResolveParams.w > 1.5)
    {
        float2 px = v * ResolveParams.xy;
        return float3(saturate(0.5 + px.x/64.0), saturate(0.5 + px.y/64.0), saturate(length(px)/32.0));
    }
    float2 travel = v * saturate(ResolveParams.z);
    float pixels = length(travel * ResolveParams.xy);
    if (pixels < 0.5) return center;
    travel *= min(1.0, MotionParams.w / max(pixels,0.001));
    float z0 = Depth.Load(int3(RenderPixel(uv,size),0));
    if (!isfinite(z0)) return center;
    float3 accum = 0; float total = 0;
    [loop] for (int i=0;i<32;++i)
    {
        float offset = ((i+0.5)/32.0)-0.5;
        float2 sampleUV = uv + travel * offset;
        if (any(sampleUV <= 0) || any(sampleUV >= 1)) continue;
        int2 q = RenderPixel(sampleUV,size);
        float z = Depth.Load(int3(q,0));
        float2 vv = VelocityUV(sampleUV,size);
        if (!isfinite(z) || !all(isfinite(vv))) continue;
        float dz = abs(z-z0) / max(max(abs(z),abs(z0)),0.001);
        float depthWeight = 1.0-smoothstep(MotionParams.z*0.5, MotionParams.z, dz);
        float velDelta = length((vv-v)*ResolveParams.xy);
        float velLimit = max(2.0,0.45*length(v*ResolveParams.xy));
        float velWeight = 1.0-smoothstep(velLimit*0.5,velLimit,velDelta);
        float weight = depthWeight*velWeight*(1.0-abs(offset));
        if (weight <= 0.001) continue;
        accum += Resolved.SampleLevel(ColorSampler,sampleUV,0).rgb*weight;
        total += weight;
    }
    return total > 0.001 ? accum/total : center;
}
float4 resolve_sdr_ps(float4 position : SV_Position) : SV_Target
{
    return float4(ResolveVector(position),1.0);
}
float4 resolve_scrgb_ps(float4 position : SV_Position) : SV_Target
{
    float3 color = ResolveVector(position);
    return float4(ResolveParams.w > 1.5 ? color : mul(FC5_2020_TO_709,color),1.0);
}
