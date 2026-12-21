// Shared SDR post reconstruction controls. No history writes or HUD processing.
float3 KyratPost(Texture2D<float4> col, Texture2D<float2> mv, Texture2D<float> dep,
                 SamplerState samp, float2 uv, float2 dims, float2 mvscale,
                 float4 p, float4 g, float3 base, float quality) {
    float3 c=base;float lensPower=fmod(floor(p.w/128),128.0)*.01,lensRadius=fmod(floor(p.w/16384),256.0)*.01,lensQuality=floor(p.w/4194304);p.w=fmod(p.w,128.0)*.01;
    // Use the same lens transformation for all samples, rather than adding an
    // unblurred red/blue difference on top of the integrated motion result.
    float2 r=uv*2-1;
    float fade=saturate(min(min(uv.x,1-uv.x)*dims.x,min(uv.y,1-uv.y)*dims.y)/8);
    float2 shift=r*dot(r,r)*p.w*1.5*dims.y/1080/dims*fade;
    [branch] if(p.w>0) {
        c.r=col.SampleLevel(samp,saturate(uv+shift),0).r;
        c.b=col.SampleLevel(samp,saturate(uv-shift),0).b;
    }
    [branch] if(p.x>0) {
        uint w,h; mv.GetDimensions(w,h);
        uint dw,dh; dep.GetDimensions(dw,dh);
        if(w>0&&h>0&&dw==w&&dh==h) {
            int2 hi=int2(w,h)-1;
            int2 ip=clamp(int2(uv*float2(w,h)),0,hi);
            float2 raw=mv.Load(int3(ip,0))*mvscale;
            float2 v=raw*p.x;
            if(all(abs(v)<2)&&all(abs(raw)<4)) {
                float pixels=length(v*dims);
                v*=min(1,p.y*dims.y/1080/max(pixels,.001));
                float d=dep.Load(int3(ip,0));
                // FC4 reverse-Z; upstream identifies the viewmodel near d=.111.
                // Prevent foreground/background crossing even with user depth rejection off.
                bool nearWeapon=d>.111;
                float2 centerV=raw*dims;
                float speed=length(centerV);
                if(pixels>.35) {
                    float3 sum=0;float total=0;
                    int samples=quality>=.5?16:8;
                    [loop] for(int i=0;i<samples;++i) {
                        float t=(i+.5)/float(samples)-.5;
                        float2 q=uv+v*t;
                        if(any(q<0)||any(q>1))continue;
                        int2 j=clamp(int2(q*float2(w,h)),0,hi);
                        float z=dep.Load(int3(j,0));
                        float dz=abs(z-d)/max(max(abs(d),abs(z)),.00001);
                        float weight=1-saturate(p.z)*smoothstep(.025,.15,dz);
                        float2 other=mv.Load(int3(j,0))*mvscale*dims;
                        if(!all(abs(other)<dims*4))continue;
                        float mismatch=length(other-centerV);
                        // Continuous vector agreement; allow small variations within the same surface.
                        float disagreement=smoothstep(1.5+.22*speed,4+.65*speed,mismatch);
                        float tolerance=1.5+0.20*max(speed,length(other));
                        weight*=1.0-smoothstep(tolerance,3.0*tolerance,mismatch);
                        weight*=1.0-0.9*abs(t);
                        if(p.z>=0){
                            weight*=1-.85*disagreement;
                            if(nearWeapon!=(z>.111))weight*=1-smoothstep(.015,.08,dz);
                            if(nearWeapon||z>.111)weight*=1-smoothstep(.08,.30,dz)*disagreement;
                        }
                        float3 sampleColor=col.SampleLevel(samp,q,0).rgb;
                        [branch] if(p.w>0) {
                            sampleColor.r=col.SampleLevel(samp,saturate(q+shift),0).r;
                            sampleColor.b=col.SampleLevel(samp,saturate(q-shift),0).b;
                        }
                        sum+=sampleColor*weight;total+=weight;
                    }
                    if(total>1e-4)c=sum/total;
                }
            }
        }
    }
if(lensPower>0 && lensRadius>0){float lensK=smoothstep(.30,.68,length(uv-.5));if(lensK>0){float3 lensSum=c*1.5;int lensCount=lensQuality>.5?16:8;
[loop]for(int j=0;j<lensCount;j++){float a=(j%8)*.78539816+(j>=8?.39269908:0.0);float2 off=float2(cos(a),sin(a))*2.8*lensK*lensRadius*(j>=8?1.0:.52)/dims;
lensSum+=col.SampleLevel(samp,clamp(uv+off,.5/dims,1-.5/dims),0).rgb*(j>=8?.45:1.0);}
c=lerp(c,lensSum/(lensCount==16?13.1:9.5),.65*lensK*lensPower);}}
    [branch] if(g.x!=0||g.y!=1||g.z!=0||g.w!=0) {
        const float3 Y=float3(.2126,.7152,.0722);
        c=max(c,0);float l=dot(c,Y);
        float t=clamp(g.w-.22*g.x,-1,1);
        float3 b=c*float3(1+.12*t,1-.012*t,1-.12*t);
        c=b*(l/max(dot(b,Y),1e-6));
        c=lerp(l.xxx,c,g.y*(1-.18*g.x));
        float k=clamp(g.z+.22*g.x,-1,1);float q=saturate(l);
        float target=k>=0?lerp(q,q*q*(3-2*q),k):lerp(q,q+(.5-q)*4*q*(1-q)*.55,-k);
        c*=l>1e-6?target/l:1;
        c=max(c,0)/max(1,max(c.r,max(c.g,c.b)));
    }
    return saturate(c);
}
