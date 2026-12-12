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
float confidence(float2 uv,uint2 ms,uint2 ds,float z,float2 v) {
    float d=depthAt(uv,ds);
    if(!validDepth(d)) return 0;
    float dz=abs(d-z)/max(max(abs(d),abs(z)),0.00001);
    float dw=lerp(1.0,1-smoothstep(0.012,0.035,dz*max(1.0,Reject.x)),saturate(Reject.x));
    float2 q=velocity(uv,ms);
    float tol=max(1.25,0.25*max(length(v),length(q)));
    float vw=lerp(1.0,1-smoothstep(tol*0.5,tol,length(q-v)*max(1.0,Reject.y)),saturate(Reject.y));
    return dw*vw;
}
float4 Blur(float4 pos) {
    int2 p=int2(pos.xy);
    float4 center=Scene.Load(int3(p,0));
    if(Params.w>4.5) {
        if(abs(pos.x-Params.x*0.5)<24.0 && pos.y>=12.0 && pos.y<24.0) return float4(0,1,0,center.a);
        return center;
    }
    if(Params.w<0.5) return center; // Independent zero-sharpening passthrough.
    uint mw,mh,dw,dh; Encoded.GetDimensions(mw,mh); Depth.GetDimensions(dw,dh);
    if(!mw||!mh||!dw||!dh) return center;
    uint2 ms=uint2(mw,mh),ds=uint2(dw,dh);
    float2 uv=pos.xy/Params.xy;
    float2 v=velocity(uv,ms);
    float speed=length(v);
    if(!all(isfinite(v))) return center;
    if(Params.w>1.5 && Params.w<2.5) {
        float2 q=v/max(Params.y/1080,0.001);
        return float4(float3(0.5+0.5*clamp(q/16,-1,1),saturate(length(q)/32))*smoothstep(0.2,1,length(q)),center.a);
    }
    float z=depthAt(uv,ds);
    if(!validDepth(z)) return center;
    if(Params.w>2.5 && Params.w<3.5) {float d=Native.x>0.5?saturate(log2(1+z)/16):z;return float4(d.xxx,center.a);}
    if(Params.w<3.5 && speed*Params.z<0.65) return center;
    float2 texel=1.0/float2(ms);
    float edge=1;
    edge=min(edge,confidence(uv+float2(texel.x,0),ms,ds,z,v));
    edge=min(edge,confidence(uv-float2(texel.x,0),ms,ds,z,v));
    edge=min(edge,confidence(uv+float2(0,texel.y),ms,ds,z,v));
    edge=min(edge,confidence(uv-float2(0,texel.y),ms,ds,z,v));
    edge=lerp(1.0,edge,saturate(Reject.w));
    if(Params.w>3.5) return float4(1-edge,edge,0,center.a);
    if(edge<0.1) return center;
    float fade=smoothstep(0.1,0.8,edge);
    float cap=Extra.z*Params.y/1080;
    float2 travel=v*min(1,cap/max(speed,0.001))*saturate(Params.z)*fade/Params.xy;
    float3 sum=center.rgb*4; float total=4;
    [unroll] for(int side=0;side<2;++side) {
        [loop] for(int i=1;i<=16;++i) {
            float t=(side==0?-1:1)*0.5*i/16;
            float2 q=uv+travel*t;
            if(any(q<=0)||any(q>=1)) break;
            int2 qp=pixel(q,uint2(Params.xy));
            q=(float2(qp)+0.5)/Params.xy;
            float w=confidence(q,ms,ds,z,v);
            if(w<0.15) break;
            float3 tap=Scene.Load(int3(qp,0)).rgb;
            float3 delta=abs(tap-center.rgb);
            float3 hi=max(abs(tap),abs(center.rgb));
            float contrast=max(delta.r,max(delta.g,delta.b))/max(0.12,max(hi.r,max(hi.g,hi.b)));
            float cw=lerp(1.0,1-smoothstep(0.35,0.85,contrast*max(1.0,Reject.z)),saturate(Reject.z));
            if(cw<0.08) break;
            w*=cw*(1-1.5*abs(t)); sum+=tap*w;total+=w;
        }
    }
    return float4(lerp(center.rgb,sum/total,fade*0.85),center.a);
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
