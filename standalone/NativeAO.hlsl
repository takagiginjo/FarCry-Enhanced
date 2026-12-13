// Native AO resolve adjustment. Preserve the original SSBC response;
// GTAO gets an optional depth-aware spatial filter and gentle strength response.
// PackedDepth is the same R32_UINT native resolve input; low 16 bits = fp16 depth.
Texture2D<float> Visibility : register(t0);
Texture2D<uint> PackedDepth : register(t1);
RWTexture2D<float> Output : register(u0);
cbuffer Settings : register(b13) { float Intensity; float Softness; float IsGTAO; float Padding; }
float depthAt(int2 p){return f16tof32(PackedDepth.Load(int3(p,0))&0xffffu);}
[numthreads(8,8,1)]
void main(uint3 id : SV_DispatchThreadID) {
    uint w,h; Output.GetDimensions(w,h);
    if(id.x>=w || id.y>=h)return;
    int2 p=int2(id.xy),size=int2(w,h);
    float v=saturate(Visibility.Load(int3(p,0)));
    if(Intensity<=0){Output[p]=1;return;}
    if(IsGTAO<.5){Output[p]=pow(v,Intensity);return;}
    if(Softness>0){
        float z=depthAt(p);
        if(isfinite(z)&&z>0){
            const int2 offsets[8]={int2(1,0),int2(-1,0),int2(0,1),int2(0,-1),
                                  int2(1,1),int2(-1,1),int2(1,-1),int2(-1,-1)};
            float sum=v*2,total=2;
            [unroll]for(int ring=1;ring<=2;ring++){
                int stride=ring==1?1:3;
                [unroll]for(int i=0;i<8;i++){
                    int2 q=p+offsets[i]*stride;
                    if(any(q<0)||any(q>=size))continue;
                    float d=depthAt(q);
                    if(!isfinite(d)||d<=0)continue;
                    float delta=abs(d-z)/max(max(z,d),1e-6);
                    float depthWeight=1-smoothstep(.008,.035,delta);
                    float weight=depthWeight*(ring==1?1.0:.45)*(i<4?1.0:.7071);
                    sum+=saturate(Visibility.Load(int3(q,0)))*weight;total+=weight;
                }
            }
            v=lerp(v,sum/total,saturate(Softness));
        }
    }
    // Intensity on occlusion rather than exponentiating visibility.
    // 100% is neutral; higher settings gently compress the darkest contacts.
    float occlusion=1-v;
    float adjusted=occlusion*Intensity/(1+occlusion*max(Intensity-1,0));
    Output[p]=1-saturate(adjusted);
}
