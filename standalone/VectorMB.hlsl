// FarCry VectorMB standalone: native R8G8 encoded velocity, independent depth.
// Motion decode based on HenDGS/fc5-dlss v1.1.1 Luma_PrepareInputs.hlsl.
cbuffer Settings : register(b0) { float4 Params; float4 Extra; float4 Grade; float4 Reject; float4 Native; float4 Quality; };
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
    if(Quality.y<0.5)return 1;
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
// FC4-inspired near-geometry guard. FC5's own device-depth is reverse-Z
// (sky = zero); always use the independently captured device depth even when
// the full-resolution motion texture carries linear depth. No absolute FC4
// .111 boundary: use a gradual near-depth gate plus relative discontinuity.
float rawDepthAt(float2 uv,uint2 ds){return Depth.Load(int3(pixel(uv,ds),0));}
float weaponConfidence(float a,float b,float2 v,float2 q){
    [branch] if(Native.w<=0)return 1;
    if(!isfinite(a)||!isfinite(b)||a<0||b<0||a>1||b>1)return 0;
    float nearWeight=smoothstep(.035,.12,max(a,b));
    if(nearWeight<.001)return 1;
    float gap=abs(a-b)/max(max(a,b),1e-6);
    float unit=max(Params.y/1080,.001),speed=length(v)/unit;
    float mismatch=length(q-v)/unit;
    float disagreement=smoothstep(1.5+.22*speed,4+.65*speed,mismatch);
    float boundary=smoothstep(.08,.30,gap);
    float cross=smoothstep(.015,.08,gap)*smoothstep(.03,.12,abs(a-b));
    return 1-saturate(Native.w)*nearWeight*max(cross,boundary*disagreement);
}
// Subpixel radial lens dispersion in scene samples, before shutter integration.
// No displacement at the centre; edge taper avoids sampling beyond the frame.
float3 lensSample(int2 p,uint2 sz){
    float3 c=Scene.Load(int3(p,0)).rgb;
    [branch]if(Native.z<=0 || Params.w>1.5)return c;
    float2 uv=(float2(p)+.5)/float2(sz);
    float2 r=uv*2-1;
    float fade=saturate(min(min(uv.x,1-uv.x)*sz.x,min(uv.y,1-uv.y)*sz.y)/4);
    float2 shift=r*dot(r,r)*Native.z*1.5*Params.y/1080*fade;
    float2 f=float2(p)+shift;
    int2 a=int2(floor(f));float2 t=frac(f);int2 hi=int2(sz)-1;
    c.r=lerp(lerp(Scene.Load(int3(clamp(a,0,hi),0)).r,Scene.Load(int3(clamp(a+int2(1,0),0,hi),0)).r,t.x),
             lerp(Scene.Load(int3(clamp(a+int2(0,1),0,hi),0)).r,Scene.Load(int3(clamp(a+1,0,hi),0)).r,t.x),t.y);
    f=float2(p)-shift;a=int2(floor(f));t=frac(f);
    c.b=lerp(lerp(Scene.Load(int3(clamp(a,0,hi),0)).b,Scene.Load(int3(clamp(a+int2(1,0),0,hi),0)).b,t.x),
             lerp(Scene.Load(int3(clamp(a+int2(0,1),0,hi),0)).b,Scene.Load(int3(clamp(a+1,0,hi),0)).b,t.x),t.y);
    return c;
}
float3 filteredScene(float2 uv,uint2 sceneSize,uint2 depthSize,float plane,float2 grad,float2 centerUV,float edge,float3 fallback,uint2 ms,float2 v,float rawCenter){
    // Manual bilinear sampling avoids dependency on any game sampler state.
    // Reject individual bilinear contributors across depth boundaries.
    float2 f=uv*float2(sceneSize)-.5;
    int2 base=int2(floor(f));float2 t=frac(f);
    float3 sum=0;float weight=0;
    [unroll]for(int y=0;y<2;++y){
        [unroll]for(int x=0;x<2;++x){
            int2 p=clamp(base+int2(x,y),int2(0,0),int2(sceneSize)-1);
            float2 puv=(float2(p)+.5)/float2(sceneSize);
            float w=(x?t.x:1-t.x)*(y?t.y:1-t.y);
            // Nearest tap already passed the full depth test. Extra subpixel
            // protection only matters around geometry discontinuities.
            if(Reject.w>0.001&&Reject.x>0.001&&edge>0.08)
                w*=depthConfidence(puv,depthSize,plane,grad,(puv-centerUV)*float2(depthSize),edge);
            [branch] if(Native.w>0&&rawCenter>.035){
                w*=weaponConfidence(rawCenter,rawDepthAt(puv,depthSize),v,velocity(puv,ms));
            }
            sum+=lensSample(p,sceneSize)*w;weight+=w;
        }
    }
    return weight>1e-5?sum/weight:fallback;
}
// A bounded incoming-motion gather at depth discontinuities. It does not
// replace stationary weapon vectors with camera motion, or disable rejection.
float3 blendMotionEdge(float3 base,float2 uv,uint2 ms,uint2 ds,uint2 ss,float2 v,float z){
    if(Native.y<=0||Params.z<=0||!validDepth(z))return base;
    float plane=planeDepth(z),scale=max(abs(plane),1e-6);
    float rawCenter=Native.w>0?rawDepthAt(uv,ds):0;
    float3 accum=0;float total=0;
    const int2 offsets[8]={int2(-1,0),int2(1,0),int2(0,-1),int2(0,1),int2(-1,-1),int2(1,-1),int2(-1,1),int2(1,1)};
    [unroll]for(int i=0;i<8;i++){
        float2 delta=float2(offsets[i])*1.5/float2(ms);
        float2 q=uv+delta;
        if(any(q<=0)||any(q>=1))continue;
        float zd=depthAt(q,ds);
        if(!validDepth(zd))continue;
        float dp=planeDepth(zd);
        float discontinuity=smoothstep(.025,.15,abs(dp-plane)/max(scale,abs(dp)));
        if(discontinuity<.001)continue;
        float2 nv=velocity(q,ms);
        if(!all(isfinite(nv)))continue;
        float2 rel=nv-v;
        float2 travel=rel*min(1,(Extra.z*Params.y/1080)/max(length(rel),.001))*saturate(Params.z);
        float len=length(travel);
        if(len<.5)continue;
        float2 dpix=delta*Params.xy;
        float along=abs(dot(dpix,travel/len));
        float lateral=length(dpix-dot(dpix,travel/len)*(travel/len));
        float hit=(1-smoothstep(.5,1.75,lateral))* (1-smoothstep(len*.5,len*.5+1.0,along));
        float weight=hit*discontinuity;
        [branch] if(Native.w>0)weight*=weaponConfidence(rawCenter,rawDepthAt(q,ds),v,nv);
        accum+=lensSample(pixel(q,ss),ss)*weight;total+=weight;
    }
    return total>1e-5?lerp(base,accum/total,saturate(Native.y)*.4*saturate(total)):base;
}
float4 Blur(float4 pos){
    int2 p=int2(pos.xy);
    float4 center=Scene.Load(int3(p,0));
    if(Native.z>0&&Params.w<1.5)center.rgb=lensSample(p,uint2(Params.xy));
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
    if(distance<.35&&Params.w<3.5)return float4(blendMotionEdge(center.rgb,uv,ms,ds,ss,v,z),center.a);
    float plane=planeDepth(z);
    float rawCenter=Native.w>0?rawDepthAt(uv,ds):0;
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
    // 8 or 16 evenly spaced midpoint samples over a continuous shutter interval.
    // Do not terminate a side because one sample crosses a different surface.
    float3 sum=0;float total=0,possible=0;
    int samples=Quality.x>=.5?16:8;
    [loop]for(int i=0;i<samples;++i){
        float t=(i+.5)/float(samples)-.5;
        float2 q=uv+travel*t/Params.xy;
        if(any(q<=0)||any(q>=1))continue;
        // Mild tent exposure, not a heavily center-weighted smear.
        float kernel=1-.45*abs(t)*2;
        possible+=kernel;
        float d=depthConfidence(q,ds,plane,grad,(q-uv)*float2(ds),edge);
        float2 qv=velocity(q,ms);
        float m=motionConfidence(qv,v);
        float velocityGap=length(qv-v);
        float adaptiveTolerance=(Params.y/1080.0)*(1.5+0.20*max(length(v),length(qv))/max(Params.y/1080.0,0.001));
        float adaptive=all(isfinite(qv))?1.0-smoothstep(adaptiveTolerance,3.0*adaptiveTolerance,velocityGap):0.0;
        float weight=d*m*adaptive;
        [branch] if(Native.w>0)weight*=weaponConfidence(rawCenter,rawDepthAt(q,ds),v,qv);
        if(weight<.001)continue;
        float3 tap=filteredScene(q,ss,ds,plane,grad,uv,edge,center.rgb,ms,v,rawCenter);
        // Color is only a secondary clue at ambiguous geometry boundaries.
        // Ordinary texture details must blur even if their contrast is high.
        float3 delta=abs(tap-center.rgb),hi=max(abs(tap),abs(center.rgb));
        float contrast=max(delta.r,max(delta.g,delta.b))/max(.12,max(hi.r,max(hi.g,hi.b)));
        float uncertain=saturate((1-min(d,m))*.8+edge*.2);
        float cw=1-.65*saturate(Reject.z*.5)*uncertain*smoothstep(.35,.9,contrast);
        weight*=cw*kernel;
        sum+=tap*weight;total+=weight;
    }
    float accepted=saturate(total/max(possible,.001));
    if(Params.w>3.5)return float4(1-accepted,accepted,0,center.a);
    if(total<.001)return float4(blendMotionEdge(center.rgb,uv,ms,ds,ss,v,z),center.a);
    // Fade only if the usable shutter interval is extremely sparse. No blanket
    // per-pixel edge veto, double attenuation or fixed 85% blend ceiling.
    float coverage=smoothstep(.06,.40,accepted);
    float amount=smoothstep(.35,1.5,distance)*coverage;
    return float4(blendMotionEdge(lerp(center.rgb,sum/total,amount),uv,ms,ds,ss,v,z),center.a);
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
    float4 color=Blur(pos);float2 dims=Params.xy,uv=pos.xy/dims;float lensPower=Params.w<1.5?Quality.z:0,lensRadius=fmod(Quality.w,2.0),lensQuality=floor(Quality.w*.5);if(lensPower>0 && lensRadius>0){float lensK=smoothstep(.30,.68,length(uv-.5));if(lensK>0){float3 lensSum=color.rgb*1.5;int lensCount=lensQuality>.5?16:8;
[loop]for(int j=0;j<lensCount;j++){float a=(j%8)*.78539816+(j>=8?.39269908:0.0);float2 off=float2(cos(a),sin(a))*2.8*lensK*lensRadius*(j>=8?1.0:.52)/dims;
lensSum+=Scene.Load(int3(pixel(uv+off,uint2(dims)),0)).rgb*(j>=8?.45:1.0);}
color.rgb=lerp(color.rgb,lensSum/(lensCount==16?13.1:9.5),.65*lensK*lensPower);}}
    if(Params.w<1.5&&Extra.w>0.0)color.rgb=Rockport(color.rgb,Extra.w);
    return color;
}

// Same lens formula as the original per-tap path, executed once per scene pixel.
RWTexture2D<float4> LensOutput:register(u0);
[numthreads(8,8,1)]
void LensPrefilter(uint3 id:SV_DispatchThreadID){
    uint2 size=uint2(Params.xy);if(any(id.xy>=size))return;
    int2 p=int2(id.xy);float4 c=Scene.Load(int3(p,0));
    LensOutput[p]=float4(lensSample(p,size),c.a);
}
