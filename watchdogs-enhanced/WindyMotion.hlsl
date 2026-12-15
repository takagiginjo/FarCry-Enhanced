// Windy City F107EB20 / 65F52AC1: matching named interpolants.
// Retain the engine's projection and object-motion decoding.
// Render at source resolution; no temporal-history changes.
cbuffer Viewport : register(b0){float4 V[16];}
cbuffer PostFxMotionBlur : register(b1){float4 M[43];}
cbuffer Settings : register(b13){float4 P;float4 G;float4 B;}
Texture2D<float4> Depth : register(t0);
Texture2D<float4> Scene : register(t1);
Texture2D<float4> Velocity : register(t2);
SamplerState SD : register(s0);
SamplerState SC : register(s1);
SamplerState SV : register(s2);
float4 main(float4 pos:SV_Position,float2 uv:uv_color,float3 ray:positionCS,float3 clip:projPos):SV_Target{
    float4 center=Scene.SampleLevel(SC,uv,0);
    float d=Depth.SampleLevel(SD,uv,0).x;
    float2 dz=float2(d,1);
    float z=dot(dz,V[14].zw)/dot(dz,V[15].zw)/ray.z;
    float4 view=float4(ray*z,1);
    float4 world=float4(dot(view,M[0]),dot(view,M[1]),dot(view,M[2]),1);
    float4 prev=float4(dot(world,M[10]),dot(world,M[11]),dot(world,M[12]),1);
    float pw=max(dot(prev,M[9]),.0001);
    float2 old=float2(dot(prev,M[6]),dot(prev,M[7]))/pw;
    old/=max(1,max(abs(old.x),abs(old.y))*.5);
    float2 cam=(clip.xy/clip.z-old)*float2(1,-1);
    float2 object=Velocity.SampleLevel(SV,uv,0).xy;
    if(object.x>1)object.x-=2;
    // Native camera vector is in NDC; object vectors are in UV.
    float2 v=object.y!=-1?object:cam*.5;
    if(!all(isfinite(v)))return float4(center.rgb,0);
    uint w,h;Scene.GetDimensions(w,h);
    float2 size=float2(w,h);
    float2 travel=v*size*saturate(P.x);
    float len=length(travel);
    travel*=min(1,P.y/max(len,.001));
    len=length(travel);
    if(len<.25)return float4(center.rgb,0);
    float3 sum=0;float total=0;
    int samples=P.w>=.5?24:16;
    [loop]for(int i=0;i<samples;++i){
       float t=(i+.5)/float(samples)-.5;
       float2 q=uv+t*travel/size;
       if(any(q<0)||any(q>1))continue;
       float4 c=Scene.SampleLevel(SC,q,0);
       float weight=(1-.25*abs(t)*2)*(1-saturate(P.z)*smoothstep(.02,.20,abs(c.a-center.a)));
       sum+=c.rgb*weight;total+=weight;
    }
    return float4(total>.0001?sum/total:center.rgb,smoothstep(.25,1.5,len));
}
