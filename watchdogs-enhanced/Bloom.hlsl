#include "ColorGrade.hlsli"
// Reconstructed native 6E94A097: retain exposure, filmic curve, LUT and mask.
cbuffer Native:register(b0){float4 C[15];}
cbuffer Settings:register(b13){float4 P;float4 G;float4 B;}
Texture2D<float4> Bloom:register(t0);
Texture2D<float4> Mask:register(t1);
Texture2D<float4> Scene:register(t2);
Texture3D<float4> LUT:register(t3);
Texture2D<float4> Exposure:register(t4);
SamplerState S0:register(s0);
SamplerState S1:register(s1);
SamplerState S2:register(s2);
SamplerState S3:register(s3);
SamplerState S4:register(s4);
float3 bloomAt(float2 uv){
    float3 c=Bloom.Sample(S0,uv).rgb;
    if(B.y<=1&&B.z<=0)return c;
    uint w,h;Bloom.GetDimensions(w,h);
    float2 px=(max(B.y-1,0)*2+B.z*2)/float2(w,h);
    float3 cross=c*.4+.15*(Bloom.Sample(S0,saturate(uv+float2(px.x,0))).rgb+Bloom.Sample(S0,saturate(uv-float2(px.x,0))).rgb+
                       Bloom.Sample(S0,saturate(uv+float2(0,px.y))).rgb+Bloom.Sample(S0,saturate(uv-float2(0,px.y))).rgb);
    if(B.z<=0)return cross;
    float3 wide=c*.2;
    [unroll]for(int i=0;i<4;i++){
        float2 d=float2(i%2==0?-1:1,i<2?-1:1);
        wide+=.12*Bloom.Sample(S0,saturate(uv+d*px*1.4)).rgb;
    }
    wide+=.08*(Bloom.Sample(S0,saturate(uv+float2(px.x*2.5,0))).rgb+Bloom.Sample(S0,saturate(uv-float2(px.x*2.5,0))).rgb+
               Bloom.Sample(S0,saturate(uv+float2(0,px.y*2.5))).rgb+Bloom.Sample(S0,saturate(uv-float2(0,px.y*2.5))).rgb);
    return lerp(cross,wide,saturate(B.z));
}
float3 lensScene(float2 uv){
    float3 c=Scene.Sample(S2,uv).rgb;
    if(B.w<=0)return c;
    uint w,h;Scene.GetDimensions(w,h);float2 size=float2(w,h);
    float2 r=uv*2-1;
    float fade=saturate(min(min(uv.x,1-uv.x)*w,min(uv.y,1-uv.y)*h)/4);
    float2 shift=r*dot(r,r)*B.w*1.5*h/1080/size*fade;
    c.r=Scene.Sample(S2,saturate(uv+shift)).r;
    c.b=Scene.Sample(S2,saturate(uv-shift)).b;
    return c;
}
float4 main(float4 u:TEXCOORD0,float2 v:TEXCOORD1,float4 pos:SV_Position):SV_Target{
    float3 a=bloomAt(v);
    float l=dot(a,float3(.2125,.7154,.0721));
    a*=saturate((l-C[13].y)/max(l,1e-6))*C[13].z;
    float e=Exposure.Sample(S4,float2(.5,.5)).x;
    float3 x=lensScene(u.xy)*e+(a+bloomAt(u.zw))*B.x;
    float3 num=x*(x*C[3].x+C[3].y)+C[3].z;
    float3 den=x*(x*C[3].x+C[3].w)+C[14].x;
    x=sqrt(max(0,(num/den+C[14].y)*C[14].z));
    x=(x*(C[1].x-1)+.5)*C[1].z;
    return float4(GughechGrade(LUT.Sample(S3,x).rgb,G),1-Mask.Sample(S1,u.xy).w);
}
