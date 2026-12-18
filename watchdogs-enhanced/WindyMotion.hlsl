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
    // Reconstruct per-tap camera vectors from interpolant derivatives.
    float3 rayDx=ddx(ray),rayDy=ddy(ray),clipDx=ddx(clip),clipDy=ddy(clip);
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
    int samples=P.w>=.5?16:8;
    [loop]for(int i=0;i<samples;++i){
       float t=(i+.5)/float(samples)-.5;
       float2 q=uv+t*travel/size;
       if(any(q<0)||any(q>1))continue;
       float4 c=Scene.SampleLevel(SC,q,0);
       float2 tp=(q-uv)*size;
       float3 tr=ray+rayDx*tp.x+rayDy*tp.y;
       float3 tc=clip+clipDx*tp.x+clipDy*tp.y;
       float td=Depth.SampleLevel(SD,q,0).x;
       float2 tdz=float2(td,1);
       float den=dot(tdz,V[15].zw)*tr.z;
       float2 tv=Velocity.SampleLevel(SV,q,0).xy;
       if(tv.x>1)tv.x-=2;
       bool valid=all(isfinite(tv));
       if(tv.y==-1){
           if(abs(den)>1e-6&&abs(tc.z)>1e-6){
               float tz=dot(tdz,V[14].zw)/den;
               float4 tview=float4(tr*tz,1);
               float4 tworld=float4(dot(tview,M[0]),dot(tview,M[1]),dot(tview,M[2]),1);
               float4 tprev=float4(dot(tworld,M[10]),dot(tworld,M[11]),dot(tworld,M[12]),1);
               float tpw=max(dot(tprev,M[9]),.0001);
               float2 told=float2(dot(tprev,M[6]),dot(tprev,M[7]))/tpw;
               told/=max(1,max(abs(told.x),abs(told.y))*.5);
               tv=(tc.xy/tc.z-told)*float2(.5,-.5);
               valid=all(isfinite(tv));
           } else valid=false;
       }
       float2 cv=v*size, nv=tv*size;
       float tolerance=1.5+.20*max(length(cv),length(nv));
       float adaptive=valid?1-smoothstep(tolerance,3*tolerance,length(nv-cv)):1;
       float weight=(1-.9*abs(t))*adaptive*(1-saturate(P.z)*smoothstep(.02,.20,abs(c.a-center.a)));
       sum+=c.rgb*weight;total+=weight;
    }
    return float4(total>.0001?sum/total:center.rgb,smoothstep(.25,1.5,len));
}
