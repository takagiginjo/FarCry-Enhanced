// Standalone Watch Dogs Enhanced v0.1.7, DX11 / ReShade API 20.
// Native pass identification from user DisruptShaderDumps. No NGX or game file changes.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <unordered_map>
#include "MotionBytecode.h"
#include "CompositeBytecode.h"
#include "BloomBytecode.h"
#include "WindyMotionBytecode.h"
#include "WindyCompositeBytecode.h"
#include "WindyBloomBytecode.h"
using Microsoft::WRL::ComPtr;
namespace ra=reshade::api;
namespace {
constexpr uint32_t MOTION=0x8032AD49,COMPOSITE=0xE29C3783,BLOOM=0x6E94A097;
constexpr uint32_t MOTION_VS=0x7CF9B829,COMPOSITE_VS=0xCD68ED56,BLOOM_VS=0x43007CBC;
constexpr uint32_t WC_MOTION=0xF107EB20,WC_COMPOSITE=0xFD0F3B06,WC_BLOOM=0x87A99298;
constexpr uint32_t WC_MOTION_VS=0x65F52AC1,WC_COMPOSITE_VS=0x18200340,WC_BLOOM_VS=0x7CB5B569;
uint32_t family(uint32_t h){return h==WC_MOTION?MOTION:h==WC_COMPOSITE?COMPOSITE:h==WC_BLOOM?BLOOM:h;}
bool windy(uint32_t h){return h==WC_MOTION||h==WC_COMPOSITE||h==WC_BLOOM;}
uint32_t expected_vs(uint32_t h){switch(h){case MOTION:return MOTION_VS;case COMPOSITE:return COMPOSITE_VS;case BLOOM:return BLOOM_VS;case WC_MOTION:return WC_MOTION_VS;case WC_COMPOSITE:return WC_COMPOSITE_VS;case WC_BLOOM:return WC_BLOOM_VS;default:return 0;}}
std::recursive_mutex mutex;
thread_local bool busy=false;
// Startup-only diagnostic mode, default zero preserves all effects.
unsigned rtss_mode=0;
unsigned rtss_mask=0; // 1 private motion generation, 2 composite, 4 bloom/CA
struct Guard{Guard(){busy=true;}~Guard(){busy=false;}};
struct State{
 std::unordered_map<uint64_t,uint32_t> hashes;
 std::unordered_map<ra::command_list*,uint32_t> bound;
 ComPtr<ID3D11PixelShader> motion,composite,bloom,wc_motion,wc_composite,wc_bloom;
 bool wc_ready=false;uint64_t wc_seen=0;
 ComPtr<ID3D11Buffer> settings;
 ComPtr<ID3D11Texture2D> full;
 ComPtr<ID3D11RenderTargetView> full_rt;
 ComPtr<ID3D11ShaderResourceView> full_srv;
 ComPtr<ID3D11Resource> half_id,source_id;
 UINT w=0,h=0;DXGI_FORMAT fmt=DXGI_FORMAT_UNKNOWN;
 uint64_t frames=0,generated=0,composited=0,bloomed=0,skips=0,graded=0;
 uint64_t rejected[16]{};
 bool ready=false;
};
std::unordered_map<ra::device*,State> states;
bool enabled=true,grade=false,legacy_guards=true;
int mb_quality=0;
float shutter=50,cap=96,mask=0,gradeStrength=65,saturation=100,contrast=0,temp=0,bloomIntensity=100,bloomSpread=100,bloomSoftness=0,caStrength=0;
bool dirty=false;ULONGLONG edited=0;wchar_t ini[MAX_PATH]{};
uint64_t ggen=0,gcomp=0,gbloom=0,gskip=0,ggrade=0;UINT gw=0,gh=0;
void log(const char* s){reshade::log::message(reshade::log::level::info,s);}
float readf(const wchar_t* k,float def,float lo,float hi){
 wchar_t b[64],f[32];swprintf_s(f,L"%.3f",def);GetPrivateProfileStringW(L"Enhanced",k,f,b,64,ini);
 wchar_t* end=nullptr;float v=wcstof(b,&end);return end!=b&&std::isfinite(v)?std::clamp(v,lo,hi):def;
}
void writef(const wchar_t* k,float v){wchar_t b[64];swprintf_s(b,L"%.3f",v);WritePrivateProfileStringW(L"Enhanced",k,b,ini);}
void save(){
 WritePrivateProfileStringW(L"Enhanced",L"Enabled",enabled?L"1":L"0",ini);
 WritePrivateProfileStringW(L"Enhanced",L"LegacyGuards",legacy_guards?L"1":L"0",ini);
 WritePrivateProfileStringW(L"Enhanced",L"UrbanDecay",grade?L"1":L"0",ini);
 writef(L"MotionBlurQuality",float(mb_quality));writef(L"ShutterSpeed",shutter);writef(L"MaxTravel",cap);writef(L"MaskRejection",mask);
 writef(L"GradeStrength",gradeStrength);writef(L"ColorSaturation",saturation);writef(L"ColorContrast",contrast);writef(L"ColorTemperature",temp);
 writef(L"BloomIntensity",bloomIntensity);writef(L"BloomSpread",bloomSpread);writef(L"BloomSoftness",bloomSoftness);writef(L"ChromaticAberration",caStrength);dirty=false;
}
uint32_t crc(const void* d,size_t n){uint32_t x=~0u;auto p=static_cast<const unsigned char*>(d);while(n--){x^=*p++;for(int k=0;k<8;++k)x=(x>>1)^((0u-(x&1u))&0xedb88320u);}return ~x;}
void init_pipeline(ra::device* d,ra::pipeline_layout,uint32_t n,const ra::pipeline_subobject* so,ra::pipeline p){
 if(busy||d->get_api()!=ra::device_api::d3d11)return;
 for(uint32_t i=0;i<n;++i){
  if(so[i].type!=ra::pipeline_subobject_type::pixel_shader&&so[i].type!=ra::pipeline_subobject_type::vertex_shader)continue;
  if(!so[i].count||!so[i].data)continue;auto& s=*static_cast<const ra::shader_desc*>(so[i].data);
  if(!s.code||!s.code_size)continue;
  uint32_t h=crc(s.code,s.code_size);
  if(!expected_vs(h)&&h!=MOTION_VS&&h!=COMPOSITE_VS&&h!=BLOOM_VS&&h!=WC_MOTION_VS&&h!=WC_COMPOSITE_VS&&h!=WC_BLOOM_VS)continue;
  std::lock_guard lock(mutex);states[d].hashes[p.handle]=h;
 }
}
void destroy_pipeline(ra::device* d,ra::pipeline p){std::lock_guard lock(mutex);auto i=states.find(d);if(i!=states.end())i->second.hashes.erase(p.handle);}
void destroy_device(ra::device* d){std::lock_guard lock(mutex);states.erase(d);}
void destroy_command_list(ra::command_list* cl){std::lock_guard lock(mutex);for(auto& kv:states)kv.second.bound.erase(cl);}
void bind_pipeline(ra::command_list* cl,ra::pipeline_stage stages,ra::pipeline p){
 if(busy||cl->get_device()->get_api()!=ra::device_api::d3d11||!(static_cast<uint32_t>(stages)&static_cast<uint32_t>(ra::pipeline_stage::pixel_shader)))return;
 std::lock_guard lock(mutex);auto i=states.find(cl->get_device());if(i==states.end())return;
 auto h=i->second.hashes.find(p.handle);i->second.bound[cl]=h==i->second.hashes.end()?0:h->second;
}
uint32_t hash(State& s,IUnknown* p){auto i=s.hashes.find(reinterpret_cast<uint64_t>(p));return i==s.hashes.end()?0:i->second;}
bool texture(ID3D11Resource* r,D3D11_TEXTURE2D_DESC& d){ComPtr<ID3D11Texture2D> t;if(!r||FAILED(r->QueryInterface(IID_PPV_ARGS(t.GetAddressOf()))))return false;t->GetDesc(&d);return d.ArraySize==1&&d.MipLevels==1&&d.SampleDesc.Count==1;}
bool view(ID3D11ShaderResourceView* v,ComPtr<ID3D11Resource>& r,D3D11_TEXTURE2D_DESC& d){
 if(!v)return false;D3D11_SHADER_RESOURCE_VIEW_DESC sd{};v->GetDesc(&sd);if(sd.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE2D||sd.Texture2D.MostDetailedMip!=0)return false;
 v->GetResource(r.GetAddressOf());return texture(r.Get(),d);
}
bool bgra(DXGI_FORMAT f){return f==DXGI_FORMAT_B8G8R8A8_TYPELESS||f==DXGI_FORMAT_B8G8R8A8_UNORM||f==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;}
bool same_resource(ID3D11Resource* a,ID3D11Resource* b){if(a==b)return a!=nullptr;if(!a||!b)return false;ComPtr<IUnknown> x,y;return SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(x.GetAddressOf())))&&SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(y.GetAddressOf())))&&x.Get()==y.Get();}
bool reject(State& s,uint32_t h,unsigned reason,const char* label){++s.skips;if(++s.rejected[reason]==1){char msg[256];sprintf_s(msg,"[Disrupt Enhanced] Rejected PS=%08X: %s",h,label);log(msg);}return false;}
bool sizeeq(const D3D11_TEXTURE2D_DESC& a,const D3D11_TEXTURE2D_DESC& b){return a.Width==b.Width&&a.Height==b.Height;}
bool cbsize(ID3D11Buffer* b,UINT n){if(!b)return false;D3D11_BUFFER_DESC d{};b->GetDesc(&d);return d.ByteWidth>=n;}
bool prepare(State& s,ID3D11Device* d,UINT h){
 if(!s.settings){D3D11_BUFFER_DESC bd{};bd.ByteWidth=48;bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;if(FAILED(d->CreateBuffer(&bd,nullptr,s.settings.GetAddressOf())))return false;}
 if(h==MOTION&&!s.motion&&FAILED(d->CreatePixelShader(g_Motion,sizeof(g_Motion),nullptr,s.motion.GetAddressOf())))return false;
 if(h==COMPOSITE&&!s.composite&&FAILED(d->CreatePixelShader(g_Composite,sizeof(g_Composite),nullptr,s.composite.GetAddressOf())))return false;
 if(h==BLOOM&&!s.bloom&&FAILED(d->CreatePixelShader(g_Bloom,sizeof(g_Bloom),nullptr,s.bloom.GetAddressOf())))return false;
 if(h==WC_MOTION&&!s.wc_motion&&FAILED(d->CreatePixelShader(g_WindyMotion,sizeof(g_WindyMotion),nullptr,s.wc_motion.GetAddressOf())))return false;
 if(h==WC_COMPOSITE&&!s.wc_composite&&FAILED(d->CreatePixelShader(g_WindyComposite,sizeof(g_WindyComposite),nullptr,s.wc_composite.GetAddressOf())))return false;
 if(h==WC_BLOOM&&!s.wc_bloom&&FAILED(d->CreatePixelShader(g_WindyBloom,sizeof(g_WindyBloom),nullptr,s.wc_bloom.GetAddressOf())))return false;
 return true;
}
bool allocate(State& s,ID3D11Device* d,UINT w,UINT h,DXGI_FORMAT f){
 if(s.full_srv&&s.w==w&&s.h==h&&s.fmt==f)return true;
 s.full_srv.Reset();s.full_rt.Reset();s.full.Reset();s.ready=false;
 D3D11_TEXTURE2D_DESC td{};td.Width=w;td.Height=h;td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;td.Format=f;td.Usage=D3D11_USAGE_DEFAULT;td.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
 if(FAILED(d->CreateTexture2D(&td,nullptr,s.full.GetAddressOf()))||
    FAILED(d->CreateRenderTargetView(s.full.Get(),nullptr,s.full_rt.GetAddressOf()))||
    FAILED(d->CreateShaderResourceView(s.full.Get(),nullptr,s.full_srv.GetAddressOf())))return false;
 s.w=w;s.h=h;s.fmt=f;return true;
}
void replay(ID3D11DeviceContext* ctx,UINT count,UINT first,INT base,bool indexed){
 if(indexed)ctx->DrawIndexed(count,first,base);else ctx->Draw(count,first);
}
bool process(ra::command_list* cl,UINT count,UINT instances,UINT first,INT base,UINT firstinst,bool indexed){
 if(busy||rtss_mode>=2||instances!=1||firstinst!=0||count<3||count>6||cl->get_device()->get_api()!=ra::device_api::d3d11)return false;
 std::lock_guard lock(mutex);auto it=states.find(cl->get_device());if(it==states.end())return false;
 auto& s=it->second;auto b=s.bound.find(cl);if(b==s.bound.end())return false;
 uint32_t raw_hash=b->second,h=family(raw_hash);const bool wc=windy(raw_hash);
 if(h!=MOTION&&h!=COMPOSITE&&h!=BLOOM)return false;
 if(wc&&++s.wc_seen==1)log("[Disrupt Enhanced] Windy City shader family detected (VMB2 diagnostic)");
 static bool seenMotion=false,seenComposite=false,seenBloom=false;
 bool* seen=h==MOTION?&seenMotion:(h==COMPOSITE?&seenComposite:&seenBloom);
 if(!*seen){*seen=true;char msg[180];sprintf_s(msg,"[VMB2 diagnostic] recognized PS=%08X family=%s context=%p",raw_hash,h==MOTION?"motion":h==COMPOSITE?"composite":"bloom",cl->get_native());log(msg);}
 if(h==MOTION){s.ready=false;s.half_id.Reset();s.source_id.Reset();if(!enabled||(rtss_mask&1))return false;}
 if(h==COMPOSITE&&(rtss_mask&2)){s.ready=false;return false;}
 if(h==BLOOM&&(rtss_mask&4))return false;
 if(h==COMPOSITE&&(!enabled||!s.ready)){static bool logged=false;if(!logged){logged=true;log("[VMB2 diagnostic] composite skipped: blur disabled or matching motion pass not ready");}return false;}
 const bool grading=(grade&&gradeStrength>0)||saturation!=100||contrast!=0||temp!=0;
 if(h==BLOOM&&bloomIntensity==100&&bloomSpread==100&&bloomSoftness==0&&caStrength==0&&!grading)return false;
 auto* ctx=reinterpret_cast<ID3D11DeviceContext*>(cl->get_native());
 if(!ctx||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE){static bool logged=false;if(!logged){logged=true;char msg[140];sprintf_s(msg,"[VMB2 diagnostic] non-immediate or null context: type=%d",ctx?int(ctx->GetType()):-1);log(msg);}return false;}
 Guard guard;
 ComPtr<ID3D11PixelShader> ps;ID3D11ClassInstance* classes[256]{};UINT nc=256;
 ctx->PSGetShader(ps.GetAddressOf(),classes,&nc);for(UINT i=0;i<std::min(nc,256u);++i)if(classes[i])classes[i]->Release();
 ComPtr<ID3D11VertexShader> vs;ctx->VSGetShader(vs.GetAddressOf(),nullptr,nullptr);
 if(nc||hash(s,ps.Get())!=raw_hash||hash(s,vs.Get())!=expected_vs(raw_hash))return reject(s,raw_hash,0,"shader pairing or dynamic class instance");
 ComPtr<ID3D11RenderTargetView> rt[8];ID3D11RenderTargetView* raw[8]{};ComPtr<ID3D11DepthStencilView> dsv;
 ctx->OMGetRenderTargets(8,raw,dsv.GetAddressOf());for(int i=0;i<8;++i)rt[i].Attach(raw[i]);
 if(!rt[0]||dsv)return reject(s,h,1,"missing color target or DSV present");for(int i=1;i<8;++i)if(rt[i])return reject(s,h,2,"multiple color targets");
 ComPtr<ID3D11Resource> target;rt[0]->GetResource(target.GetAddressOf());D3D11_TEXTURE2D_DESC td{};
 D3D11_RENDER_TARGET_VIEW_DESC rv{};rt[0]->GetDesc(&rv);
 if(!texture(target.Get(),td)||rv.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2D||rv.Texture2D.MipSlice)return reject(s,h,3,"target layout");
 D3D11_VIEWPORT vp{};UINT vn=1;ctx->RSGetViewports(&vn,&vp);
 if(vn!=1||vp.TopLeftX!=0||vp.TopLeftY!=0||vp.Width!=float(td.Width)||vp.Height!=float(td.Height))return reject(s,h,4,"viewport mismatch");
 ComPtr<ID3D11ShaderResourceView> sr[5];ID3D11ShaderResourceView* raws[5]{};ctx->PSGetShaderResources(0,5,raws);for(int i=0;i<5;++i)sr[i].Attach(raws[i]);
 ComPtr<ID3D11Resource> r0,r1,r2;D3D11_TEXTURE2D_DESC d0{},d1{},d2{};
 if(!view(sr[0].Get(),r0,d0)||!view(sr[1].Get(),r1,d1))return reject(s,h,5,"input view layout");
 ComPtr<ID3D11Buffer> b0,b1,old13;ctx->PSGetConstantBuffers(0,1,b0.GetAddressOf());ctx->PSGetConstantBuffers(1,1,b1.GetAddressOf());ctx->PSGetConstantBuffers(13,1,old13.GetAddressOf());
 ComPtr<ID3D11Device> dev;ctx->GetDevice(dev.GetAddressOf());
 bool enhanced_composite=false;
 if(h==MOTION){
  if(!view(sr[2].Get(),r2,d2)||!sizeeq(d0,d1)||!sizeeq(d1,d2)||d0.Format!=DXGI_FORMAT_R24G8_TYPELESS||!bgra(d1.Format)||d2.Format!=DXGI_FORMAT_R16G16_FLOAT||
     td.Width*2!=d1.Width||td.Height*2!=d1.Height||!bgra(td.Format)||!cbsize(b0.Get(),256)||!cbsize(b1.Get(),688))return reject(s,raw_hash,9,"motion input dimensions, formats or constants");
  if(rv.Format!=DXGI_FORMAT_B8G8R8A8_UNORM&&rv.Format!=DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)return reject(s,raw_hash,10,"unsupported motion output RTV format");
  // Skip unusual raster/blend states; avoid incomplete private output.
  ComPtr<ID3D11RasterizerState> rs;ctx->RSGetState(rs.GetAddressOf());if(rs){D3D11_RASTERIZER_DESC rd{};rs->GetDesc(&rd);if(rd.ScissorEnable)return false;}
  ComPtr<ID3D11BlendState> blend;FLOAT bf[4]{};UINT sm=0;ctx->OMGetBlendState(blend.GetAddressOf(),bf,&sm);
  if(blend){D3D11_BLEND_DESC bd{};blend->GetDesc(&bd);if(bd.RenderTarget[0].BlendEnable||bd.RenderTarget[0].RenderTargetWriteMask!=D3D11_COLOR_WRITE_ENABLE_ALL)return false;}
  if(sm!=0xffffffffu)return false;
  if(!prepare(s,dev.Get(),raw_hash)||!allocate(s,dev.Get(),d1.Width,d1.Height,rv.Format))return reject(s,raw_hash,11,"shader creation or private target allocation failed");
 }else if(h==COMPOSITE){
  // Captures show both RGBA16F (format 10) and BGRA8 typeless (90) outputs.
  if(!sizeeq(td,d1)||d0.Width*2!=d1.Width||d0.Height*2!=d1.Height||!bgra(d0.Format)||!bgra(d1.Format)||!cbsize(b0.Get(),688)||
     !(rv.Format==DXGI_FORMAT_R16G16B16A16_FLOAT||rv.Format==DXGI_FORMAT_B8G8R8A8_UNORM||rv.Format==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB)||
     !(td.Format==DXGI_FORMAT_R16G16B16A16_FLOAT||bgra(td.Format)))return reject(s,h,6,"composite target format, dimensions, or native constants");
  enhanced_composite=enabled&&s.ready&&s.wc_ready==wc&&s.full_srv&&same_resource(r0.Get(),s.half_id.Get())&&same_resource(r1.Get(),s.source_id.Get())&&d1.Width==s.w&&d1.Height==s.h;
  if(!enhanced_composite&&enabled&&s.ready)reject(s,h,7,"composite source identity mismatch");
  if(!enhanced_composite)return false;
  if(!prepare(s,dev.Get(),raw_hash))return reject(s,h,8,"composite shader creation failed");
 }else{
  if(!view(sr[2].Get(),r2,d2)||!sizeeq(td,d1)||!sizeeq(td,d2)||d0.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT||d2.Format!=DXGI_FORMAT_R16G16B16A16_FLOAT||td.Format!=DXGI_FORMAT_B8G8R8A8_TYPELESS||!cbsize(b0.Get(),wc?288:240)||!sr[3]||!sr[4]){++s.skips;return false;}
  D3D11_SHADER_RESOURCE_VIEW_DESC lut{};sr[3]->GetDesc(&lut);if(lut.ViewDimension!=D3D11_SRV_DIMENSION_TEXTURE3D)return false;
  if(!prepare(s,dev.Get(),raw_hash))return false;
 }
 const float params[12]={shutter/100,cap*float(h==MOTION?d1.Height:td.Height)/1080,legacy_guards?mask/100:0.f,float(mb_quality),
     grade?gradeStrength/100:0,saturation/100,contrast/100,temp/100,bloomIntensity/100,bloomSpread/100,bloomSoftness/100,caStrength/100};
 ctx->UpdateSubresource(s.settings.Get(),0,nullptr,params,0,0);ID3D11Buffer* cb=s.settings.Get();ctx->PSSetConstantBuffers(13,1,&cb);
 if(h==MOTION){
  // Replay original fullscreen quad using native vertex shader & matrices.
  // Redirect only our private draw. Native half-res pass runs afterward.
  auto fullvp=vp;fullvp.Width=float(d1.Width);fullvp.Height=float(d1.Height);
  ID3D11RenderTargetView* frt=s.full_rt.Get();ctx->OMSetRenderTargets(1,&frt,nullptr);ctx->RSSetViewports(1,&fullvp);
  ctx->PSSetShader(wc?s.wc_motion.Get():s.motion.Get(),nullptr,0);replay(ctx,count,first,base,indexed);
  ID3D11RenderTargetView* original=rt[0].Get();ctx->OMSetRenderTargets(1,&original,nullptr);ctx->RSSetViewports(1,&vp);
  s.half_id=target;s.source_id=r1;s.ready=true;s.wc_ready=wc;
  if(++s.generated==1)log("[Disrupt Enhanced] First full-render-resolution configurable motion pass");
 }else if(h==COMPOSITE){
  ID3D11ShaderResourceView* replacement=enhanced_composite?s.full_srv.Get():sr[0].Get();ctx->PSSetShaderResources(0,1,&replacement);
  ctx->PSSetShader(wc?s.wc_composite.Get():s.composite.Get(),nullptr,0);replay(ctx,count,first,base,indexed);
  replacement=sr[0].Get();ctx->PSSetShaderResources(0,1,&replacement);
  s.ready=false;if(enhanced_composite&&++s.composited==1){char msg[128];sprintf_s(msg,"[Disrupt Enhanced] First native pre-HUD composite replacement: target fmt=%u view=%u",unsigned(td.Format),unsigned(rv.Format));log(msg);}

 }else{
  ctx->PSSetShader(wc?s.wc_bloom.Get():s.bloom.Get(),nullptr,0);replay(ctx,count,first,base,indexed);
  if(++s.bloomed==1)log("[Disrupt Enhanced] First native bloom override");
  if(grading&&++s.graded==1)log("[Disrupt Enhanced] First independent pre-HUD atmosphere pass");
 }
 ctx->PSSetShader(ps.Get(),nullptr,0);cb=old13.Get();ctx->PSSetConstantBuffers(13,1,&cb);
 return h!=MOTION;
}
bool draw(ra::command_list* c,uint32_t n,uint32_t i,uint32_t f,uint32_t fi){return process(c,n,i,f,0,fi,false);}
bool draw_indexed(ra::command_list* c,uint32_t n,uint32_t i,uint32_t f,int32_t b,uint32_t fi){return process(c,n,i,f,b,fi,true);}
void present(reshade::api::effect_runtime* r){
 if(r->get_device()->get_api()!=ra::device_api::d3d11)return;
 std::lock_guard lock(mutex);auto it=states.find(r->get_device());if(it==states.end())return;auto& s=it->second;
 s.ready=false;s.half_id.Reset();s.source_id.Reset();
 ggen=s.generated;gcomp=s.composited;gbloom=s.bloomed;ggrade=s.graded;gskip=s.skips;gw=s.w;gh=s.h;
 if(++s.frames%300==0){char b[240];sprintf_s(b,"[Disrupt Enhanced] frames=%llu full=%llu composite=%llu bloom=%llu grade=%llu skips=%llu size=%ux%u",s.frames,s.generated,s.composited,s.bloomed,s.graded,s.skips,s.w,s.h);log(b);}
 if(dirty&&GetTickCount64()-edited>500){char msg[200];sprintf_s(msg,"[Disrupt Enhanced] settings: MB=%d shutter=%.0f bloom=%.0f spread=%.0f grade=%d strength=%.0f",enabled,shutter,bloomIntensity,bloomSpread,grade,gradeStrength);log(msg);save();}
}
void overlay(reshade::api::effect_runtime*){
 if(!imgui_function_table_instance())return;
 std::lock_guard lock(mutex);bool changed=false;
 ImGui::TextUnformatted("Watch Dogs Enhanced | VMB2 pass diagnostic");
 ImGui::Text("Full blur: %llu | Composites: %llu",ggen,gcomp);
 ImGui::Text("Bloom: %llu | Skips: %llu | %ux%u",gbloom,gskip,gw,gh);
 ImGui::Text("Atmosphere passes: %llu",ggrade);
 changed|=ImGui::Checkbox("Vector Motion Blur",&enabled);
 changed|=ImGui::Checkbox("Legacy native mask rejection",&legacy_guards);
 ImGui::TextUnformatted("Off bypasses native mask; adaptive velocity weighting remains.");
 changed|=ImGui::SliderFloat("Shutter speed",&shutter,0,100,"%.0f%%");
 changed|=ImGui::SliderInt("Motion Blur Quality",&mb_quality,0,1,mb_quality?"Quality (16 samples)":"Performance (8 samples)");
 changed|=ImGui::SliderFloat("Maximum travel (1080p px)",&cap,8,192,"%.0f");
 changed|=ImGui::SliderFloat("Native mask rejection",&mask,0,100,"%.0f%%");
 ImGui::Separator();
 changed|=ImGui::SliderFloat("Bloom intensity",&bloomIntensity,0,300,"%.0f%%");
 changed|=ImGui::SliderFloat("Bloom spread",&bloomSpread,100,250,"%.0f%%");
 changed|=ImGui::SliderFloat("Bloom softness",&bloomSoftness,0,100,"%.0f%%");
 changed|=ImGui::SliderFloat("Chromatic aberration",&caStrength,0,100,"%.0f%%");
 ImGui::Separator();
 changed|=ImGui::Checkbox("Urban Decay / Rockport",&grade);
 changed|=ImGui::SliderFloat("Rockport intensity",&gradeStrength,0,100,"%.0f%%");
 changed|=ImGui::SliderFloat("Saturation",&saturation,0,150,"%.0f%%");
 changed|=ImGui::SliderFloat("Contrast",&contrast,-100,100,"%.0f%%");
 changed|=ImGui::SliderFloat("Temperature",&temp,-100,100,"%.0f%%");
 if(ImGui::Button("Reset manual color")){saturation=100;contrast=0;temp=0;changed=true;}
 ImGui::TextUnformatted("Manual color works independently of Rockport and motion blur.");
 ImGui::TextUnformatted("Native Motion Blur required only for Vector MB.");
 if(changed){dirty=true;edited=GetTickCount64();}
}
}
extern "C" __declspec(dllexport) const char* NAME="Watch Dogs Enhanced";
extern "C" __declspec(dllexport) const char* DESCRIPTION="Native motion blur, bloom and Urban Decay.";
BOOL APIENTRY DllMain(HMODULE m,DWORD reason,LPVOID){
 if(reason==DLL_PROCESS_ATTACH){
  if(!reshade::register_addon(m))return FALSE;
  GetModuleFileNameW(m,ini,MAX_PATH);auto* slash=wcsrchr(ini,L'\\');if(!slash)return FALSE;wcscpy_s(slash+1,MAX_PATH-(slash+1-ini),L"WatchDogs-Enhanced.ini");
  rtss_mode=std::min(4u,GetPrivateProfileIntW(L"Enhanced",L"RTSSDiagnosticMode",0,ini));
  rtss_mask=GetPrivateProfileIntW(L"Enhanced",L"RTSSPassBypass",0,ini)&7u;
  enabled=GetPrivateProfileIntW(L"Enhanced",L"Enabled",1,ini)!=0;grade=GetPrivateProfileIntW(L"Enhanced",L"UrbanDecay",0,ini)!=0;
  legacy_guards=GetPrivateProfileIntW(L"Enhanced",L"LegacyGuards",1,ini)!=0;
  mb_quality=readf(L"MotionBlurQuality",0,0,1)>=.5f?1:0;
  shutter=readf(L"ShutterSpeed",50,0,100);cap=readf(L"MaxTravel",96,8,192);mask=readf(L"MaskRejection",0,0,100);
  gradeStrength=readf(L"GradeStrength",65,0,100);saturation=readf(L"ColorSaturation",100,0,150);contrast=readf(L"ColorContrast",0,-100,100);temp=readf(L"ColorTemperature",0,-100,100);
  bloomIntensity=readf(L"BloomIntensity",100,0,300);bloomSpread=readf(L"BloomSpread",100,100,250);bloomSoftness=readf(L"BloomSoftness",0,0,100);caStrength=readf(L"ChromaticAberration",0,0,100);
  char rtss_msg[100];sprintf_s(rtss_msg,"[Disrupt RTSS diagnostic] Mode=%u PassBypass=%u",rtss_mode,rtss_mask);log(rtss_msg);
  if(rtss_mode>=4)return TRUE;
  reshade::register_event<reshade::addon_event::init_pipeline>(init_pipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(destroy_pipeline);
  reshade::register_event<reshade::addon_event::destroy_device>(destroy_device);
  reshade::register_event<reshade::addon_event::destroy_command_list>(destroy_command_list);
  reshade::register_event<reshade::addon_event::bind_pipeline>(bind_pipeline);
  if(rtss_mode<3){
   reshade::register_event<reshade::addon_event::draw>(draw);
   reshade::register_event<reshade::addon_event::draw_indexed>(draw_indexed);
  }
  reshade::register_event<reshade::addon_event::reshade_present>(present);
  if(rtss_mode==0)reshade::register_overlay("Watch Dogs Enhanced",overlay);
 }else if(reason==DLL_PROCESS_DETACH){if(rtss_mode==0)reshade::unregister_overlay("Watch Dogs Enhanced",overlay);reshade::unregister_addon(m);}
 return TRUE;
}
