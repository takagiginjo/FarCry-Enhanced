// FarCry Enhanced v0.1.3: shutter-scaled radius, contrast protection, velocity diagnostic.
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
// Relative device-depth comparison: no assumptions about projection near/far.
// Conservative at silhouettes, including near-zero reversed-Z sky.
float DepthConfidence(float a, float b)
{
    if (!isfinite(a) || !isfinite(b) || a < 0 || a > 1 || b < 0 || b > 1) return 0;
    float rel = abs(a-b) / max(max(abs(a),abs(b)),0.00001);
    return 1.0-smoothstep(0.012,0.035,rel);
}
float VelocityConfidence(float2 a, float2 b)
{
    if (!all(isfinite(a)) || !all(isfinite(b))) return 0;
    float sa=length(a), sb=length(b);
    float tolerance=max(1.0,0.20*max(sa,sb));
    float weight=1.0-smoothstep(tolerance*0.45,tolerance,length(a-b));
    // Reject opposite/near-perpendicular motion and stationary/fast transitions.
    if (max(sa,sb)>2.0 && min(sa,sb)<0.5) return 0;
    if (min(sa,sb)>1.0)
        weight *= smoothstep(0.75,0.95,dot(a,b)/max(sa*sb,0.0001));
    return weight;
}
float SurfaceConfidence(float2 uv, uint2 size, float z0, float2 v0)
{
    int2 q=RenderPixel(uv,size);
    float z=Depth.Load(int3(q,0));
    float dw=DepthConfidence(z0,z);
    if(dw<=0.001) return 0;
    float2 vv=VelocityUV(uv,size)*ResolveParams.xy;
    return dw*VelocityConfidence(v0,vv);
}
// Contrast protection supplements coarse depth and velocity; never expands a tap's footprint.
float ColorConfidence(float3 a, float3 b)
{
    float3 aa=abs(a), bb=abs(b);
    float scale=max(max(max(aa.r,aa.g),aa.b),max(max(bb.r,bb.g),bb.b));
    float3 delta=abs(a-b);
    float contrast=max(max(delta.r,delta.g),delta.b)/max(scale,0.12);
    return 1.0-smoothstep(0.35,0.85,contrast);
}
float3 ResolveVector(float4 position)
{
    int2 p=int2(position.xy);
    float3 center=Resolved.Load(int3(p,0)).rgb;
    if(ResolveParams.w<0.5) return center;
    uint mw,mh,dw,dh;
    Motion.GetDimensions(mw,mh); Depth.GetDimensions(dw,dh);
    if(mw==0 || mh==0 || mw!=dw || mh!=dh) return center;
    uint2 size=uint2(mw,mh);
    float2 uv=position.xy/ResolveParams.xy;
    float2 v=VelocityUV(uv,size);
    if(!all(isfinite(v))) return center;
    float2 vpx=v*ResolveParams.xy;
    if(ResolveParams.w>1.5)
    {
        // Black = stationary; red/green = signed horizontal/vertical; blue = speed.
        float2 diagnostic=vpx/max(ResolveParams.y/1080.0,0.001);
        float speed1080=length(diagnostic);
        float2 signedColor=0.5+0.5*clamp(diagnostic/16.0,-1.0,1.0);
        return float3(signedColor,saturate(speed1080/32.0))*smoothstep(0.1,1.0,speed1080);
    }
    if(ResolveParams.z<=0) return center;
    float z0=Depth.Load(int3(RenderPixel(uv,size),0));
    if(!isfinite(z0) || z0<0 || z0>1) return center;
    float speed=length(vpx)*saturate(ResolveParams.z);
    if(speed<0.5) return center;
    // The source vectors may be dilated from half render resolution.
    // Avoid propagating a coarse velocity across thin geometry/silhouettes.
    float2 texel=1.0/float2(size);
    float edge=1.0;
    edge=min(edge,SurfaceConfidence(uv+float2(texel.x,0),size,z0,vpx));
    edge=min(edge,SurfaceConfidence(uv-float2(texel.x,0),size,z0,vpx));
    edge=min(edge,SurfaceConfidence(uv+float2(0,texel.y),size,z0,vpx));
    edge=min(edge,SurfaceConfidence(uv-float2(0,texel.y),size,z0,vpx));
    if(edge<0.1) return center;
    float edgeFade=smoothstep(0.1,0.8,edge);
    // Cap full-frame velocity BEFORE shutter multiplication so reducing shutter
    // remains effective even for high-magnitude/dilated engine vectors.
    float fullSpeed=length(vpx);
    float cap=min(MotionParams.w,24.0*ResolveParams.y/1080.0);
    float2 travel=v*min(1.0,cap/max(fullSpeed,0.001))*saturate(ResolveParams.z)*edgeFade;
    if(length(travel*ResolveParams.xy)<0.5) return center;
    // 32 candidate taps, marched from center out in two independent directions.
    // Stop at the first disocclusion rather than sampling through an occluder.
    float3 accum=center*4.0;
    float total=4.0;
    [unroll] for(int side=0;side<2;++side)
    {
        float direction=side==0?-1.0:1.0;
        [loop] for(int i=1;i<=16;++i)
        {
            float offset=direction*0.5*(float(i)/16.0);
            float2 sampleUV=uv+travel*offset;
            if(any(sampleUV<=0.0)||any(sampleUV>=1.0)) break;
            // Validate actual color texel, not only the unsnapped UV; point loads
            // avoid mixing unrelated foreground/background through bilinear color.
            int2 colorPixel=clamp(int2(sampleUV*ResolveParams.xy),int2(0,0),int2(ResolveParams.xy)-1);
            float2 colorUV=(float2(colorPixel)+0.5)/ResolveParams.xy;
            float conf=SurfaceConfidence(colorUV,size,z0,vpx);
            if(conf<0.15) break;
            float3 tap=Resolved.Load(int3(colorPixel,0)).rgb;
            float contrast=ColorConfidence(center,tap);
            if(contrast<0.08) break;
            float weight=conf*contrast*(1.0-abs(offset)*1.5);
            accum+=tap*weight;
            total+=weight;
        }
    }
    return lerp(center,accum/total,edgeFade*0.85);
}
float4 resolve_sdr_ps(float4 position : SV_Position) : SV_Target
{
    return float4(ResolveVector(position),1.0);
}
float4 resolve_scrgb_ps(float4 position : SV_Position) : SV_Target
{
    float3 color=ResolveVector(position);
    return float4(ResolveParams.w>1.5?color:mul(FC5_2020_TO_709,color),1.0);
}
