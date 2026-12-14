// Shared SDR post reconstruction controls. No history writes or HUD processing.
float3 KyratPost(Texture2D<float4> col, Texture2D<float2> mv, Texture2D<float> dep,
                 SamplerState samp, float2 uv, float2 dims, float2 mvscale,
                 float4 p, float4 g, float3 base) {
    float3 c=base;
    [branch] if(p.x>0) {
        uint w,h; mv.GetDimensions(w,h);
        uint dw,dh; dep.GetDimensions(dw,dh);
        if(w>0&&h>0&&dw==w&&dh==h) {
            int2 ip=clamp(int2(uv*float2(w,h)),0,int2(w,h)-1);
            float2 v=mv.Load(int3(ip,0))*mvscale*p.x;
            if(all(abs(v)<2)) {
                float pixels=length(v*dims);
                v*=min(1,p.y*dims.y/1080/max(pixels,.001));
                float d=dep.Load(int3(ip,0));
                if(pixels>.35) {
                    float3 sum=c; float total=1;
                    [loop] for(int i=0;i<32;++i) {
                        float2 q=uv+v*((i+.5)/32-.5);
                        if(any(q<0)||any(q>1))continue;
                        int2 j=clamp(int2(q*float2(w,h)),0,int2(w,h)-1);
                        float z=dep.Load(int3(j,0));
                        float reject=smoothstep(.02,.18,abs(z-d)/max(max(abs(d),abs(z)),.00001));
                        float weight=1-saturate(p.z)*reject;
                        sum+=col.SampleLevel(samp,q,0).rgb*weight;total+=weight;
                    }
                    c=sum/total;
                }
            }
        }
    }
    [branch] if(p.w>0) {
        float2 r=uv*2-1;
        float fade=saturate(min(min(uv.x,1-uv.x)*dims.x,min(uv.y,1-uv.y)*dims.y)/8);
        float2 shift=r*dot(r,r)*p.w*1.5*dims.y/1080/dims*fade;
        c.r+=col.SampleLevel(samp,saturate(uv+shift),0).r-base.r;
        c.b+=col.SampleLevel(samp,saturate(uv-shift),0).b-base.b;
    }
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
