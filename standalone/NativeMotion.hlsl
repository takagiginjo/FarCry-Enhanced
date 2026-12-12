// Independent full-resolution reconstruction derived from the observed 47C5C6CD producer.
// No game shader bytecode included. The native CB rows are used verbatim, not transposed.
cbuffer Temporal : register(b0) {float4 nativeRows[8];};
Texture2D<float> DeviceDepth:register(t0);
Texture2D<float> LinearDepth:register(t1);
Texture2D<float4> ShaderIndex:register(t3);
Texture2D<float4> GBufferMotion:register(t4);
RWTexture2D<float4> MotionDepth:register(u0);
float2 decode(float2 enc){
    float2 x=enc-0.498039216,a=abs(x),s=sign(x);
    float2 q=2*a;q*=q;q*=q;
    float2 t=4.83004713*x-s*1.41502368;
    return .1*float2(a.x<.334370166?s.x*q.x:t.x,a.y<.334370166?s.y*q.y:t.y);
}
[numthreads(8,8,1)]
void main(uint2 p:SV_DispatchThreadID){
    uint w,h;MotionDepth.GetDimensions(w,h);if(p.x>=w||p.y>=h)return;
    float d=DeviceDepth.Load(int3(p,0)),z=LinearDepth.Load(int3(p,0));
    float2 uv=(float2(p)+.5)*nativeRows[6].zw;
    uint flag=(uint)(ShaderIndex.Load(int3(p,0)).w*255.0);
    float2 v=0;
    bool valid=isfinite(d)&&isfinite(z)&&z>0;
    if(valid&&d!=0&&(flag&8u)!=0u){
        v=decode(GBufferMotion.Load(int3(p,0)).xy);
    }else if(valid){
        float4 clip=float4(uv*float2(2,-2)+float2(-1,1),d,1);
        float pw=dot(clip,nativeRows[4]);
        if(abs(pw)>1e-7){
            float2 prev=float2(dot(clip,nativeRows[1]),dot(clip,nativeRows[2]))/pw;
            v=clamp((prev-clip.xy)*float2(5,-5),-1,1)*.1;
        }else valid=false;
    }
    valid=valid&&all(isfinite(v));MotionDepth[p]=valid?float4(v,z,1):float4(0,0,0,0);
}