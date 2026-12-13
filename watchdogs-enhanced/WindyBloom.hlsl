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
    if(B.y<=1)return c;
    uint w,h;Bloom.GetDimensions(w,h);
    float2 px=(B.y-1)*2/float2(w,h);
    return c*.4+.15*(Bloom.Sample(S0,uv+float2(px.x,0)).rgb+Bloom.Sample(S0,uv-float2(px.x,0)).rgb+
                       Bloom.Sample(S0,uv+float2(0,px.y)).rgb+Bloom.Sample(S0,uv-float2(0,px.y)).rgb);
}
float4 main(float4 pos:SV_Position,float2 uv:uv,float2 buv:uvBloom):SV_Target{
    float3 scene=Scene.Sample(S2,uv).rgb*Exposure.Sample(S4,float2(.5,.5)).x;
    float3 bloom=bloomAt(buv)*B.x;
    float3 x=C[17].z<=0?lerp(scene,bloom,saturate(-C[17].z)):scene+bloom;
    x=pow(max(x,0)*.01,.1593017578125);
    x=saturate(pow((.8359375+18.8515625*x)/(1+18.6875*x),78.84375));
    x=(x*(C[1].x-1)+.5)*C[1].z;
    x=LUT.Sample(S3,x).rgb;
    float3 srgb=lerp(1.055*pow(abs(x),1.0/2.4)-.055,12.92*x,step(x,.0031308));
    srgb=saturate(srgb+(frac(dot(pos.xy,float2(.754878,.569840)))-.5)/255);
    x=lerp(pow((srgb+.055)/1.055,2.4),srgb/12.92,step(srgb,.04045));
    return float4(x,1-Mask.Sample(S1,uv).w);
}
