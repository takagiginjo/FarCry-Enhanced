#include "ColorGrade.hlsli"
// Windy City 87A99298: retain native PQ LUT mapping, dither, linear output.
cbuffer Native:register(b0){float4 C[18];}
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
float4 main(float4 pos:SV_Position,float2 uv:uv,float2 buv:uvBloom):SV_Target{
    float3 scene=lensScene(uv)*Exposure.Sample(S4,float2(.5,.5)).x;
    float3 bloom=bloomAt(buv)*B.x;
    float3 x=C[17].z<=0?lerp(scene,bloom,saturate(-C[17].z)):scene+bloom;
    x=pow(max(x,0)*.01,.1593017578125);
    x=saturate(pow((.8359375+18.8515625*x)/(1+18.6875*x),78.84375));
    x=(x*(C[1].x-1)+.5)*C[1].z;
    x=GughechGrade(LUT.Sample(S3,x).rgb,G);
    float3 srgb=lerp(1.055*pow(abs(x),1.0/2.4)-.055,12.92*x,step(x,.0031308));
    srgb=saturate(srgb+(frac(dot(pos.xy,float2(.754878,.569840)))-.5)/255);
    x=lerp(pow((srgb+.055)/1.055,2.4),srgb/12.92,step(srgb,.04045));
    return float4(x,1-Mask.Sample(S1,uv).w);
}
