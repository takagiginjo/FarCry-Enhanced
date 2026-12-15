#include "PostCommon.hlsli"
cbuffer PostSettings:register(b13){float4 P;float4 G;float4 Q;}
Texture2D<float4> Color:register(t0);
Texture2D<float2> Motion:register(t1);
Texture2D<float> Depth:register(t2);
SamplerState LinearClamp:register(s0);
float4 main(float4 pos:SV_Position,float2 uv:TEXCOORD0):SV_Target{
 uint w,h;Color.GetDimensions(w,h);
 float4 c=Color.SampleLevel(LinearClamp,uv,0);
 c.rgb=KyratPost(Color,Motion,Depth,LinearClamp,uv,float2(w,h),float2(1,1),P,G,c.rgb,Q.x);
 return c;
}

// The native VS retains its original positions but its source UVs are no longer valid for SR.
float4 CopySR(float4 pos:SV_Position):SV_Target{
 uint w,h;Color.GetDimensions(w,h);
 return Color.Load(int3(clamp(int2(pos.xy),0,int2(w,h)-1),0));
}
