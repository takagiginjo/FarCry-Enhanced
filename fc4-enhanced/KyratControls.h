#pragma once
struct KyratControls {
 int mb_quality=0, legacy_guards=1;
 int motion=1,shutter=50,travel=96,rejection=75,ca=0,lens=0,lr=100,lq=1,rockport=0,saturation=100,contrast=0,temperature=0,sr_scale=65;
};
extern KyratControls kyrat;
inline void kyrat_params(float* p,float* g,bool vectors,bool sr){
 p[0]=kyrat.motion&&vectors?kyrat.shutter*.01f*(sr?kyrat.sr_scale*.01f:1.f):0.f;
 p[1]=float(kyrat.travel);p[2]=kyrat.legacy_guards?kyrat.rejection*.01f:-1.f;p[3]=float(kyrat.ca+128*(kyrat.lens+128*(kyrat.lr+256*kyrat.lq)));
 g[0]=kyrat.rockport*.01f;g[1]=kyrat.saturation*.01f;g[2]=kyrat.contrast*.01f;g[3]=kyrat.temperature*.01f;
}
