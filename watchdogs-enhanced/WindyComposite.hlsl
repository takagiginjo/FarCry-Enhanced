// Windy City FD0F3B06 composite, preserving its speed/gear vignette.
cbuffer Native : register(b0){float4 M[43];}
cbuffer Settings : register(b13){float4 P;float4 G;float4 B;}
Texture2D<float4> Blur : register(t0);
Texture2D<float4> Scene : register(t1);
SamplerState SB : register(s0);
SamplerState SC : register(s1);
float4 main(float4 pos:SV_Position,float2 uv:uv_color):SV_Target{
    float4 c=Scene.Sample(SC,uv),b=Blur.Sample(SB,uv);
    float4 r=lerp(c,b,b.a);
    float vignette=1-.75*length(uv*2-1);
    r.rgb=lerp(r.rgb,r.rgb*vignette*1.6,saturate(.25*M[41].z+.75*M[42].y));
    float3 orig=r.rgb;
    float3 x=saturate(orig);
    float l=dot(x,float3(.2126,.7152,.0722));
    x=lerp(l.xxx,x,G.y);
    x=lerp(x,x*x*(3-2*x),G.z);
    x=saturate(x+float3(.06,.008,-.06)*G.w*(1-.5*l));
    r.rgb=lerp(orig,x,saturate(G.x));
    return r;
}
