// Independent GTAO-style horizon integration for FC5's native SSBC producer.
// Layout verified against CS DC828D1B; not a port of Intel XeGTAO.
cbuffer Viewport:register(b0){float4 V[32];}
cbuffer SSBC:register(b1){float4 A[9];}
cbuffer Settings:register(b13){float4 P;}
Texture2D<float> Depth:register(t0);
Texture2D<float4> NormalWS:register(t2);
RWTexture2D<uint> Packed:register(u0);
static const float PI=3.14159265359;
float3 position(float2 uv,float depth){
    float z=depth*V[31].y;
    float2 ray=(uv*float2(2,-2)+float2(V[8].z-1,V[9].z+1))*A[0].xy;
    return float3(ray,-1)*z;
}
float arcIntegral(float h,float n){
    return .25*(-cos(2*h-n)+cos(n)+2*h*sin(n));
}
[numthreads(8,8,1)]
void main(uint3 id:SV_DispatchThreadID){
    uint w,h;Packed.GetDimensions(w,h);if(id.x>=w||id.y>=h)return;
    int2 p=int2(id.xy);float2 size=float2(w,h),uv=(float2(p)+.5)/size;
    float d=Depth.Load(int3(p,0)),z=d*V[31].y;
    float vis=1;
    float fade=1-saturate((z-A[5].z)*A[5].w);
    if(isfinite(z)&&z>1e-4&&fade>.01){
        float3 center=position(uv,d),view=normalize(-center);
        float3 nw=NormalWS.Load(int3(p,0)).xyz*2-1;
        float3 n=float3(dot(nw,V[12].xyz),dot(nw,V[13].xyz),dot(nw,V[14].xyz));
        float n2=dot(n,n);
        if(n2>.01&&all(isfinite(n))){
            n*=rsqrt(n2);
            // Native SSBC radius and native projection constants.
            float radius=max(.02,abs(A[4].z)*P.x);
            float2 projected=min(float2(96,96),radius*size*.5/max(abs(A[0].xy)*z,1e-4));
            if(max(projected.x,projected.y)>.75){
                float sum=0,normSum=0;int slices=(int)P.y,steps=(int)P.z;
                float rotation=frac(dot(float2(p%4),float2(.25,.4375)))*PI;
                // Native temporal rotation supplies sampling diversity.
                if(dot(A[7].xy,A[7].xy)>.1)rotation+=atan2(A[7].y,A[7].x);
                [loop]for(int i=0;i<slices;i++){
                    float angle=rotation+PI*(float(i)/slices);
                    float2 dir=float2(cos(angle),sin(angle));
                    float3 ray=position(uv+dir/size,d)-center;
                    float3 tangent=ray-view*dot(ray,view);
                    if(dot(tangent,tangent)<1e-12)continue;
                    tangent=normalize(tangent);
                    float3 axis=normalize(cross(tangent,view));
                    float3 pn=n-axis*dot(n,axis);
                    float plen=length(pn);if(plen<1e-4)continue;
                    pn/=plen;
                    float na=clamp(atan2(dot(pn,tangent),dot(pn,view)),-PI*.5,PI*.5);
                    float low=na-PI*.5,high=na+PI*.5;
                    float hc0=cos(low),hc1=cos(high);
                    [loop]for(int j=0;j<steps;j++){
                        float f=(j+.75)/steps;
                        float radial=lerp(f*f,f,saturate(P.w)*.65);
                        float2 off=dir*projected*radial;
                        [unroll]for(int side=0;side<2;side++){
                            int2 q=p+int2(round(off*(side==0?-1:1)));
                            if(all(q==p)||any(q<0)||any(q>=int2(w,h)))continue;
                            float sd=Depth.Load(int3(q,0));
                            float3 delta=position((float2(q)+.5)/size,sd)-center;
                            float dist=length(delta);
                            if(!all(isfinite(delta))||sd<=0||dist<1e-4||dist>=radius)continue;
                            float horizon=dot(delta/dist,view);
                            float falloff=1-smoothstep(radius*lerp(.25,.10,saturate(P.w)),radius,dist);
                            // Gentle horizon bias avoids high-contrast one-pixel contacts.
                            horizon=lerp(horizon,horizon-.035,saturate(P.w));
                            if(side==0)hc0=max(hc0,lerp(cos(low),horizon,falloff));
                            else hc1=max(hc1,lerp(cos(high),horizon,falloff));
                        }
                    }
                    float h0=clamp(-acos(clamp(hc0,-1,1)),low,high);
                    float h1=clamp( acos(clamp(hc1,-1,1)),low,high);
                    float baseline=arcIntegral(low,na)+arcIntegral(high,na);
                    sum+=plen*max(0,arcIntegral(h0,na)+arcIntegral(h1,na));
                    normSum+=plen*max(baseline,.001);
                }
                vis=normSum>1e-5?saturate(sum/normSum):1;
                vis=lerp(1,vis,fade);
            }
        }
    }
    uint v=(uint)round(saturate(vis)*255);
    Packed[id.xy]=(f32tof16(d)&0xffffu)|(v<<24);
}
