// Reconstructed from observed resource bindings and math of the native bloom passes.
cbuffer NativeBloom:register(b13){float4 Controls;};
cbuffer OriginalBloom:register(b0){float4 nativeParams[13];};
Texture2D<float4> B0:register(t0);Texture2D<float4> B1:register(t1);
Texture2D<float4> B2:register(t2);Texture2D<float4> B3:register(t3);
Texture2D<float4> Dirt:register(t4);SamplerState ClampSampler:register(s0);
struct Input {float4 pos:SV_Position;float2 uv:TEXCOORD0;};
float4 Combine(Input i):SV_Target {
    float2 uv=i.uv;uint w,h;
    float3 sum=B0.SampleLevel(ClampSampler,uv,0).rgb+B1.SampleLevel(ClampSampler,uv,0).rgb;
    B2.GetDimensions(w,h);float2 a=float2(0,.25/max(1,h));
    sum+=.4*(B2.SampleLevel(ClampSampler,uv-a,0).rgb+B2.SampleLevel(ClampSampler,uv+a,0).rgb);
    B3.GetDimensions(w,h);a=float2(0,.25/max(1,h));
    sum+=.4*(B3.SampleLevel(ClampSampler,uv-a,0).rgb+B3.SampleLevel(ClampSampler,uv+a,0).rgb);
    float4 c=nativeParams[12];
    sum+=max(sum+c.y,0)*c.z*Dirt.SampleLevel(ClampSampler,uv,0).rgb;
    return float4(sum*c.w*Controls.x,0);
}
float3 tap(float2 uv){return clamp(B0.SampleLevel(ClampSampler,uv,0).rgb,0,65000);}
float4 Gaussian(Input i,float2 axis){
    uint w,h;B0.GetDimensions(w,h);float2 s=axis*Controls.y/float2(w,h);
    float3 col=tap(i.uv)*.216106;
    col+=(tap(i.uv-s)+tap(i.uv+s))*.190713;
    col+=(tap(i.uv-2*s)+tap(i.uv+2*s))*.131075;
    col+=(tap(i.uv-3*s)+tap(i.uv+3*s))*.070159;
    if(Controls.z>0){
        float3 wide=tap(i.uv)*.20;
        wide+=(tap(i.uv-2*s)+tap(i.uv+2*s))*.18;
        wide+=(tap(i.uv-4*s)+tap(i.uv+4*s))*.13;
        wide+=(tap(i.uv-6*s)+tap(i.uv+6*s))*.09;
        col=lerp(col,wide,saturate(Controls.z));
    }
    return float4(col,0);
}
float4 Horizontal(Input i):SV_Target{return Gaussian(i,float2(1,0));}
float4 Vertical(Input i):SV_Target{return Gaussian(i,float2(0,1));}
