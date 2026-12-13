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
    if(B.y<=1)return c;
    uint w,h;Bloom.GetDimensions(w,h);
    float2 px=(B.y-1)*2/float2(w,h);
    return c*.4+.15*(Bloom.Sample(S0,uv+float2(px.x,0)).rgb+Bloom.Sample(S0,uv-float2(px.x,0)).rgb+
                       Bloom.Sample(S0,uv+float2(0,px.y)).rgb+Bloom.Sample(S0,uv-float2(0,px.y)).rgb);
}
float4 main(float4 u:TEXCOORD0,float2 v:TEXCOORD1,float4 pos:SV_Position):SV_Target{
    float3 a=bloomAt(v);
    float l=dot(a,float3(.2125,.7154,.0721));
    a*=saturate((l-C[13].y)/max(l,1e-6))*C[13].z;
    float e=Exposure.Sample(S4,float2(.5,.5)).x;
    float3 x=Scene.Sample(S2,u.xy).rgb*e+(a+bloomAt(u.zw))*B.x;
    float3 num=x*(x*C[3].x+C[3].y)+C[3].z;
    float3 den=x*(x*C[3].x+C[3].w)+C[14].x;
    x=sqrt(max(0,(num/den+C[14].y)*C[14].z));
    x=(x*(C[1].x-1)+.5)*C[1].z;
    return float4(LUT.Sample(S3,x).rgb,1-Mask.Sample(S1,u.xy).w);
}
