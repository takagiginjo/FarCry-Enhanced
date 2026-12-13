// Native SSBC visibility adjustment after original CS_FB591A4C.
// 100% bypasses this entire pass in C++. Preserve native edges and filtering.
Texture2D<float> Visibility : register(t0);
RWTexture2D<float> Output : register(u0);
cbuffer Settings : register(b13) { float Intensity; float3 Padding; }
[numthreads(8,8,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w,h; Output.GetDimensions(w,h);
    if(id.x>=w || id.y>=h)return;
    float v=saturate(Visibility.Load(int3(id.xy,0)));
    Output[id.xy]=Intensity<=0 ? 1.0 : pow(v,Intensity);
}
