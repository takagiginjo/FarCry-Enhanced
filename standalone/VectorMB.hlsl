// FarCry VectorMB standalone: native R8G8 encoded velocity, independent depth.
// Motion decode based on HenDGS/fc5-dlss v1.1.1 Luma_PrepareInputs.hlsl.
cbuffer Settings : register(b0) { float4 Params; float4 Extra; float4 Grade; float4 Reject; float4 Native; };
Texture2D<float4> Scene : register(t0);
Texture2D<float4> Encoded : register(t1);
Texture2D<float> Depth : register(t2);
int2 pixel(float2 uv,uint2 sz) { return clamp(int2(uv*float2(sz)),int2(0,0),int2(sz)-1); }
float2 velocity(float2 uv,uint2 sz) {
    float4 sampleValue=Encoded.Load(int3(pixel(uv,sz),0));
    if(Native.x>0.5)return sampleValue.w>0.5?sampleValue.xy*Params.xy*Extra.xy:float2(0,0);
    float2 x=sampleValue.xy-0.498039216;
    float2 a=abs(x);
    float2 sg=float2(x.x>=0?1:-1,x.y>=0?1:-1);
    float2 q=2*a; q*=q; q*=q;
    float2 tail=4.83004713*x-sg*1.41502368;
    float2 decoded=float2(a.x<0.334370166?sg.x*q.x:tail.x,a.y<0.334370166?sg.y*q.y:tail.y);
    return decoded*0.1*Params.xy*Extra.xy;
}
float depthAt(float2 uv,uint2 sz) { if(Native.x>0.5)return Encoded.Load(int3(pixel(uv,sz),0)).z;return Depth.Load(int3(pixel(uv,sz),0)); }
bool validDepth(float d){return isfinite(d)&&d>=0&&(Native.x>0.5?d>0:d<=1);}
// Perspective-correct plane metric: reciprocal linear view depth is affine on a
// projected plane; native device depth already has that property.
float planeDepth(float z){return Native.x>0.5?rcp(max(z,1e-6)):z;}
float planeAt(float2 uv,uint2 ds,float fallback){
    float d=depthAt(uv,ds);return validDepth(d)?planeDepth(d):fallback;
}
float slope(float a,float b,float scale){
    // Choose a consistent one-sided derivative instead of crossing a silhouette.
    if(a*b<=0)return 0;
    return sign(a)*min(min(abs(a),abs(b)),scale*.08);
}
float2 depthSlope(float2 uv,uint2 ds,float z){
    float2 px=1.0/float2(ds);
    float scale=max(abs(z),1e-6);
    return float2(slope(z-planeAt(uv-float2(px.x,0),ds,z),planeAt(uv+float2(px.x,0),ds,z)-z,scale),
                  slope(z-planeAt(uv-float2(0,px.y),ds,z),planeAt(uv+float2(0,px.y),ds,z)-z,scale));
}
float depthConfidence(float2 uv,uint2 ds,float z,float2 grad,float2 delta,float edge){
    float d=depthAt(uv,ds);
    if(!validDepth(d))return 0;
    float q=planeDepth(d);
    float expected=z+dot(grad,delta);
    // Do not extrapolate a surface across an arbitrarily large depth discontinuity.
    expected=clamp(expected,z-abs(z)*.65,z+abs(z)*.65);
    float residual=abs(q-expected)/max(max(abs(expected),abs(q)),1e-6);
    float strength=Reject.x*(1+.65*edge*saturate(Reject.w));
    return lerp(1,1-smoothstep(.025,.13,residual*max(1,strength)),saturate(strength));
}
float motionConfidence(float2 q,float2 v){
    if(!all(isfinite(q)))return 0;
    float a=length(v),b=length(q);
    // Compare the actual vector direction and scale, not quantized component deltas.
    // Mild changes in speed on a continuous perspective surface are expected.
    float unit=max(Params.y/1080,0.001);
    float diff=length(q-v)/max(max(a,b),3*unit);
    float weight=1-smoothstep(.28,.95,diff*max(1,Reject.y));
    return lerp(1,weight,saturate(Reject.y));
}
// Independent silhouette guard, only with native linear depth. Large relative
// depth gaps identify potential foreground/background mixing without assuming
// a weapon rectangle, absolute depth units, or a particular material ID.
float silhouetteWeight(float2 uv,uint2 ds,float centerZ,float2 centerUV){
    if(Native.x<.5||Native.y<=0)return 1;
    float q=depthAt(uv,ds);
    if(!validDepth(q))return 1-saturate(Native.y);
    float ratio=max(centerZ,q)/max(min(centerZ,q),1e-6);
    float separation=smoothstep(1.7,3.0,ratio);
    // Restore limited cross-layer coverage near a silhouette, rather than
    // forcing a binary cutout. Farther taps retain nearly full protection.
    // The feather is measured in output pixels at 1080p reference scale.
    float softness=saturate(Native.z);
    float dist=length((uv-centerUV)*Params.xy)/max(Params.y/1080,.001);
    float feather=1-smoothstep(.5,3.0,dist);
    float nearWeight=q<centerZ?.48:.36;
    float residual=softness*lerp(.035,nearWeight,feather);
    return 1-saturate(Native.y)*separation*(1-residual);
}
float3 filteredScene(float2 uv,uint2 sceneSize,uint2 depthSize,float plane,float2 grad,float2 centerUV,float edge,float centerZ,float3 fallback,out float silhouetteCoverage){
    // Manual bilinear sampling avoids dependency on any game sampler state.
    // Reject individual bilinear contributors across depth boundaries.
    float2 f=uv*float2(sceneSize)-.5;
    int2 base=int2(floor(f));float2 t=frac(f);
    float3 sum=0;float weight=0;silhouetteCoverage=0;
    [unroll]for(int y=0;y<2;++y){
        [unroll]for(int x=0;x<2;++x){
            int2 p=clamp(base+int2(x,y),int2(0,0),int2(sceneSize)-1);
            float2 puv=(float2(p)+.5)/float2(sceneSize);
            float w=(x?t.x:1-t.x)*(y?t.y:1-t.y);
            // Nearest tap already passed the full depth test. Extra subpixel
            // protection only matters around geometry discontinuities.
            if(Reject.w>0.001&&Reject.x>0.001&&edge>0.08)
                w*=depthConfidence(puv,depthSize,plane,grad,(puv-centerUV)*float2(depthSize),edge);
            float guard= silhouetteWeight(puv,depthSize,centerZ,centerUV);
            silhouetteCoverage+=w*guard;
            w*=guard;
            sum+=Scene.Load(int3(p,0)).rgb*w;weight+=w;
        }
    }
    if(Native.x<.5||Native.y<=0)silhouetteCoverage=1;
    return weight>1e-5?sum/weight:fallback;
}
float4 Blur(float4 pos){
    int2 p=int2(pos.xy);
    float4 center=Scene.Load(int3(p,0));
    if(Params.w>4.5){
        if(abs(pos.x-Params.x*.5)<24&&pos.y>=12&&pos.y<24)return float4(0,1,0,center.a);
        return center;
    }
    if(Params.w<.5)return center;
    uint mw,mh,dw,dh;Encoded.GetDimensions(mw,mh);Depth.GetDimensions(dw,dh);
    if(!mw||!mh||!dw||!dh)return center;
    uint2 ms=uint2(mw,mh),ds=uint2(dw,dh),ss=uint2(Params.xy);
    float2 uv=pos.xy/Params.xy;
    float2 v=velocity(uv,ms);
    if(!all(isfinite(v)))return center;
    float speed=length(v);
    if(Params.w>1.5&&Params.w<2.5){
        float2 q=v/max(Params.y/1080,.001);
        return float4(float3(.5+.5*clamp(q/16,-1,1),saturate(length(q)/32))*smoothstep(.2,1,length(q)),center.a);
    }
    float z=depthAt(uv,ds);
    if(!validDepth(z))return center;
    if(Params.w>2.5&&Params.w<3.5){float d=Native.x>.5?saturate(log2(1+z)/16):z;return float4(d.xxx,center.a);}
    float cap=Extra.z*Params.y/1080;
    float2 travel=v*min(1,cap/max(speed,.001))*saturate(Params.z);
    float distance=length(travel);
    if(distance<.35&&Params.w<3.5)return center;
    float plane=planeDepth(z);
    float2 grad=Reject.x>0?depthSlope(uv,ds,plane):float2(0,0);
    float2 px=1.0/float2(ds);
    float edge=0;
    if(Reject.w>0&&Reject.x>0){
        float scale=max(abs(plane),1e-6);
        float ex=abs(planeAt(uv+float2(px.x,0),ds,plane)-plane-grad.x)/scale;
        float ey=abs(planeAt(uv+float2(0,px.y),ds,plane)-plane-grad.y)/scale;
        float nx=abs(planeAt(uv-float2(px.x,0),ds,plane)-plane+grad.x)/scale;
        float ny=abs(planeAt(uv-float2(0,px.y),ds,plane)-plane+grad.y)/scale;
        edge=smoothstep(.025,.15,max(max(ex,ey),max(nx,ny)));
    }
    // 32 evenly spaced midpoint samples over a continuous shutter interval.
    // Do not terminate a side because one sample crosses a different surface.
    float3 sum=0;float total=0,possible=0,baseAccepted=0;
    [loop]for(int i=0;i<32;++i){
        float t=(i+.5)/32.0-.5;
        float2 q=uv+travel*t/Params.xy;
        if(any(q<=0)||any(q>=1))continue;
        // Mild tent exposure, not a heavily center-weighted smear.
        float kernel=1-.35*abs(t)*2;
        possible+=kernel;
        float d=depthConfidence(q,ds,plane,grad,(q-uv)*float2(ds),edge);
        float m=motionConfidence(velocity(q,ms),v);
        float weight=d*m;
        if(weight<.001)continue;
        float silhouetteCoverage;
        float3 tap=filteredScene(q,ss,ds,plane,grad,uv,edge,z,center.rgb,silhouetteCoverage);
        // Color is only a secondary clue at ambiguous geometry boundaries.
        // Ordinary texture details must blur even if their contrast is high.
        float3 delta=abs(tap-center.rgb),hi=max(abs(tap),abs(center.rgb));
        float contrast=max(delta.r,max(delta.g,delta.b))/max(.12,max(hi.r,max(hi.g,hi.b)));
        float uncertain=saturate((1-min(d,m))*.8+edge*.2);
        float cw=1-.65*saturate(Reject.z*.5)*uncertain*smoothstep(.35,.9,contrast);
        weight*=cw*kernel;
        baseAccepted+=weight;
        // Normalize remaining same-layer contributors. The separate guard does
        // not globally shorten the shutter or change the ordinary coverage fade.
        weight*=silhouetteCoverage;
        sum+=tap*weight;total+=weight;
    }
    float accepted=saturate(baseAccepted/max(possible,.001));
    if(Params.w>3.5){float actual=saturate(total/max(possible,.001));return float4(1-actual,actual,0,center.a);}
    if(total<.001)return center;
    // Fade only if the usable shutter interval is extremely sparse. No blanket
    // per-pixel edge veto, double attenuation or fixed 85% blend ceiling.
    float coverage=smoothstep(.06,.40,accepted);
    float amount=smoothstep(.35,1.5,distance)*coverage;
    return float4(lerp(center.rgb,sum/total,amount),center.a);
}

// Rockport-inspired SDR look, not a recreation of the earlier NFS preset.
// Work in the stored UNORM code values; no assumption about scene-linear encoding.
float3 Rockport(float3 rgb,float strength) {
    float3 c=saturate(rgb);
    float l=dot(c,float3(0.2126,0.7152,0.0722));
    float3 grade=lerp(l.xxx,c,Grade.x);
    float shadow=1.0-smoothstep(0.10,0.67,l);
    float mid=smoothstep(0.08,0.35,l)*(1.0-smoothstep(0.65,0.95,l));
    grade*=1.0+shadow*Grade.z*float3(0.12,0.02,-0.10);
    grade+=mid*Grade.z*float3(0.015,-0.004,0.010);
    grade=saturate(grade);
    // Soft contrast curve with a lifted toe and unchanged white point.
    float3 curve=grade*grade*(3.0-2.0*grade);
    grade=lerp(grade,curve,Grade.y);
    grade=pow(saturate(grade),1.0+Grade.w*1.5);
    grade=max(grade,0.0);
    return lerp(rgb,saturate(grade),saturate(strength));
}
float4 main(float4 pos:SV_Position):SV_Target {
    float4 color=Blur(pos);
    if(Params.w<1.5&&Extra.w>0.0)color.rgb=Rockport(color.rgb,Extra.w);
    return color;
}
