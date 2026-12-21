// Standalone native Dunia capture, ReShade API 20, D3D11 only.
// Shader hashes and binding discovery credited to HenDGS/fc5-dlss and Luma Framework.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11_1.h>
#include <wrl/client.h>
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <unordered_map>
#include <mutex>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <vector>
#include <string>
#include <unordered_set>
#include <filesystem>
#include <fstream>
#include "VectorMBBytecode.h"
#include "LensPrefilterBytecode.h"
#include "NativeMotionBytecode.h"
#include "BloomCombineBytecode.h"
#include "BloomHorizontalBytecode.h"
#include "BloomVerticalBytecode.h"
#include "NativeAOBytecode.h"
#include "NativeGTAOBytecode.h"
#include "FullscreenBytecode.h"
using Microsoft::WRL::ComPtr;
namespace ra=reshade::api;
namespace {
constexpr uint32_t MV=0x47C5C6CD,TAA=0x902DA714,ADS=0x76DF16DF,SHARP=0xF73CAD14;
constexpr uint32_t BLOOM=0xEFFB79F3,BLOOM_H=0xFA1DB6EB,BLOOM_V=0x0E96B0E3;
constexpr uint32_t AO=0xFB591A4C,AO_PRODUCER=0xDC828D1B,UI_COMPOSITE=0x765C1510;
constexpr const char* enhanced_overlay="FarCry Enhanced";
struct Snapshot {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    UINT width=0,height=0;
};
struct State {
    std::unordered_map<uint64_t,uint32_t> hashes;
    struct Bound { uint32_t ps=0,cs=0; };
    std::unordered_map<ra::command_list*,Bound> bound;
    ComPtr<ID3D11ShaderResourceView> producer_depth;
    ComPtr<ID3D11Resource> producer_motion, taa_target, upscale_target;
    Snapshot motion, depth;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> cb;
    Snapshot full;
    ComPtr<ID3D11UnorderedAccessView> full_uav;
    ComPtr<ID3D11ComputeShader> full_cs;
    ComPtr<ID3D11PixelShader> bloom_ps[3];
    ComPtr<ID3D11Buffer> bloom_cb;
    Snapshot ao_copy,post_scene,lens_scene;
    ComPtr<ID3D11ComputeShader> lens_cs;
    ComPtr<ID3D11UnorderedAccessView> lens_uav;
    uint64_t lens_count=0;
    ComPtr<ID3D11VertexShader> post_vs;
    ComPtr<ID3DDeviceContextState> post_state;
    uint64_t post_count=0,post_guard_skips=0;
    ComPtr<ID3D11ComputeShader> ao_cs,gtao_cs;
    ComPtr<ID3D11Buffer> gtao_cb;
    uint64_t gtao_count=0,gtao_skip=0;
    bool gtao_active=false;
    ComPtr<ID3D11Buffer> ao_cb;
    uint64_t ao_count=0;
    bool full_ready=false;
    uint64_t full_count=0,bloom_count=0;
    UINT width=0,height=0;
    bool ready=false,done=false;
    bool trace=false, trace_pending=false, last_drawn=false; UINT trace_count=0,last_trace_count=0;
    uint64_t frames=0, producers=0, captures=0, draws=0, skips=0;
    bool dump_all=false;
    std::unordered_set<uint64_t> trace_shaders;
    std::vector<std::string> trace_lines;
};
std::recursive_mutex mutex;
std::unordered_map<ra::device*,State> states;
thread_local bool busy=false;
// Startup-only diagnostic mode, default zero preserves all effects.
unsigned rtss_mode=0;
// Independent pass bypasses for RTSS isolation; no saved visual settings changed.
unsigned rtss_mask=0;
bool post_manual_state=true;
bool ca_prefilter=true;
constexpr unsigned RTSS_POST=1,RTSS_BLOOM=2,RTSS_AO=4,RTSS_MV=8,RTSS_SHARP=16,RTSS_SNAPSHOT=32;
struct Guard { Guard(){busy=true;} ~Guard(){busy=false;} };
bool enabled=true,no_sharpen=true;
bool native_motion=false;
float bloom_intensity=100,bloom_radius=100,bloom_softness=0,ca_strength=0;
float ao_intensity=100;
float lensPower=0,lensRadius=100,lensQuality=1;float gtao_radius=100,edge_blur=50,gtao_softness=60;
int ao_mode=0,gtao_quality=1; // 0 SSBC, 1 experimental GTAO
uint64_t gui_gtao_count=0,gui_gtao_skip=0;
uint64_t gui_ao_count=0;
bool dedicated_gui=true,upscale_route=true;
uint64_t gui_post_count=0;
uint64_t gui_full_count=0,gui_bloom_count=0;bool gui_full_ready=false;
int diagnostic=0; // session only: 0 off, 1 motion, 2 depth, 3 rejection, 4 passthrough marker
bool dirty=false; ULONGLONG edited_at=0;
bool gui_enabled=true,gui_registered=false,trace_requested=false,full_requested=false;
struct ShaderBytes { std::vector<unsigned char> code; };
std::unordered_map<uint64_t,ShaderBytes> shader_cache;
size_t cached_bytes=0;uint64_t cache_misses=0;
constexpr size_t cache_limit=64ull*1024*1024, count_limit=8192;
constexpr uint64_t shader_key(unsigned stage,uint32_t h){return (uint64_t(stage)<<32)|h;}
const char* stage_name(unsigned stage){switch(stage){case 1:return "ps";case 2:return "cs";case 3:return "vs";case 4:return "gs";case 5:return "hs";case 6:return "ds";default:return "unknown";}}
unsigned shader_stage(ra::pipeline_subobject_type t){
    switch(t){case ra::pipeline_subobject_type::pixel_shader:return 1;
    case ra::pipeline_subobject_type::compute_shader:return 2;
    case ra::pipeline_subobject_type::vertex_shader:return 3;
    case ra::pipeline_subobject_type::geometry_shader:return 4;
    case ra::pipeline_subobject_type::hull_shader:return 5;
    case ra::pipeline_subobject_type::domain_shader:return 6;
    default:return 0;}
}
bool priority_shader(unsigned stage,uint32_t h){
    if(stage==2)return h==MV||h==AO||h==AO_PRODUCER;
    if(stage!=1)return false;
    switch(h){case TAA:case ADS:case SHARP:case UI_COMPOSITE:case 0xB6F50FCC:case 0xDDF90E9D:
    case 0xB3A0DB27:case 0xFA1DB6EB:case 0x0E96B0E3:case 0xF33D465D:
    case 0xEFFB79F3:case 0x0CABDEC7:case 0x18AEF75C:case 0x94831F7C:
    case 0x81D855F0:case 0xE5DF6085:case 0x3D61F4EA:case 0x077F3E8E:return true;
    default:return false;}
}
size_t last_dump_count=0,last_dump_missing=0;
struct GuiStats { bool valid=false,last_drawn=false,trace=false,trace_pending=false; UINT width=0,height=0,mw=0,mh=0,dw=0,dh=0,last_trace=0; uint64_t producers=0,captures=0,draws=0,skips=0; };
GuiStats gui_stats;
float shutter=50,scale_x=1,scale_y=1,max_travel=24;
int mb_quality=0;
float dlss_shutter_scale=65;
bool rockport=false;
bool legacy_guards=true;
float rockport_strength=65;
float saturation=73,contrast=30,temperature=-100,darkness=0;
float depth_reject=100,velocity_reject=100,color_reject=100,edge_protect=100,weapon_protect=100;
wchar_t ini[MAX_PATH]{};
bool keys[6]{};
bool key(int n,int vk) { bool v=(GetAsyncKeyState(vk)&0x8000)!=0;bool hit=v&&!keys[n];keys[n]=v;return hit; }
float readFloat(const wchar_t* name,float def,float lo,float hi) {
    wchar_t buf[64],fallback[32];swprintf_s(fallback,L"%.3f",def);
    GetPrivateProfileStringW(L"VectorMB",name,fallback,buf,64,ini);
    wchar_t* end=nullptr;float v=wcstof(buf,&end);
    return end!=buf&&std::isfinite(v)?std::clamp(v,lo,hi):def;
}
void saveFloat(const wchar_t* name,float value) {
    wchar_t buf[64];swprintf_s(buf,L"%.3f",value);
    WritePrivateProfileStringW(L"VectorMB",name,buf,ini);
}
void save() {
    WritePrivateProfileStringW(L"VectorMB",L"Enabled",enabled?L"1":L"0",ini);
    WritePrivateProfileStringW(L"VectorMB",L"LegacyGuards",legacy_guards?L"1":L"0",ini);
    WritePrivateProfileStringW(L"VectorMB",L"DisableSharpening",no_sharpen?L"1":L"0",ini);
    WritePrivateProfileStringW(L"VectorMB",L"RockportEnabled",rockport?L"1":L"0",ini);
    saveFloat(L"MotionBlurQuality",float(mb_quality));saveFloat(L"ShutterSpeed",shutter);saveFloat(L"DLSSShutterScale",dlss_shutter_scale);saveFloat(L"VelocityScaleX",scale_x);
    saveFloat(L"VelocityScaleY",scale_y);saveFloat(L"MaxTravel1080p",max_travel);
    saveFloat(L"RockportStrength",rockport_strength);saveFloat(L"Saturation",saturation);
    saveFloat(L"Contrast",contrast);saveFloat(L"Temperature",temperature);saveFloat(L"Darkness",darkness);
    WritePrivateProfileStringW(L"VectorMB",L"NativeMotion",native_motion?L"1":L"0",ini);
    saveFloat(L"BloomIntensity",bloom_intensity);saveFloat(L"BloomRadius",bloom_radius);saveFloat(L"BloomSoftness",bloom_softness);saveFloat(L"ChromaticAberration",ca_strength);
    WritePrivateProfileStringW(L"VectorMB",L"ForegroundProtection",nullptr,ini);
    saveFloat(L"LensPower",lensPower);saveFloat(L"LensRadius",lensRadius);saveFloat(L"LensQuality",lensQuality);saveFloat(L"MotionEdgeBlend",edge_blur);
    WritePrivateProfileStringW(L"VectorMB",L"EarlyDLSSBlur",upscale_route?L"1":L"0",ini);
    saveFloat(L"AOIntensity",ao_intensity);saveFloat(L"GTAORadius",gtao_radius);saveFloat(L"GTAOSoftness",gtao_softness);
    WritePrivateProfileStringW(L"VectorMB",L"AOMode",ao_mode==1?L"1":L"0",ini);
    WritePrivateProfileStringW(L"VectorMB",L"GTAOQuality",gtao_quality==0?L"0":gtao_quality==1?L"1":L"2",ini);
    saveFloat(L"DepthRejection",depth_reject);saveFloat(L"VelocityRejection",velocity_reject);
    saveFloat(L"ColorRejection",color_reject);saveFloat(L"EdgeProtection",edge_protect);saveFloat(L"WeaponProtection",weapon_protect);
    dirty=false;
}
void markEdited() {dirty=true;edited_at=GetTickCount64();}

void log(const char* msg) { reshade::log::message(reshade::log::level::info,msg); }
uint32_t crc(const void* data,size_t n) {
    uint32_t x=~0u;auto p=static_cast<const unsigned char*>(data);
    while(n--) {x^=*p++;for(int k=0;k<8;++k)x=(x>>1)^((0u-(x&1u))&0xEDB88320u);}
    return ~x;
}
void init_pipeline(ra::device* d,ra::pipeline_layout,uint32_t n,const ra::pipeline_subobject* so,ra::pipeline p) {
    if(busy||d->get_api()!=ra::device_api::d3d11) return;
    for(uint32_t i=0;i<n;++i) {
        const unsigned stage=shader_stage(so[i].type);
        if(!stage)continue;
        if(!so[i].count||!so[i].data) continue;
        auto& sh=*static_cast<const ra::shader_desc*>(so[i].data);
        if(!sh.code||!sh.code_size) continue;
        auto h=crc(sh.code,sh.code_size);
        std::lock_guard lock(mutex);
        if(stage==1||stage==2)states[d].hashes[p.handle]=h;
        const uint64_t k=shader_key(stage,h);
        if(shader_cache.find(k)!=shader_cache.end())continue;
        // Reserve capacity for the known temporal and atmosphere shaders.
        const size_t reserve=priority_shader(stage,h)?0:4ull*1024*1024;
        if(sh.code_size>1024*1024||cached_bytes+sh.code_size>cache_limit-reserve||
            shader_cache.size()>=count_limit-(reserve?64:0)){++cache_misses;continue;}
        const auto* bytes=static_cast<const unsigned char*>(sh.code);
        if(sh.code_size<4||memcmp(bytes,"DXBC",4)!=0)continue;
        try {
            ShaderBytes entry;entry.code.assign(bytes,bytes+sh.code_size);
            shader_cache.emplace(k,std::move(entry));cached_bytes+=sh.code_size;
        }catch(...){++cache_misses;}
    }
}
void destroy_pipeline(ra::device* d,ra::pipeline p) {
    std::lock_guard lock(mutex);auto it=states.find(d);if(it!=states.end())it->second.hashes.erase(p.handle);
}
void destroy_device(ra::device* d) { std::lock_guard lock(mutex);states.erase(d);gui_stats={}; }
void destroy_command_list(ra::command_list* cl) {
    std::lock_guard lock(mutex);
    for(auto& pair:states)pair.second.bound.erase(cl);
}
void bind_pipeline(ra::command_list* cl,ra::pipeline_stage stages,ra::pipeline p) {
    if(busy||cl->get_device()->get_api()!=ra::device_api::d3d11)return;
    const uint32_t mask=static_cast<uint32_t>(stages);
    const bool pixel=(mask&static_cast<uint32_t>(ra::pipeline_stage::pixel_shader))!=0;
    const bool compute=(mask&static_cast<uint32_t>(ra::pipeline_stage::compute_shader))!=0;
    if(!pixel&&!compute)return;
    std::lock_guard lock(mutex);
    auto it=states.find(cl->get_device());if(it==states.end())return;
    auto& st=it->second;auto found=st.hashes.find(p.handle);
    const uint32_t h=found==st.hashes.end()?0:found->second;
    auto& b=st.bound[cl];if(pixel)b.ps=h;if(compute)b.cs=h;
}
ID3D11DeviceContext* context(ra::command_list* c) {
    if(c->get_device()->get_api()!=ra::device_api::d3d11) return nullptr;
    auto* ctx=reinterpret_cast<ID3D11DeviceContext*>(c->get_native());
    return ctx&&ctx->GetType()==D3D11_DEVICE_CONTEXT_IMMEDIATE?ctx:nullptr;
}
uint32_t hash(State& s,IUnknown* p) { auto i=s.hashes.find(reinterpret_cast<uint64_t>(p));return i==s.hashes.end()?0:i->second; }
bool texture(ID3D11Resource* r,D3D11_TEXTURE2D_DESC& desc) {
    ComPtr<ID3D11Texture2D> t;
    if(!r||FAILED(r->QueryInterface(IID_PPV_ARGS(t.GetAddressOf()))))return false;
    t->GetDesc(&desc);return desc.ArraySize==1&&desc.MipLevels==1&&desc.SampleDesc.Count==1;
}
bool typed(ID3D11ShaderResourceView* v,DXGI_FORMAT fmt) {
    if(!v)return false;D3D11_SHADER_RESOURCE_VIEW_DESC d{};v->GetDesc(&d);
    return d.Format==fmt&&d.ViewDimension==D3D11_SRV_DIMENSION_TEXTURE2D&&d.Texture2D.MostDetailedMip==0;
}
bool copy(ID3D11DeviceContext* ctx,ID3D11ShaderResourceView* srv,DXGI_FORMAT fmt,Snapshot& out) {
    if(!typed(srv,fmt))return false;
    ComPtr<ID3D11Resource> src;srv->GetResource(src.GetAddressOf());
    D3D11_TEXTURE2D_DESC sd{};if(!texture(src.Get(),sd))return false;
    if(fmt==DXGI_FORMAT_R32_FLOAT&&sd.Format!=fmt&&sd.Format!=DXGI_FORMAT_R32_TYPELESS)return false;
    if(fmt==DXGI_FORMAT_R8G8_UNORM&&sd.Format!=fmt&&sd.Format!=DXGI_FORMAT_R8G8_TYPELESS)return false;
    if(!out.view||out.width!=sd.Width||out.height!=sd.Height) {
        ComPtr<ID3D11Device> dev;ctx->GetDevice(dev.GetAddressOf());
        D3D11_TEXTURE2D_DESC td{};td.Width=sd.Width;td.Height=sd.Height;
        td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;td.Format=fmt;
        td.Usage=D3D11_USAGE_DEFAULT;td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        Snapshot tmp;
        if(FAILED(dev->CreateTexture2D(&td,nullptr,tmp.texture.GetAddressOf()))||
           FAILED(dev->CreateShaderResourceView(tmp.texture.Get(),nullptr,tmp.view.GetAddressOf())))return false;
        tmp.width=td.Width;tmp.height=td.Height;out=std::move(tmp);
    }
    ctx->CopyResource(out.texture.Get(),src.Get());return true;
}
void trace_compute(State& s,ID3D11DeviceContext* ctx,uint32_t h,uint32_t x,uint32_t y,uint32_t z) {
    if(!s.trace||!h||s.trace_count>=160)return;
    s.trace_shaders.insert(shader_key(2,h));
    char msg[1024];int used=sprintf_s(msg,"[DuniaTrace] frame=%llu seq=%u CS=%08X groups=%u,%u,%u",s.frames,++s.trace_count,h,x,y,z);
    ID3D11ShaderResourceView* srvs[4]{};ID3D11UnorderedAccessView* uavs[4]{};
    ctx->CSGetShaderResources(0,4,srvs);ctx->CSGetUnorderedAccessViews(0,4,uavs);
    for(unsigned i=0;i<8;++i){
        ComPtr<ID3D11Resource> res;unsigned fmt=0;
        if(i<4){ComPtr<ID3D11ShaderResourceView> v;v.Attach(srvs[i]);if(v){v->GetResource(res.GetAddressOf());D3D11_SHADER_RESOURCE_VIEW_DESC d{};v->GetDesc(&d);fmt=d.Format;}}
        else {ComPtr<ID3D11UnorderedAccessView> v;v.Attach(uavs[i-4]);if(v){v->GetResource(res.GetAddressOf());D3D11_UNORDERED_ACCESS_VIEW_DESC d{};v->GetDesc(&d);fmt=d.Format;}}
        D3D11_TEXTURE2D_DESC td{};
        if(texture(res.Get(),td)&&used>0&&used<850){int a=sprintf_s(msg+used,sizeof(msg)-used," %c%u=%p %ux%u fmt=%u",i<4?'t':'u',i%4,static_cast<void*>(res.Get()),td.Width,td.Height,fmt);if(a>0)used+=a;}
    }
    if(used>0){log(msg);s.trace_lines.emplace_back(msg);}
}
// Reconstruct the original producer's selected per-pixel branch without its neighborhood dilation.
// Native inputs and constant buffer remain bound; only our private u0 and CS are temporary.
bool reconstruct_motion(State& s,ID3D11DeviceContext* ctx) {
    ID3D11ShaderResourceView* raw[5]{};ctx->CSGetShaderResources(0,5,raw);
    ComPtr<ID3D11ShaderResourceView> views[5];for(int i=0;i<5;++i)views[i].Attach(raw[i]);
    if(!typed(views[0].Get(),DXGI_FORMAT_R32_FLOAT)||!typed(views[1].Get(),DXGI_FORMAT_R16_FLOAT)||
       !typed(views[3].Get(),DXGI_FORMAT_R8G8B8A8_UNORM)||
       !(typed(views[4].Get(),DXGI_FORMAT_R8G8_UNORM)||typed(views[4].Get(),DXGI_FORMAT_R8G8B8A8_UNORM)))return false;
    UINT width=0,height=0;
    for(int i:{0,1,3,4}){
        ComPtr<ID3D11Resource> r;views[i]->GetResource(r.GetAddressOf());D3D11_TEXTURE2D_DESC td{};
        if(!texture(r.Get(),td))return false;
        if(i==0){width=td.Width;height=td.Height;}
        else if(width!=td.Width||height!=td.Height)return false;
    }
    if(!width||!height||width>8192||height>8192)return false;
    ComPtr<ID3D11Buffer> temporal;ctx->CSGetConstantBuffers(0,1,temporal.GetAddressOf());
    if(!temporal)return false;D3D11_BUFFER_DESC bd{};temporal->GetDesc(&bd);if(bd.ByteWidth<128)return false;
    ComPtr<ID3D11Device> dev;ctx->GetDevice(dev.GetAddressOf());
    if(!s.full_cs&&FAILED(dev->CreateComputeShader(g_NativeMotion,sizeof(g_NativeMotion),nullptr,s.full_cs.GetAddressOf())))return false;
    if(!s.full.view||!s.full_uav||s.full.width!=width||s.full.height!=height){
        Snapshot tmp;ComPtr<ID3D11UnorderedAccessView> u;
        D3D11_TEXTURE2D_DESC td{};td.Width=width;td.Height=height;td.MipLevels=td.ArraySize=td.SampleDesc.Count=1;
        td.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;td.Usage=D3D11_USAGE_DEFAULT;td.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
        if(FAILED(dev->CreateTexture2D(&td,nullptr,tmp.texture.GetAddressOf()))||
           FAILED(dev->CreateShaderResourceView(tmp.texture.Get(),nullptr,tmp.view.GetAddressOf()))||
           FAILED(dev->CreateUnorderedAccessView(tmp.texture.Get(),nullptr,u.GetAddressOf())))return false;
        tmp.width=width;tmp.height=height;s.full=std::move(tmp);s.full_uav=std::move(u);
    }
    ID3D11ClassInstance* classes[256]{};UINT cn=256;ComPtr<ID3D11ComputeShader> prior;
    ctx->CSGetShader(prior.GetAddressOf(),classes,&cn);
    for(UINT i=0;i<std::min(cn,256u);++i)if(classes[i])classes[i]->Release();
    if(cn||!prior)return false;
    ComPtr<ID3D11UnorderedAccessView> old;ctx->CSGetUnorderedAccessViews(0,1,old.GetAddressOf());if(!old)return false;
    ID3D11UnorderedAccessView* u=s.full_uav.Get();UINT keep=UINT(-1);
    ctx->CSSetUnorderedAccessViews(0,1,&u,&keep);
    ctx->CSSetShader(s.full_cs.Get(),nullptr,0);ctx->Dispatch((width+7)/8,(height+7)/8,1);
    ctx->CSSetShader(prior.Get(),nullptr,0);u=old.Get();ctx->CSSetUnorderedAccessViews(0,1,&u,&keep);
    if(++s.full_count==1)log("[DuniaMotion] First undilated full-resolution dispatch succeeded");
    return true;
}
// Replay the exact native SSBC dispatch, then adjust only its scalar visibility
// output using a private copy. No readback or shared constant-buffer modification.
// Guard all resources before issuing either dispatch; on mismatch use original.
bool adjust_ao(State& s,ID3D11DeviceContext* ctx,UINT x,UINT y,UINT z){
    const bool gtao=ao_mode==1&&s.gtao_active;
    if((ao_intensity==100.f&&(!gtao||gtao_softness==0.f))||z!=1)return false;
    ComPtr<ID3D11ShaderResourceView> input;ctx->CSGetShaderResources(0,1,input.GetAddressOf());
    if(!typed(input.Get(),DXGI_FORMAT_R32_UINT))return false;
    ComPtr<ID3D11UnorderedAccessView> output,edges;
    ctx->CSGetUnorderedAccessViews(0,1,output.GetAddressOf());
    ctx->CSGetUnorderedAccessViews(1,1,edges.GetAddressOf());
    if(!output||!edges)return false;
    D3D11_UNORDERED_ACCESS_VIEW_DESC od{},ed{};output->GetDesc(&od);edges->GetDesc(&ed);
    if(od.Format!=DXGI_FORMAT_R8_UNORM||ed.Format!=DXGI_FORMAT_R8G8_UNORM||
       od.ViewDimension!=D3D11_UAV_DIMENSION_TEXTURE2D||od.Texture2D.MipSlice||
       ed.ViewDimension!=D3D11_UAV_DIMENSION_TEXTURE2D||ed.Texture2D.MipSlice)return false;
    ComPtr<ID3D11Resource> dst,src,edge;output->GetResource(dst.GetAddressOf());input->GetResource(src.GetAddressOf());edges->GetResource(edge.GetAddressOf());
    D3D11_TEXTURE2D_DESC td{},sd{},et{};
    if(!texture(dst.Get(),td)||!texture(src.Get(),sd)||!texture(edge.Get(),et)||
       dst.Get()==src.Get()||dst.Get()==edge.Get()||
       (td.Format!=DXGI_FORMAT_R8_UNORM&&td.Format!=DXGI_FORMAT_R8_TYPELESS)||
       td.Width!=sd.Width||td.Height!=sd.Height||td.Width!=et.Width||td.Height!=et.Height||
       !td.Width||!td.Height||x!=(td.Width+7)/8||y!=(td.Height+7)/8)return false;
    ComPtr<ID3D11Buffer> original_cb;ctx->CSGetConstantBuffers(0,1,original_cb.GetAddressOf());
    if(!original_cb)return false;D3D11_BUFFER_DESC bd{};original_cb->GetDesc(&bd);if(bd.ByteWidth<144)return false;
    ComPtr<ID3D11Device> dev;ctx->GetDevice(dev.GetAddressOf());
    UINT support=0;if(FAILED(dev->CheckFormatSupport(DXGI_FORMAT_R8_UNORM,&support))||!(support&D3D11_FORMAT_SUPPORT_TYPED_UNORDERED_ACCESS_VIEW))return false;
    if(!s.ao_cs&&FAILED(dev->CreateComputeShader(g_NativeAO,sizeof(g_NativeAO),nullptr,s.ao_cs.GetAddressOf())))return false;
    if(!s.ao_cb){D3D11_BUFFER_DESC cb{};cb.ByteWidth=16;cb.Usage=D3D11_USAGE_DEFAULT;cb.BindFlags=D3D11_BIND_CONSTANT_BUFFER;if(FAILED(dev->CreateBuffer(&cb,nullptr,s.ao_cb.GetAddressOf())))return false;}
    if(!s.ao_copy.view||s.ao_copy.width!=td.Width||s.ao_copy.height!=td.Height){
        Snapshot tmp;D3D11_TEXTURE2D_DESC cd{};cd.Width=td.Width;cd.Height=td.Height;cd.ArraySize=cd.MipLevels=cd.SampleDesc.Count=1;
        cd.Format=DXGI_FORMAT_R8_UNORM;cd.Usage=D3D11_USAGE_DEFAULT;cd.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        if(FAILED(dev->CreateTexture2D(&cd,nullptr,tmp.texture.GetAddressOf()))||FAILED(dev->CreateShaderResourceView(tmp.texture.Get(),nullptr,tmp.view.GetAddressOf())))return false;
        tmp.width=td.Width;tmp.height=td.Height;s.ao_copy=std::move(tmp);
    }
    ID3D11ClassInstance* classes[256]{};UINT cn=256;ComPtr<ID3D11ComputeShader> prior;
    ctx->CSGetShader(prior.GetAddressOf(),classes,&cn);
    for(UINT i=0;i<std::min(cn,256u);++i)if(classes[i])classes[i]->Release();
    if(cn||!prior)return false;
    ComPtr<ID3D11Buffer> old;ctx->CSGetConstantBuffers(13,1,old.GetAddressOf());
    ComPtr<ID3D11ShaderResourceView> old_depth;
    ctx->CSGetShaderResources(1,1,old_depth.GetAddressOf());
    const float values[4]={ao_intensity/100.f,gtao?gtao_softness/100.f:0.f,gtao?1.f:0.f,0};
    ctx->UpdateSubresource(s.ao_cb.Get(),0,nullptr,values,0,0);
    ctx->Dispatch(x,y,z); // original shader, exactly once
    UINT keep=UINT(-1);ID3D11UnorderedAccessView* u=nullptr;
    ctx->CSSetUnorderedAccessViews(0,1,&u,&keep);
    ctx->CopyResource(s.ao_copy.texture.Get(),dst.Get());
    ID3D11ShaderResourceView* v=s.ao_copy.view.Get();
    ID3D11ShaderResourceView* ao_inputs[2]={v,gtao?input.Get():nullptr};
    ctx->CSSetShaderResources(0,2,ao_inputs);
    u=output.Get();ctx->CSSetUnorderedAccessViews(0,1,&u,&keep);
    ID3D11Buffer* cb=s.ao_cb.Get();ctx->CSSetConstantBuffers(13,1,&cb);
    ctx->CSSetShader(s.ao_cs.Get(),nullptr,0);ctx->Dispatch(x,y,z);
    ctx->CSSetShader(prior.Get(),nullptr,0);cb=old.Get();ctx->CSSetConstantBuffers(13,1,&cb);
    ID3D11ShaderResourceView* restored[2]={input.Get(),old_depth.Get()};ctx->CSSetShaderResources(0,2,restored);
    if(++s.ao_count==1)log("[DuniaAO] First native SSBC intensity override dispatched");
    return true;
}
// Exact captured SSBC producer layout. Preserve packed depth and native downstream filters.
bool replace_gtao(State& s,ID3D11DeviceContext* ctx,UINT x,UINT y,UINT z){
    auto fail=[&](){if(++s.gtao_skip==1)log("[DuniaGTAO] Producer layout rejected; using native SSBC");return false;};
    s.gtao_active=false;
    if(ao_mode!=1)return false;
    if(z!=1)return fail();
    ComPtr<ID3D11ShaderResourceView> dep,norm;
    ctx->CSGetShaderResources(0,1,dep.GetAddressOf());ctx->CSGetShaderResources(2,1,norm.GetAddressOf());
    if(!typed(dep.Get(),DXGI_FORMAT_R16_FLOAT)||!typed(norm.Get(),DXGI_FORMAT_R10G10B10A2_UNORM))return fail();
    ComPtr<ID3D11UnorderedAccessView> out;ctx->CSGetUnorderedAccessViews(0,1,out.GetAddressOf());
    if(!out)return fail();
    D3D11_UNORDERED_ACCESS_VIEW_DESC od{};out->GetDesc(&od);
    if(od.Format!=DXGI_FORMAT_R32_UINT||od.ViewDimension!=D3D11_UAV_DIMENSION_TEXTURE2D||od.Texture2D.MipSlice)return fail();
    ComPtr<ID3D11Resource> dr,nr,orr;
    dep->GetResource(dr.GetAddressOf());norm->GetResource(nr.GetAddressOf());out->GetResource(orr.GetAddressOf());
    D3D11_TEXTURE2D_DESC dd{},nd{},td{};
    if(!texture(dr.Get(),dd)||!texture(nr.Get(),nd)||!texture(orr.Get(),td)||dd.Width!=td.Width||dd.Height!=td.Height||
        nd.Width!=td.Width||nd.Height!=td.Height||!td.Width||!td.Height||x!=(td.Width+7)/8||y!=(td.Height+7)/8||
        dr.Get()==orr.Get()||nr.Get()==orr.Get())return fail();
    ComPtr<ID3D11Buffer> b0,b1,old;ctx->CSGetConstantBuffers(0,1,b0.GetAddressOf());ctx->CSGetConstantBuffers(1,1,b1.GetAddressOf());
    if(!b0||!b1)return fail();D3D11_BUFFER_DESC bd0{},bd1{};b0->GetDesc(&bd0);b1->GetDesc(&bd1);
    if(bd0.ByteWidth<512||bd1.ByteWidth<144)return fail();
    ComPtr<ID3D11Device> dev;ctx->GetDevice(dev.GetAddressOf());
    if(!s.gtao_cs&&FAILED(dev->CreateComputeShader(g_NativeGTAO,sizeof(g_NativeGTAO),nullptr,s.gtao_cs.GetAddressOf())))return fail();
    if(!s.gtao_cb){D3D11_BUFFER_DESC b{};b.ByteWidth=16;b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        if(FAILED(dev->CreateBuffer(&b,nullptr,s.gtao_cb.GetAddressOf())))return fail();}
    ID3D11ClassInstance* classes[256]{};UINT cn=256;ComPtr<ID3D11ComputeShader> prior;
    ctx->CSGetShader(prior.GetAddressOf(),classes,&cn);for(UINT i=0;i<std::min(cn,256u);++i)if(classes[i])classes[i]->Release();
    if(cn||!prior)return fail();
    ctx->CSGetConstantBuffers(13,1,old.GetAddressOf());
    const float values[4]={gtao_radius/100.f,float(gtao_quality+2),float(4+2*gtao_quality),gtao_softness/100.f};
    ctx->UpdateSubresource(s.gtao_cb.Get(),0,nullptr,values,0,0);
    ID3D11Buffer* cb=s.gtao_cb.Get();ctx->CSSetConstantBuffers(13,1,&cb);
    ctx->CSSetShader(s.gtao_cs.Get(),nullptr,0);ctx->Dispatch(x,y,z);
    ctx->CSSetShader(prior.Get(),nullptr,0);cb=old.Get();ctx->CSSetConstantBuffers(13,1,&cb);
    s.gtao_active=true;
    if(++s.gtao_count==1)log("[DuniaGTAO] First native packed horizon-AO dispatch succeeded");
    return true;
}
bool dispatch(ra::command_list* cl,uint32_t x,uint32_t y,uint32_t z) {
    if(busy||rtss_mode>=2)return false;
    std::lock_guard lock(mutex);auto it=states.find(cl->get_device());if(it==states.end())return false;
    auto& s=it->second;auto bound=s.bound.find(cl);
    if(bound==s.bound.end()||(!s.trace&&bound->second.cs!=MV&&(bound->second.cs!=AO||(ao_intensity==100.f&&!(ao_mode==1&&s.gtao_active&&gtao_softness>0.f)))&&(bound->second.cs!=AO_PRODUCER||ao_mode!=1))||!bound->second.cs)return false;
    auto* ctx=context(cl);if(!ctx)return false;
    ComPtr<ID3D11ComputeShader> cs;ctx->CSGetShader(cs.GetAddressOf(),nullptr,nullptr);
    const auto h=hash(s,cs.Get());
    Guard guard;
    trace_compute(s,ctx,h,x,y,z);
    if(h==AO_PRODUCER)return (rtss_mask&RTSS_AO)?false:replace_gtao(s,ctx,x,y,z);
    if(h==AO)return (rtss_mask&RTSS_AO)?false:adjust_ao(s,ctx,x,y,z);
    if(h!=MV)return false;
    s.full_ready=false;
    if(native_motion&&!(rtss_mask&RTSS_MV))s.full_ready=reconstruct_motion(s,ctx);
    s.producer_depth.Reset();s.producer_motion.Reset();++s.producers;
    ComPtr<ID3D11UnorderedAccessView> u;ctx->CSGetShaderResources(0,1,s.producer_depth.GetAddressOf());
    ctx->CSGetUnorderedAccessViews(0,1,u.GetAddressOf());
    if(u)u->GetResource(s.producer_motion.GetAddressOf());
    return false; // Never replace or interfere with native MV generation.
}
// Bounded, on-demand GPU pass metadata and original CPU-side DXBC identifiers. No GPU readback.
void trace_draw(State& s,ID3D11DeviceContext* ctx,uint32_t h,UINT count,bool indexed) {
    if(!s.trace||!h||s.trace_count>=160||count>6||count<3)return;
    ComPtr<ID3D11RenderTargetView> rtv;ComPtr<ID3D11DepthStencilView> dsv;
    ctx->OMGetRenderTargets(1,rtv.GetAddressOf(),dsv.GetAddressOf());
    if(!rtv||dsv)return;
    ComPtr<ID3D11Resource> target;rtv->GetResource(target.GetAddressOf());
    D3D11_TEXTURE2D_DESC td{};if(!texture(target.Get(),td))return;
    D3D11_VIEWPORT vp{};UINT n=1;ctx->RSGetViewports(&n,&vp);
    if(n!=1||vp.TopLeftX!=0||vp.TopLeftY!=0||vp.Width!=float(td.Width)||vp.Height!=float(td.Height))return;
    D3D11_RENDER_TARGET_VIEW_DESC rv{};rtv->GetDesc(&rv);
    ID3D11ShaderResourceView* srvs[4]{};ctx->PSGetShaderResources(0,4,srvs);
    char msg[1024];int used=sprintf_s(msg,"[DuniaTrace] frame=%llu seq=%u PS=%08X %s=%u RT=%p %ux%u fmt=%u",
        s.frames,++s.trace_count,h,indexed?"indices":"vertices",count,static_cast<void*>(target.Get()),td.Width,td.Height,unsigned(rv.Format));
    for(UINT i=0;i<4;++i) {
        if(!srvs[i])continue;
        ComPtr<ID3D11ShaderResourceView> view;view.Attach(srvs[i]);
        ComPtr<ID3D11Resource> resource;view->GetResource(resource.GetAddressOf());
        D3D11_TEXTURE2D_DESC d{};if(!texture(resource.Get(),d))continue;
        D3D11_SHADER_RESOURCE_VIEW_DESC vd{};view->GetDesc(&vd);
        if(used>0&&used<850) {
            int added=sprintf_s(msg+used,sizeof(msg)-used," t%u=%p %ux%u fmt=%u",i,static_cast<void*>(resource.Get()),d.Width,d.Height,unsigned(vd.Format));
            if(added>0)used+=added;
        }
    }
    if(used>0){log(msg);s.trace_lines.emplace_back(msg);s.trace_shaders.insert(shader_key(1,h));}
}
bool native_bloom(State& s,ID3D11DeviceContext* ctx,uint32_t h,UINT count,UINT instances,UINT first,INT base,UINT firstinst,bool indexed) {
    const unsigned mode=h==BLOOM?0:h==BLOOM_H?1:2;
    if((mode==0?bloom_intensity==100.f:(bloom_radius==100.f&&bloom_softness==0.f))||count!=4||indexed||instances!=1)return false;
    ID3D11RenderTargetView* raw[8]{};ComPtr<ID3D11DepthStencilView> dsv;
    ctx->OMGetRenderTargets(8,raw,dsv.GetAddressOf());
    ComPtr<ID3D11RenderTargetView> rt[8];for(int i=0;i<8;++i)rt[i].Attach(raw[i]);
    if(!rt[0]||dsv)return false;for(int i=1;i<8;++i)if(rt[i])return false;
    D3D11_RENDER_TARGET_VIEW_DESC rd{};rt[0]->GetDesc(&rd);
    if(rd.Format!=DXGI_FORMAT_R11G11B10_FLOAT||rd.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2D||rd.Texture2D.MipSlice)return false;
    ComPtr<ID3D11Resource> out;rt[0]->GetResource(out.GetAddressOf());D3D11_TEXTURE2D_DESC td{};
    if(!texture(out.Get(),td))return false;
    D3D11_VIEWPORT vp{};UINT vn=1;ctx->RSGetViewports(&vn,&vp);
    if(vn!=1||vp.TopLeftX!=0||vp.TopLeftY!=0||vp.Width!=float(td.Width)||vp.Height!=float(td.Height))return false;
    ID3D11ShaderResourceView* sr[5]{};ctx->PSGetShaderResources(0,5,sr);
    ComPtr<ID3D11ShaderResourceView> v[5];for(int i=0;i<5;++i)v[i].Attach(sr[i]);
    for(int i=0;i<(mode==0?4:1);++i){
        if(!typed(v[i].Get(),DXGI_FORMAT_R11G11B10_FLOAT))return false;
        ComPtr<ID3D11Resource> r;v[i]->GetResource(r.GetAddressOf());D3D11_TEXTURE2D_DESC sd{};
        if(r.Get()==out.Get()||!texture(r.Get(),sd))return false;
        if(mode!=0&&(td.Width!=sd.Width||td.Height!=sd.Height))return false;
        if(mode==0&&i==0&&(abs(int(td.Width)-int(sd.Width)*2)>1||abs(int(td.Height)-int(sd.Height)*2)>1))return false;
    }
    if(mode==0){
        ComPtr<ID3D11Buffer> cb;ctx->PSGetConstantBuffers(0,1,cb.GetAddressOf());if(!cb||!v[4])return false;
        D3D11_BUFFER_DESC b{};cb->GetDesc(&b);if(b.ByteWidth<208)return false;
    }
    ComPtr<ID3D11SamplerState> sampler;ctx->PSGetSamplers(0,1,sampler.GetAddressOf());if(!sampler)return false;
    ComPtr<ID3D11Device> dev;ctx->GetDevice(dev.GetAddressOf());
    const void* code=mode==0?static_cast<const void*>(g_BloomCombine):mode==1?static_cast<const void*>(g_BloomHorizontal):static_cast<const void*>(g_BloomVertical);
    size_t bytes=mode==0?sizeof(g_BloomCombine):mode==1?sizeof(g_BloomHorizontal):sizeof(g_BloomVertical);
    if(!s.bloom_ps[mode]&&FAILED(dev->CreatePixelShader(code,bytes,nullptr,s.bloom_ps[mode].GetAddressOf())))return false;
    if(!s.bloom_cb){D3D11_BUFFER_DESC b{};b.ByteWidth=16;b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;if(FAILED(dev->CreateBuffer(&b,nullptr,s.bloom_cb.GetAddressOf())))return false;}
    ID3D11ClassInstance* classes[256]{};UINT cn=256;ComPtr<ID3D11PixelShader> prior;
    ctx->PSGetShader(prior.GetAddressOf(),classes,&cn);
    for(UINT i=0;i<std::min(cn,256u);++i)if(classes[i])classes[i]->Release();if(cn||!prior)return false;
    ComPtr<ID3D11Buffer> old;ctx->PSGetConstantBuffers(13,1,old.GetAddressOf());
    const float values[4]={bloom_intensity/100.f,bloom_radius/100.f,bloom_softness/100.f,0};ctx->UpdateSubresource(s.bloom_cb.Get(),0,nullptr,values,0,0);
    ID3D11Buffer* b=s.bloom_cb.Get();ctx->PSSetConstantBuffers(13,1,&b);ctx->PSSetShader(s.bloom_ps[mode].Get(),nullptr,0);
    ctx->DrawInstanced(count,instances,first,firstinst);
    ctx->PSSetShader(prior.Get(),nullptr,0);b=old.Get();ctx->PSSetConstantBuffers(13,1,&b);
    if(++s.bloom_count==1)log("[DuniaBloom] First native bloom override succeeded");
    return true;
}
// Reduced-resolution TAA is still executed by upstream Luma; it replaces
// SHARP with a full-resolution resolve. Never compete for that draw. Instead
// process the already-resolved scene immediately before the verified UI
// composite (765C1510, captured after SHARP). No replay of the UI draw.
// Context-state swap isolates our fullscreen triangle and restores game state.
// Calculate lens dispersion once per source pixel, rather than per shutter tap.
// Private fp16 image retains interpolated color without an extra UNORM quantization.
// No context state swap or ClearState, and no changes to the game's temporal history.
ID3D11ShaderResourceView* prefilter_ca(State& s,ID3D11DeviceContext* ctx,ID3D11Device* dev,
    ID3D11ShaderResourceView* source,float (&params)[24],UINT w,UINT h){
    if(!ca_prefilter||params[18]<=0.f||params[3]!=1.f||params[2]<=0.f||!source)return source;
    ComPtr<ID3D11DeviceContext1> c1;
    if(FAILED(ctx->QueryInterface(IID_PPV_ARGS(c1.GetAddressOf()))))return source;
    ComPtr<ID3D11Predicate> pred;BOOL pred_value=FALSE;
    ctx->GetPredication(pred.GetAddressOf(),&pred_value);if(pred)return source;
    if(!s.lens_cs&&FAILED(dev->CreateComputeShader(g_LensPrefilter,sizeof(g_LensPrefilter),nullptr,s.lens_cs.GetAddressOf())))return source;
    if(!s.lens_scene.view||s.lens_scene.width!=w||s.lens_scene.height!=h){
        Snapshot tmp;ComPtr<ID3D11UnorderedAccessView> uav;
        D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=h;d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;
        d.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;d.Usage=D3D11_USAGE_DEFAULT;
        d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
        if(FAILED(dev->CreateTexture2D(&d,nullptr,tmp.texture.GetAddressOf()))||
           FAILED(dev->CreateShaderResourceView(tmp.texture.Get(),nullptr,tmp.view.GetAddressOf()))||
           FAILED(dev->CreateUnorderedAccessView(tmp.texture.Get(),nullptr,uav.GetAddressOf())))return source;
        tmp.width=w;tmp.height=h;s.lens_scene=std::move(tmp);s.lens_uav=std::move(uav);
    }
    ComPtr<ID3D11ComputeShader> prev_cs;ID3D11ClassInstance* classes[256]{};UINT cn=256;
    ctx->CSGetShader(prev_cs.GetAddressOf(),classes,&cn);
    for(UINT i=0;i<std::min(cn,256u);++i)if(classes[i])classes[i]->Release();
    if(cn)return source;
    ComPtr<ID3D11ShaderResourceView> prev_sr;ctx->CSGetShaderResources(0,1,prev_sr.GetAddressOf());
    ComPtr<ID3D11UnorderedAccessView> prev_uav;ctx->CSGetUnorderedAccessViews(0,1,prev_uav.GetAddressOf());
    ComPtr<ID3D11Buffer> prev_cb;UINT first=0,num=0;
    c1->CSGetConstantBuffers1(0,1,prev_cb.GetAddressOf(),&first,&num);
    ctx->UpdateSubresource(s.cb.Get(),0,nullptr,params,0,0);
    ID3D11Buffer* buffer=s.cb.Get();UINT keep=UINT(-1);
    ID3D11UnorderedAccessView* u=s.lens_uav.Get();
    ctx->CSSetShader(s.lens_cs.Get(),nullptr,0);ctx->CSSetConstantBuffers(0,1,&buffer);
    ctx->CSSetUnorderedAccessViews(0,1,&u,&keep);ctx->CSSetShaderResources(0,1,&source);
    ctx->Dispatch((w+7)/8,(h+7)/8,1);
    u=nullptr;ctx->CSSetUnorderedAccessViews(0,1,&u,&keep);
    ID3D11ShaderResourceView* sr=prev_sr.Get();ctx->CSSetShaderResources(0,1,&sr);
    u=prev_uav.Get();ctx->CSSetUnorderedAccessViews(0,1,&u,&keep);
    buffer=prev_cb.Get();if(buffer)c1->CSSetConstantBuffers1(0,1,&buffer,&first,&num);
    else ctx->CSSetConstantBuffers(0,1,&buffer);
    ctx->CSSetShader(prev_cs.Get(),nullptr,0);
    params[18]=0.f; // VMB samples pre-dispersed image, not per-tap CA.
    if(++s.lens_count==1)log("[DuniaLens] First optimized CA prefilter dispatched");
    return s.lens_scene.view.Get();
}
bool post_upscale(State& s,ID3D11DeviceContext* ctx,uint32_t next_hash){
    if(!upscale_route||!s.ready||s.done||!s.upscale_target||!next_hash||next_hash==SHARP||next_hash==TAA||next_hash==ADS||
       (!enabled&&!diagnostic&&!rockport&&ca_strength==0.f&&lensPower==0.f))return false;
    ComPtr<ID3D11RenderTargetView> rt;ComPtr<ID3D11DepthStencilView> dsv;
    ID3D11RenderTargetView* raw[8]{};ctx->OMGetRenderTargets(8,raw,dsv.GetAddressOf());
    ComPtr<ID3D11RenderTargetView> views[8];for(int i=0;i<8;++i)views[i].Attach(raw[i]);
    if(!views[0])return false;for(int i=1;i<8;++i)if(views[i])return false;
    rt=views[0];D3D11_RENDER_TARGET_VIEW_DESC rv{};rt->GetDesc(&rv);
    if(rv.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||rv.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2D||rv.Texture2D.MipSlice)return false;
    ComPtr<ID3D11Resource> target;rt->GetResource(target.GetAddressOf());D3D11_TEXTURE2D_DESC td{};
    if(target.Get()!=s.upscale_target.Get()||!texture(target.Get(),td)||(td.Format!=DXGI_FORMAT_R8G8B8A8_UNORM&&td.Format!=DXGI_FORMAT_R8G8B8A8_TYPELESS)||
       !s.width||!s.height||td.Width<=s.width||td.Height<=s.height||td.Width>8192||td.Height>8192||
       td.Width>4*s.width||td.Height>4*s.height||
       abs(float(td.Width)/td.Height-float(s.width)/s.height)>.015f)return false;
    // First subsequent native draw to the exact full-output target. Its own
    // viewport, depth and blend state are unrelated to our private fullscreen pass.
    D3D11_VIEWPORT vp{0,0,float(td.Width),float(td.Height),0,1};
    const bool use_full=native_motion&&s.full_ready&&s.full.width==s.width&&s.full.height==s.height;
    if(!s.depth.view||!s.motion.view||s.depth.width!=s.width||s.depth.height!=s.height)return false;
    ComPtr<ID3D11Device> dev;ctx->GetDevice(dev.GetAddressOf());ComPtr<ID3D11Device1> dev1;ComPtr<ID3D11DeviceContext1> ctx1;
    if(FAILED(dev.As(&dev1))||FAILED(ctx->QueryInterface(IID_PPV_ARGS(ctx1.GetAddressOf()))))return false;
    if(!post_manual_state&&!s.post_state){
        D3D_FEATURE_LEVEL level=dev->GetFeatureLevel(),chosen{};
        if(FAILED(dev1->CreateDeviceContextState(0,&level,1,D3D11_SDK_VERSION,__uuidof(ID3D11Device),&chosen,s.post_state.GetAddressOf())))return false;
    }
    if(!s.post_vs&&FAILED(dev->CreateVertexShader(g_Fullscreen,sizeof(g_Fullscreen),nullptr,s.post_vs.GetAddressOf())))return false;
    if(!s.ps&&FAILED(dev->CreatePixelShader(g_VectorMB,sizeof(g_VectorMB),nullptr,s.ps.GetAddressOf())))return false;
    if(!s.cb){D3D11_BUFFER_DESC b{};b.ByteWidth=96;b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;if(FAILED(dev->CreateBuffer(&b,nullptr,s.cb.GetAddressOf())))return false;}
    if(!s.post_scene.view||s.post_scene.width!=td.Width||s.post_scene.height!=td.Height){
        Snapshot tmp;D3D11_TEXTURE2D_DESC cd{};cd.Width=td.Width;cd.Height=td.Height;cd.MipLevels=cd.ArraySize=cd.SampleDesc.Count=1;
        cd.Format=DXGI_FORMAT_R8G8B8A8_UNORM;cd.Usage=D3D11_USAGE_DEFAULT;cd.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        if(FAILED(dev->CreateTexture2D(&cd,nullptr,tmp.texture.GetAddressOf()))||FAILED(dev->CreateShaderResourceView(tmp.texture.Get(),nullptr,tmp.view.GetAddressOf())))return false;
        tmp.width=td.Width;tmp.height=td.Height;s.post_scene=std::move(tmp);
    }
    float cb[24]={float(td.Width),float(td.Height),(shutter/100)*(dlss_shutter_scale/100),diagnostic?float(diagnostic+1):(enabled?1.f:0.f),
        scale_x,scale_y,max_travel,rockport?rockport_strength/100.f:0.f,
        saturation/100,contrast/100,temperature/100,darkness/100,
        legacy_guards?depth_reject/100:0.f,legacy_guards?velocity_reject/100:0.f,legacy_guards?color_reject/100:0.f,legacy_guards?edge_protect/100:0.f,use_full?1.f:0.f,edge_blur/100.f,ca_strength/100.f,legacy_guards?weapon_protect/100.f:0.f,float(mb_quality),legacy_guards?1.f:0.f,lensPower*.01f,lensRadius*.01f+2.f*lensQuality};
    if(post_manual_state){
        // Avoid wholesale context state resets, which may desynchronise other hooks.
        // Do not touch unrelated CS resources, samplers, vertex buffers or UAVs.
        auto skip=[&](){if(++s.post_guard_skips==1)log("[DuniaUpscale] Manual state guard rejected draw; no mutation");return false;};
        ComPtr<ID3D11GeometryShader> gs;ComPtr<ID3D11HullShader> hs;ComPtr<ID3D11DomainShader> ds;
        ctx->GSGetShader(gs.GetAddressOf(),nullptr,nullptr);
        ctx->HSGetShader(hs.GetAddressOf(),nullptr,nullptr);
        ctx->DSGetShader(ds.GetAddressOf(),nullptr,nullptr);
        if(gs||hs||ds)return skip();
        ComPtr<ID3D11Predicate> pred;BOOL pred_value=FALSE;
        ctx->GetPredication(pred.GetAddressOf(),&pred_value);if(pred)return skip();
        ID3D11Buffer* so_raw[D3D11_SO_BUFFER_SLOT_COUNT]{};
        ctx->SOGetTargets(D3D11_SO_BUFFER_SLOT_COUNT,so_raw);
        bool so_active=false;for(auto* p:so_raw)if(p){so_active=true;p->Release();}
        if(so_active)return skip();
        ComPtr<ID3D11VertexShader> old_vs;ComPtr<ID3D11PixelShader> old_ps;
        ID3D11ClassInstance* classes[256]{};UINT nv=256,np=256;
        ctx->VSGetShader(old_vs.GetAddressOf(),classes,&nv);
        for(UINT i=0;i<std::min(nv,256u);++i)if(classes[i])classes[i]->Release();
        for(auto& p:classes)p=nullptr;
        ctx->PSGetShader(old_ps.GetAddressOf(),classes,&np);
        for(UINT i=0;i<std::min(np,256u);++i)if(classes[i])classes[i]->Release();
        if(nv||np||!old_vs||!old_ps)return skip();
        ComPtr<ID3D11InputLayout> layout;ctx->IAGetInputLayout(layout.GetAddressOf());
        D3D11_PRIMITIVE_TOPOLOGY topology{};ctx->IAGetPrimitiveTopology(&topology);
        ComPtr<ID3D11RasterizerState> raster;ctx->RSGetState(raster.GetAddressOf());
        D3D11_VIEWPORT old_vp[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
        UINT nvp=D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
        ctx->RSGetViewports(&nvp,old_vp);if(!nvp)return skip();
        ComPtr<ID3D11BlendState> blend;FLOAT bf[4]{};UINT sm=0;
        ctx->OMGetBlendState(blend.GetAddressOf(),bf,&sm);
        ComPtr<ID3D11DepthStencilState> depth_state;UINT stencil=0;
        ctx->OMGetDepthStencilState(depth_state.GetAddressOf(),&stencil);
        ID3D11ShaderResourceView* old_sr[3]{};
        ctx->PSGetShaderResources(0,3,old_sr);
        ComPtr<ID3D11Buffer> old_cb;UINT cb_first=0,cb_num=0;
        ctx1->PSGetConstantBuffers1(0,1,old_cb.GetAddressOf(),&cb_first,&cb_num);
        // Keep any output UAV bindings and counters intact.
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(0,nullptr,nullptr,0,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->CopyResource(s.post_scene.texture.Get(),target.Get());
    ID3D11ShaderResourceView* lens_source=prefilter_ca(s,ctx,dev.Get(),s.post_scene.view.Get(),cb,td.Width,td.Height);
        ctx->UpdateSubresource(s.cb.Get(),0,nullptr,cb,0,0);
        ID3D11RenderTargetView* out=rt.Get();
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,&out,nullptr,0,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetBlendState(nullptr,nullptr,0xffffffffu);
        ctx->OMSetDepthStencilState(nullptr,0);
        ctx->RSSetState(nullptr);ctx->RSSetViewports(1,&vp);
        ctx->IASetInputLayout(nullptr);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(s.post_vs.Get(),nullptr,0);ctx->PSSetShader(s.ps.Get(),nullptr,0);
        ID3D11ShaderResourceView* inputs[]={lens_source,use_full?s.full.view.Get():s.motion.view.Get(),s.depth.view.Get()};
        ID3D11Buffer* buffer=s.cb.Get();
        ctx->PSSetShaderResources(0,3,inputs);ctx->PSSetConstantBuffers(0,1,&buffer);
        ctx->Draw(3,0);
        // Restore exactly the slots touched by this pass, including CB ranges.
        ctx->OMSetRenderTargetsAndUnorderedAccessViews(1,&out,dsv.Get(),0,D3D11_KEEP_UNORDERED_ACCESS_VIEWS,nullptr,nullptr);
        ctx->OMSetBlendState(blend.Get(),bf,sm);ctx->OMSetDepthStencilState(depth_state.Get(),stencil);
        ctx->RSSetState(raster.Get());ctx->RSSetViewports(nvp,old_vp);
        ctx->IASetInputLayout(layout.Get());ctx->IASetPrimitiveTopology(topology);
        ctx->VSSetShader(old_vs.Get(),nullptr,0);ctx->PSSetShader(old_ps.Get(),nullptr,0);
        buffer=old_cb.Get();
        if(buffer)ctx1->PSSetConstantBuffers1(0,1,&buffer,&cb_first,&cb_num);
        else ctx->PSSetConstantBuffers(0,1,&buffer);
        ctx->PSSetShaderResources(0,3,old_sr);for(auto* p:old_sr)if(p)p->Release();
    }else{
    ComPtr<ID3DDeviceContextState> previous;ctx1->SwapDeviceContextState(s.post_state.Get(),previous.GetAddressOf());
    ctx->ClearState();
    ctx->CopyResource(s.post_scene.texture.Get(),target.Get());
    ID3D11ShaderResourceView* lens_source=prefilter_ca(s,ctx,dev.Get(),s.post_scene.view.Get(),cb,td.Width,td.Height);
    ctx->UpdateSubresource(s.cb.Get(),0,nullptr,cb,0,0);
    ID3D11RenderTargetView* out=rt.Get();ctx->OMSetRenderTargets(1,&out,nullptr);
    ctx->RSSetViewports(1,&vp);ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(s.post_vs.Get(),nullptr,0);ctx->PSSetShader(s.ps.Get(),nullptr,0);
    ID3D11ShaderResourceView* inputs[]={lens_source,use_full?s.full.view.Get():s.motion.view.Get(),s.depth.view.Get()};
    ID3D11Buffer* buffer=s.cb.Get();ctx->PSSetShaderResources(0,3,inputs);ctx->PSSetConstantBuffers(0,1,&buffer);
    ctx->Draw(3,0);ctx->ClearState();ctx1->SwapDeviceContextState(previous.Get(),nullptr);
    }
    s.done=true;++s.draws;
    if(++s.post_count==1){char msg[240];sprintf_s(msg,"[DuniaUpscale] First early post-resolve blur %ux%u -> %ux%u (native motion=%d next PS=%08X manual state=%d)",s.width,s.height,td.Width,td.Height,use_full,next_hash,post_manual_state);log(msg);}
    return true;
}
bool process(ra::command_list* cl,UINT count,UINT instances,UINT first,INT base,UINT firstinst,bool indexed) {
    if(busy||rtss_mode>=2)return false;
    std::lock_guard lock(mutex);auto it=states.find(cl->get_device());if(it==states.end())return false;
    auto& s=it->second;if(s.done&&!s.trace)return false;
    const bool early_candidate=!(rtss_mask&RTSS_POST)&&upscale_route&&s.ready&&!s.done&&s.upscale_target;
    if(instances!=1&&!early_candidate)return false;
    auto bound=s.bound.find(cl);if(bound==s.bound.end())return false;
    const uint32_t candidate=bound->second.ps;
    const bool bloom_candidate=(candidate==BLOOM&&bloom_intensity!=100.f)||((candidate==BLOOM_H||candidate==BLOOM_V)&&(bloom_radius!=100.f||bloom_softness!=0.f));
    if(candidate!=TAA&&candidate!=ADS&&candidate!=SHARP&&!early_candidate&&!bloom_candidate&&(!s.trace||!candidate||count<3||count>6))return false;
    // Do not query native D3D state on ordinary UI or unrelated draw calls.
    auto* ctx=context(cl);if(!ctx)return false;
    ComPtr<ID3D11PixelShader> original;ctx->PSGetShader(original.GetAddressOf(),nullptr,nullptr);
    const auto h=hash(s,original.Get());
    Guard guard;
    trace_draw(s,ctx,h,count,indexed);
    if(!s.done&&(h==BLOOM||h==BLOOM_H||h==BLOOM_V))return (rtss_mask&RTSS_BLOOM)?false:native_bloom(s,ctx,h,count,instances,first,base,firstinst,indexed);
    // Never replace a subsequent game draw. Insert once, before the first
    // recognized native draw to the recorded upscale target, including geometry.
    if(early_candidate&&h!=SHARP&&h!=TAA&&h!=ADS)post_upscale(s,ctx,h);
    if(h==UI_COMPOSITE||instances!=1)return false;
    if(s.done||(h!=TAA&&h!=ADS&&h!=SHARP))return false;
    ComPtr<ID3D11ShaderResourceView> t0,t2;ctx->PSGetShaderResources(0,1,t0.GetAddressOf());
    ctx->PSGetShaderResources(2,1,t2.GetAddressOf());
    ComPtr<ID3D11Resource> source,target;if(t0)t0->GetResource(source.GetAddressOf());
    ID3D11RenderTargetView* raw[8]{};ComPtr<ID3D11DepthStencilView> dsv;
    ctx->OMGetRenderTargets(8,raw,dsv.GetAddressOf());
    ComPtr<ID3D11RenderTargetView> views[8];for(int i=0;i<8;++i)views[i].Attach(raw[i]);
    if(views[0])views[0]->GetResource(target.GetAddressOf());
    D3D11_TEXTURE2D_DESC td{},sd{};
    bool single=target&&texture(target.Get(),td);
    for(int i=1;i<8;++i)if(views[i])single=false;
    if(h==TAA||h==ADS) {
        // Never modify native temporal history. Snapshot inputs before original TAA.
        s.ready=false;s.taa_target.Reset();s.upscale_target.Reset();
        if(rtss_mask&RTSS_SNAPSHOT)return false;
        if(!single||!source||source.Get()!=s.producer_motion.Get()||!t2||!s.producer_depth)return false;
        ComPtr<ID3D11Resource> color;t2->GetResource(color.GetAddressOf());
        if(!texture(color.Get(),sd)||sd.Width!=td.Width||sd.Height!=td.Height)return false;
        if(!copy(ctx,t0.Get(),DXGI_FORMAT_R8G8_UNORM,s.motion)||
           !copy(ctx,s.producer_depth.Get(),DXGI_FORMAT_R32_FLOAT,s.depth))return false;
        if(s.depth.width!=td.Width||s.depth.height!=td.Height)return false;
        s.taa_target=target;s.width=td.Width;s.height=td.Height;s.ready=true;++s.captures;
        return false;
    }
    // Record the exact full-output target before Luma takes the upscale draw.
    // Do not replace it, even if the optional diagnostic is enabled.
    if(s.ready&&single&&source&&source.Get()==s.taa_target.Get()&&source.Get()!=target.Get()&&
       texture(source.Get(),sd)&&sd.Width==s.width&&sd.Height==s.height&&td.Width>s.width&&td.Height>s.height){
        s.upscale_target=target;return false;
    }
    // Only replace the known consumer of the exact same-frame TAA target.
    if(!s.ready||!single||!source||source.Get()!=s.taa_target.Get()||source.Get()==target.Get()||
       !texture(source.Get(),sd)||sd.Width!=td.Width||sd.Height!=td.Height||
       td.Width!=s.width||td.Height!=s.height||!typed(t0.Get(),DXGI_FORMAT_R8G8B8A8_UNORM)) {
        ++s.skips;return false;
    }
    D3D11_RENDER_TARGET_VIEW_DESC rv{};views[0]->GetDesc(&rv);
    if(rv.Format!=DXGI_FORMAT_R8G8B8A8_UNORM||rv.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2D||rv.Texture2D.MipSlice||
       dsv) {++s.skips;return false;}
    D3D11_VIEWPORT vp{};UINT vn=1;ctx->RSGetViewports(&vn,&vp);
    if(vn!=1||vp.TopLeftX!=0||vp.TopLeftY!=0||vp.Width!=float(td.Width)||vp.Height!=float(td.Height)) {++s.skips;return false;}
    if((rtss_mask&RTSS_SHARP)||(!enabled&&!diagnostic&&!no_sharpen&&!rockport&&ca_strength==0.f&&lensPower==0.f))return false;
    ComPtr<ID3D11Device> dev;ctx->GetDevice(dev.GetAddressOf());
    if(!s.ps&&FAILED(dev->CreatePixelShader(g_VectorMB,sizeof(g_VectorMB),nullptr,s.ps.GetAddressOf())))return false;
    if(!s.cb) {
        D3D11_BUFFER_DESC bd{};bd.ByteWidth=96;bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        if(FAILED(dev->CreateBuffer(&bd,nullptr,s.cb.GetAddressOf())))return false;
    }
    // Preserve original PS and dynamic linkage; skip if class instances exist.
    ID3D11ClassInstance* classes[256]{};UINT cn=256;ComPtr<ID3D11PixelShader> previous;
    ctx->PSGetShader(previous.GetAddressOf(),classes,&cn);
    for(UINT i=0;i<std::min(cn,256u);++i)if(classes[i])classes[i]->Release();
    if(cn)return false;
    ID3D11ShaderResourceView* saved[3]{};ctx->PSGetShaderResources(0,3,saved);
    ComPtr<ID3D11Buffer> prevcb;ctx->PSGetConstantBuffers(0,1,prevcb.GetAddressOf());
    const bool use_full=native_motion&&s.full_ready&&s.full.width==td.Width&&s.full.height==td.Height;
    float cb[24]={float(td.Width),float(td.Height),shutter/100,diagnostic?float(diagnostic+1):(enabled?1.f:0.f),
        scale_x,scale_y,max_travel,rockport?rockport_strength/100.f:0.f,
        saturation/100,contrast/100,temperature/100,darkness/100,
        legacy_guards?depth_reject/100:0.f,legacy_guards?velocity_reject/100:0.f,legacy_guards?color_reject/100:0.f,legacy_guards?edge_protect/100:0.f,use_full?1.f:0.f,edge_blur/100.f,ca_strength/100.f,legacy_guards?weapon_protect/100.f:0.f,float(mb_quality),legacy_guards?1.f:0.f,lensPower*.01f,lensRadius*.01f+2.f*lensQuality};
    ID3D11ShaderResourceView* lens_source=prefilter_ca(s,ctx,dev.Get(),t0.Get(),cb,td.Width,td.Height);
    ctx->UpdateSubresource(s.cb.Get(),0,nullptr,cb,0,0);
    ID3D11Buffer* buffer=s.cb.Get();
    ID3D11ShaderResourceView* resources[]={lens_source,use_full?s.full.view.Get():s.motion.view.Get(),s.depth.view.Get()};
    ctx->PSSetShaderResources(0,3,resources);ctx->PSSetConstantBuffers(0,1,&buffer);
    ctx->PSSetShader(s.ps.Get(),nullptr,0);
    if(indexed)ctx->DrawIndexedInstanced(count,instances,first,base,firstinst);
    else ctx->DrawInstanced(count,instances,first,firstinst);
    ctx->PSSetShader(previous.Get(),nullptr,0);
    buffer=prevcb.Get();ctx->PSSetConstantBuffers(0,1,&buffer);
    ctx->PSSetShaderResources(0,3,saved);for(auto* v:saved)if(v)v->Release();
    s.done=true;if(++s.draws==1)log("[FarCry VectorMB] First native post-TAA replacement succeeded.");
    return true; // Skip original native sharpen draw.
}
bool draw(ra::command_list* c,uint32_t n,uint32_t i,uint32_t f,uint32_t fi){return process(c,n,i,f,0,fi,false);}
bool draw_indexed(ra::command_list* c,uint32_t n,uint32_t i,uint32_t f,int32_t b,uint32_t fi){return process(c,n,i,f,b,fi,true);}
void begin_trace(State& s,bool all) {
    s.trace=true;s.trace_count=0;s.dump_all=all;s.trace_lines.clear();s.trace_shaders.clear();
    log("[DuniaTrace] BEGIN next frame: PS/CS metadata and DXBC capture, max 160 records");
}
void dump_shaders(State& s) {
    namespace fs=std::filesystem;
    try {
        const auto folder=fs::path(ini).parent_path()/L"DuniaShaderDumps"/
            (L"capture_"+std::to_wstring(GetCurrentProcessId())+L"_"+std::to_wstring(GetTickCount64())+L"_frame_"+std::to_wstring(s.frames));
        fs::create_directories(folder);
        std::ofstream manifest(folder/"manifest.txt"),trace(folder/"passes.txt");
        if(!manifest||!trace){log("[DuniaDump] Cannot create manifest or pass trace");return;}
        manifest<<"FarCry Enhanced v0.3.4\nFrame "<<s.frames<<"\nMode "<<(s.dump_all?"all cached":"observed + priority")<<"\nCached "<<shader_cache.size()<<" shaders, "<<cached_bytes<<" bytes; skipped cache insertions "<<cache_misses<<"\n";
        for(const auto& l:s.trace_lines)trace<<l<<"\n";
        auto wanted=s.trace_shaders;
        wanted.insert(shader_key(2,MV));wanted.insert(shader_key(1,TAA));wanted.insert(shader_key(1,ADS));wanted.insert(shader_key(1,SHARP));
        for(const auto& pair:shader_cache){
            unsigned stage=unsigned(pair.first>>32);uint32_t h=uint32_t(pair.first);
            if(s.dump_all||priority_shader(stage,h))wanted.insert(pair.first);
        }
        size_t written=0,missing=0;
        for(uint64_t k:wanted) {
            char name[64];sprintf_s(name,"%s_%08X.dxbc",stage_name(unsigned(k>>32)),uint32_t(k));
            auto it=shader_cache.find(k);
            if(it==shader_cache.end()){manifest<<"MISSING "<<name<<"\n";++missing;continue;}
            std::ofstream out(folder/name,std::ios::binary);
            auto& bytes=it->second.code;out.write(reinterpret_cast<const char*>(bytes.data()),bytes.size());out.close();
            if(out){manifest<<name<<" "<<bytes.size()<<" bytes\n";++written;}else{manifest<<"WRITE_FAILED "<<name<<"\n";++missing;}
        }
        last_dump_count=written;last_dump_missing=missing;
        char msg[256];sprintf_s(msg,"[DuniaDump] Wrote %zu DXBC files, %zu missing/failed; see bin/DuniaShaderDumps (frame=%llu)",written,missing,s.frames);log(msg);
    }catch(...){log("[DuniaDump] Export failed; check available disk space and folder permissions");}
}
void present(ra::command_queue* q,ra::swapchain*,const ra::rect*,const ra::rect*,uint32_t,const ra::rect*) {
    if(q->get_device()->get_api()!=ra::device_api::d3d11)return;
    std::lock_guard lock(mutex);auto it=states.find(q->get_device());if(it==states.end())return;
    auto& s=it->second;gui_full_count=s.full_count;gui_bloom_count=s.bloom_count;gui_ao_count=s.ao_count;gui_gtao_count=s.gtao_count;gui_gtao_skip=s.gtao_skip;gui_post_count=s.post_count;gui_full_ready=s.full_ready;s.full_ready=false;s.gtao_active=false;s.last_drawn=s.done;s.ready=false;s.done=false;s.taa_target.Reset();s.upscale_target.Reset();s.producer_depth.Reset();s.producer_motion.Reset();
    if(s.trace) {
        char m[128];sprintf_s(m,"[DuniaTrace] END frame=%llu records=%u (limit=160)",s.frames,s.trace_count);log(m);
        s.last_trace_count=s.trace_count;s.trace=false;dump_shaders(s);
    }
    if(trace_requested){trace_requested=false;s.trace_pending=true;}
    if(s.trace_pending){s.trace_pending=false;begin_trace(s,full_requested);full_requested=false;}
    if(dirty&&GetTickCount64()-edited_at>=500)save();
    DWORD foreground=0;GetWindowThreadProcessId(GetForegroundWindow(),&foreground);
    if(foreground==GetCurrentProcessId()) {
        bool change=false;
        if(key(0,VK_F7)){enabled=!enabled;change=true;}
        if(key(1,VK_F8)){diagnostic=diagnostic?0:1;}
        const bool shift=(GetAsyncKeyState(VK_SHIFT)&0x8000)!=0;
        if(key(2,VK_F9)){if(shift)rockport_strength=std::max(0.f,rockport_strength-5);else shutter=std::max(0.f,shutter-5);change=true;}
        if(key(3,VK_F10)){if(shift)rockport_strength=std::min(100.f,rockport_strength+5);else shutter=std::min(100.f,shutter+5);change=true;}
        if(key(4,VK_F5)){rockport=!rockport;change=true;}
        if(key(5,VK_F6)&&!s.trace)begin_trace(s,shift);
        if(change){save();char m[192];sprintf_s(m,"[FarCry VectorMB] enabled=%d debug=%d shutter=%.0f%% Rockport=%d strength=%.0f%%",enabled,diagnostic,shutter,rockport,rockport_strength);log(m);}
    }
    gui_stats={true,s.last_drawn,s.trace,s.trace_pending,s.width,s.height,s.motion.width,s.motion.height,s.depth.width,s.depth.height,s.last_trace_count,s.producers,s.captures,s.draws,s.skips};
    if(++s.frames%300==0){char m[256];sprintf_s(m,"[FarCry VectorMB] frame=%llu producer=%llu snapshots=%llu drawn=%llu skipped=%llu shutter=%.0f%% reduced_route=%llu diagnostic=%d",
        s.frames,s.producers,s.captures,s.draws,s.skips,shutter,s.post_count,upscale_route);log(m);}
}
// UI callback never touches a runtime, native D3D device, GPU object, or live State.
// Snapshot under lock, release before ImGui, publish scalar edits after UI returns.
void overlay(ra::effect_runtime*) {
    if(!imgui_function_table_instance())return;
    static bool first=true;
    if(first){first=false;log("[FarCry GUI] Settings callback entered");}
    bool en,ns,rp,pending,nm,full_live,up,guards; int mode,quality;
    float lp,lr,lq;float bi,br,ai,gr,eb,bs,ca,gsf;int am,gq;uint64_t full_frames,bloom_passes,ao_passes,post_passes,gtao_passes,gtao_skips;
    size_t cache_count,cache_size,dump_count,dump_missing;
    float sh,ds,mt,rs,sa,co,te,da,dr,vr,cr,ep,sx,sy,wp;
    GuiStats stats;
    {
        std::lock_guard lock(mutex);
        en=enabled;ns=no_sharpen;rp=rockport;guards=legacy_guards;mode=diagnostic;quality=mb_quality;
        nm=native_motion;bi=bloom_intensity;br=bloom_radius;bs=bloom_softness;ca=ca_strength;lp=lensPower;lr=lensRadius;lq=lensQuality;ai=ao_intensity;gr=gtao_radius;gsf=gtao_softness;eb=edge_blur;am=ao_mode;gq=gtao_quality;gtao_passes=gui_gtao_count;gtao_skips=gui_gtao_skip;ao_passes=gui_ao_count;up=upscale_route;post_passes=gui_post_count;full_live=gui_full_ready;full_frames=gui_full_count;bloom_passes=gui_bloom_count;
        sh=shutter;ds=dlss_shutter_scale;mt=max_travel;rs=rockport_strength;sa=saturation;co=contrast;te=temperature;da=darkness;
        dr=depth_reject;vr=velocity_reject;cr=color_reject;ep=edge_protect;sx=scale_x;sy=scale_y;wp=weapon_protect;
        stats=gui_stats;pending=trace_requested;
        cache_count=shader_cache.size();cache_size=cached_bytes;dump_count=last_dump_count;dump_missing=last_dump_missing;
    }
    ImGui::TextUnformatted("FarCry Enhanced | Adaptive VMB2 experimental");
    ImGui::TextUnformatted("Native TAA / SDR | experimental reduced-scale pre-HUD route");
    bool changed=false,diag_changed=false,request=false,request_all=false,save_now=false;
    if(ImGui::CollapsingHeader("Vector Motion Blur",ImGuiTreeNodeFlags_DefaultOpen)) {
        changed|=ImGui::Checkbox("Enable Vector Motion Blur",&en);
        changed|=ImGui::Checkbox("Legacy weapon and rejection guards",&guards);
        ImGui::TextUnformatted("Off: adaptive VMB2 stays active; legacy guard sliders bypassed.");
        changed|=ImGui::SliderFloat("Shutter Speed",&sh,0,100,"%.0f%%");
        changed|=ImGui::SliderFloat("Motion edge blending (experimental)",&eb,0,100,"%.0f%%");
        ImGui::TextUnformatted("0% original blur; blends moving neighbours at sharp depth boundaries.");
        changed|=ImGui::SliderFloat("Maximum travel at 1080p",&mt,1,96,"%.0f px");
        changed|=ImGui::Checkbox("Bypass sharpening when effects are off",&ns);
        changed|=ImGui::SliderInt("Motion Blur Quality",&quality,0,1,quality?"Quality (16 samples)":"Performance (8 samples)");
        changed|=ImGui::SliderFloat("Weapon protection (Kyrat)",&wp,0,100,"%.0f%%");
        ImGui::TextUnformatted("Near-geometry boundary guard; 0% disables weapon protection.");
        changed|=ImGui::Checkbox("Experimental full-resolution native motion",&nm);
        changed|=ImGui::Checkbox("Early DLSS motion blur (experimental)",&up);
        changed|=ImGui::SliderFloat("DLSS shutter multiplier",&ds,0,100,"%.0f%%");
        ImGui::TextUnformatted("Reduced-resolution route only; DLAA unchanged.");
        ImGui::TextUnformatted("Before first recognized draw to resolved target. Off = Luma only.");
        char upscale[128];sprintf_s(upscale,"Reduced-scale post-resolve draws: %llu",static_cast<unsigned long long>(post_passes));ImGui::TextUnformatted(upscale);
        ImGui::TextUnformatted(nm?(full_live?"Full-resolution motion + linear depth active":"Waiting for inputs / legacy motion fallback"):"Legacy half-resolution motion");
    }
    if(ImGui::CollapsingHeader("Rockport | Hope County",ImGuiTreeNodeFlags_DefaultOpen)) {
        changed|=ImGui::Checkbox("Enable Rockport atmosphere",&rp);
        changed|=ImGui::SliderFloat("Rockport intensity",&rs,0,100,"%.0f%%");
        changed|=ImGui::SliderFloat("Saturation",&sa,0,150,"%.0f%%");
        changed|=ImGui::SliderFloat("Contrast",&co,0,100,"%.0f%%");
        changed|=ImGui::SliderFloat("Color temperature",&te,-100,100,"%.0f");
        changed|=ImGui::SliderFloat("Darkness",&da,0,60,"%.0f%%");
        if(ImGui::Button("Reset Rockport controls")){rs=65;sa=73;co=30;te=-100;da=0;changed=true;}
    }
    if(ImGui::CollapsingHeader("Diagnostics / rejection")) {
        // Simple radio buttons instead of combo or varargs widgets.
        ImGui::TextUnformatted("Visualization");
        diag_changed|=ImGui::RadioButton("Off",&mode,0);
        diag_changed|=ImGui::RadioButton("Motion vectors",&mode,1);
        diag_changed|=ImGui::RadioButton("Raw depth",&mode,2);
        diag_changed|=ImGui::RadioButton("Accepted shutter coverage",&mode,3);
        diag_changed|=ImGui::RadioButton("Passthrough + green marker",&mode,4);
        changed|=ImGui::SliderFloat("Depth rejection",&dr,0,200,"%.0f%%");
        changed|=ImGui::SliderFloat("Velocity rejection",&vr,0,200,"%.0f%%");
        changed|=ImGui::SliderFloat("Color rejection",&cr,0,200,"%.0f%%");
        changed|=ImGui::SliderFloat("Edge protection",&ep,0,100,"%.0f%%");
        changed|=ImGui::SliderFloat("Velocity X scale",&sx,-4,4,"%.2f");
        changed|=ImGui::SliderFloat("Velocity Y scale",&sy,-4,4,"%.2f");
        if(ImGui::Button("Reset blur diagnostics")){mode=0;dr=vr=cr=ep=wp=100;sx=sy=1;mt=24;changed=diag_changed=true;}
        if(stats.valid) {
            char buf[256];
            sprintf_s(buf,"Last frame replacement: %s",stats.last_drawn?"executed":"not executed");ImGui::TextUnformatted(buf);
            sprintf_s(buf,"Scene %u x %u | vectors %u x %u | depth %u x %u",stats.width,stats.height,stats.mw,stats.mh,stats.dw,stats.dh);ImGui::TextUnformatted(buf);
            sprintf_s(buf,"Producers: %llu | snapshots: %llu",stats.producers,stats.captures);ImGui::TextUnformatted(buf);
            sprintf_s(buf,"Replacements: %llu | skipped: %llu",stats.draws,stats.skips);ImGui::TextUnformatted(buf);
            if(ImGui::Button("Capture next frame + shader DXBC"))request=true;
            sprintf_s(buf,"Trace: %s | last capture: %u records",pending||stats.trace_pending?"queued":stats.trace?"capturing":"idle",stats.last_trace);ImGui::TextUnformatted(buf);
        }else ImGui::TextUnformatted("Waiting for native Dunia rendering.");
    }
    if(ImGui::CollapsingHeader("Native Ambient Occlusion | GTAO experiment",ImGuiTreeNodeFlags_DefaultOpen)){
        changed|=ImGui::RadioButton("Native SSBC",&am,0);
        changed|=ImGui::RadioButton("Experimental GTAO",&am,1);
        if(am==1){
            changed|=ImGui::SliderFloat("GTAO radius",&gr,25,250,"%.0f%%");
            changed|=ImGui::SliderFloat("GTAO softness",&gsf,0,100,"%.0f%%");
            ImGui::TextUnformatted("Depth-aware wide contact shadows; 0% disables added softening.");
            changed|=ImGui::RadioButton("Medium (2 slices)",&gq,0);ImGui::SameLine();
            changed|=ImGui::RadioButton("High (3 slices)",&gq,1);ImGui::SameLine();
            changed|=ImGui::RadioButton("Ultra (4 slices)",&gq,2);
            char gs[160];sprintf_s(gs,"GTAO dispatches: %llu | guard skips: %llu",static_cast<unsigned long long>(gtao_passes),static_cast<unsigned long long>(gtao_skips));ImGui::TextUnformatted(gs);
            ImGui::TextUnformatted("Native temporal/spatial filters retained. Experimental horizon integration.");
        }
        changed|=ImGui::SliderFloat("AO intensity",&ai,0,300,"%.0f%%");
        if(ImGui::Button("Reset native AO")){ai=100;changed=true;}
        char status[160];sprintf_s(status,"Native AO overrides: %llu",static_cast<unsigned long long>(ao_passes));ImGui::TextUnformatted(status);
        ImGui::TextUnformatted("100% untouched | 0% neutral visibility | above 100% stronger");
        ImGui::TextUnformatted("Requires in-game SSBC. 100% intensity = untouched resolve.");
    }
    if(ImGui::CollapsingHeader("Native HDR Bloom",ImGuiTreeNodeFlags_DefaultOpen)){
        changed|=ImGui::SliderFloat("Bloom intensity",&bi,0,300,"%.0f%%");
        changed|=ImGui::SliderFloat("Bloom radius",&br,25,250,"%.0f%%");
        changed|=ImGui::SliderFloat("Bloom softness",&bs,0,100,"%.0f%%");
        changed|=ImGui::SliderFloat("Peripheral defocus",&lp,0,100,"%.0f");changed|=ImGui::SliderFloat("Defocus radius (%)",&lr,0,150,"%.0f");int lqi=int(lq);changed|=ImGui::Combo("Defocus quality",&lqi,"Performance (8)\0Quality (16)\0");lq=float(lqi);changed|=ImGui::SliderFloat("Chromatic aberration",&ca,0,100,"%.0f%%");
        if(ImGui::Button("Reset native bloom")){bi=br=100;bs=0;changed=true;}
        char status[160];sprintf_s(status,"Full motion dispatches: %llu | bloom overrides: %llu",static_cast<unsigned long long>(full_frames),static_cast<unsigned long long>(bloom_passes));ImGui::TextUnformatted(status);
        ImGui::TextUnformatted("100% uses the untouched native shader.");
    }
    if(ImGui::CollapsingHeader("Dunia Shader Laboratory",ImGuiTreeNodeFlags_DefaultOpen)){
        char buf[256];sprintf_s(buf,"Cached shaders: %zu | %.1f MiB",cache_count,double(cache_size)/1048576.0);ImGui::TextUnformatted(buf);
        sprintf_s(buf,"Last dump: %zu files | %zu missing/failed",dump_count,dump_missing);ImGui::TextUnformatted(buf);
        if(ImGui::Button("Capture targeted shaders (F6)"))request=true;
        if(ImGui::Button("Dump all cached shaders (Shift+F6)"))request=request_all=true;
        ImGui::TextUnformatted("Output: bin/DuniaShaderDumps");
        ImGui::TextUnformatted("Run Disassemble-Dunia.cmd after closing the game.");
    }
    if(ImGui::Button("Save settings now"))save_now=true;
    ImGui::TextUnformatted("F5 Rockport | F6 trace | F7 blur | F8 vectors");
    ImGui::TextUnformatted("F9/F10 shutter | Shift+F9/F10 Rockport");
    {
        std::lock_guard lock(mutex);
        if(changed){
            enabled=en;no_sharpen=ns;rockport=rp;legacy_guards=guards;shutter=sh;mb_quality=quality;dlss_shutter_scale=ds;max_travel=mt;
            native_motion=nm;bloom_intensity=bi;bloom_radius=br;bloom_softness=bs;ca_strength=ca;lensPower=lp;lensRadius=lr;lensQuality=lq;ao_intensity=ai;upscale_route=up;
            ao_mode=am;gtao_quality=gq;gtao_radius=gr;gtao_softness=gsf;edge_blur=eb;
            rockport_strength=rs;saturation=sa;contrast=co;temperature=te;darkness=da;
            depth_reject=dr;velocity_reject=vr;color_reject=cr;edge_protect=ep;scale_x=sx;scale_y=sy;weapon_protect=wp;
            markEdited();
        }
        if(diag_changed)diagnostic=mode;
        if(request){trace_requested=true;full_requested=request_all;}
        // Disk writes are deferred to present, outside the ImGui callback.
        if(save_now){dirty=true;edited_at=0;}
    }
    static bool complete=false;
    if(!complete){complete=true;log("[FarCry GUI] First settings callback completed");}
}
}
extern "C" __declspec(dllexport) const char* NAME="FarCry Enhanced";
extern "C" __declspec(dllexport) const char* DESCRIPTION="Independent native Dunia vector blur and sharpening bypass";
BOOL APIENTRY DllMain(HMODULE module,DWORD reason,LPVOID) {
    if(reason==DLL_PROCESS_ATTACH) {
        if(!reshade::register_addon(module))return FALSE;
        GetModuleFileNameW(module,ini,MAX_PATH);
        if(auto* end=wcsrchr(ini,L'\\'))wcscpy_s(end+1,MAX_PATH-(end+1-ini),L"FarCry-VectorMB.ini");
        rtss_mode=std::min(4u,GetPrivateProfileIntW(L"VectorMB",L"RTSSDiagnosticMode",0,ini));
        rtss_mask=GetPrivateProfileIntW(L"VectorMB",L"RTSSPassBypass",0,ini)&63u;
        post_manual_state=GetPrivateProfileIntW(L"VectorMB",L"PostDLSSManualState",1,ini)!=0;
        ca_prefilter=GetPrivateProfileIntW(L"VectorMB",L"OptimizedCA",1,ini)!=0;
        gui_enabled=rtss_mode==0&&GetPrivateProfileIntW(L"VectorMB",L"EnableGUI",1,ini)!=0;
        dedicated_gui=GetPrivateProfileIntW(L"VectorMB",L"DedicatedGUI",1,ini)!=0;
        upscale_route=GetPrivateProfileIntW(L"VectorMB",L"EarlyDLSSBlur",1,ini)!=0;
        enabled=GetPrivateProfileIntW(L"VectorMB",L"Enabled",1,ini)!=0;
        no_sharpen=GetPrivateProfileIntW(L"VectorMB",L"DisableSharpening",1,ini)!=0;
        dlss_shutter_scale=readFloat(L"DLSSShutterScale",65,0,100);
        legacy_guards=GetPrivateProfileIntW(L"VectorMB",L"LegacyGuards",1,ini)!=0;
        mb_quality=readFloat(L"MotionBlurQuality",0,0,1)>=.5f?1:0;
        shutter=readFloat(L"ShutterSpeed",50,0,100);scale_x=readFloat(L"VelocityScaleX",1,-4,4);
        scale_y=readFloat(L"VelocityScaleY",1,-4,4);max_travel=readFloat(L"MaxTravel1080p",24,1,96);
        rockport=GetPrivateProfileIntW(L"VectorMB",L"RockportEnabled",0,ini)!=0;
        rockport_strength=readFloat(L"RockportStrength",65,0,100);
        saturation=readFloat(L"Saturation",73,0,150);contrast=readFloat(L"Contrast",30,0,100);
        temperature=readFloat(L"Temperature",-100,-100,100);darkness=readFloat(L"Darkness",0,0,60);
        native_motion=GetPrivateProfileIntW(L"VectorMB",L"NativeMotion",0,ini)!=0;
        bloom_intensity=readFloat(L"BloomIntensity",100,0,300);bloom_radius=readFloat(L"BloomRadius",100,25,250);bloom_softness=readFloat(L"BloomSoftness",0,0,100);lensPower=readFloat(L"LensPower",0,0,100);lensRadius=readFloat(L"LensRadius",100,0,150);lensQuality=readFloat(L"LensQuality",1,0,1);ca_strength=readFloat(L"ChromaticAberration",0,0,100);

        ao_intensity=readFloat(L"AOIntensity",100,0,300);
        ao_mode=GetPrivateProfileIntW(L"VectorMB",L"AOMode",0,ini)==1?1:0;
        gtao_quality=int(std::min(2u,GetPrivateProfileIntW(L"VectorMB",L"GTAOQuality",1,ini)));
        gtao_radius=readFloat(L"GTAORadius",100,25,250);gtao_softness=readFloat(L"GTAOSoftness",60,0,100);edge_blur=readFloat(L"MotionEdgeBlend",50,0,100);
        depth_reject=readFloat(L"DepthRejection",100,0,200);velocity_reject=readFloat(L"VelocityRejection",100,0,200);
        color_reject=readFloat(L"ColorRejection",100,0,200);edge_protect=readFloat(L"EdgeProtection",100,0,100);weapon_protect=readFloat(L"WeaponProtection",100,0,100);
        char rtss_msg[100];sprintf_s(rtss_msg,"[FarCry RTSS diagnostic] Mode=%u PassBypass=%u",rtss_mode,rtss_mask);log(rtss_msg);
        if(rtss_mode>=4)return TRUE;
        reshade::register_event<reshade::addon_event::init_pipeline>(init_pipeline);
        reshade::register_event<reshade::addon_event::destroy_pipeline>(destroy_pipeline);
        reshade::register_event<reshade::addon_event::destroy_device>(destroy_device);
        reshade::register_event<reshade::addon_event::destroy_command_list>(destroy_command_list);
        reshade::register_event<reshade::addon_event::bind_pipeline>(bind_pipeline);
        if(rtss_mode<3){
            reshade::register_event<reshade::addon_event::dispatch>(dispatch);
            reshade::register_event<reshade::addon_event::draw>(draw);
            reshade::register_event<reshade::addon_event::draw_indexed>(draw_indexed);
        }
        reshade::register_event<reshade::addon_event::present>(present);
        if(gui_enabled){reshade::register_overlay(dedicated_gui?enhanced_overlay:nullptr,overlay);gui_registered=true;}
        log(gui_registered?"[FarCry GUI] Settings overlay registered":"[FarCry GUI] Disabled by INI; hotkeys remain available");
    } else if(reason==DLL_PROCESS_DETACH){if(gui_registered)reshade::unregister_overlay(dedicated_gui?enhanced_overlay:nullptr,overlay);reshade::unregister_addon(module);}
    return TRUE;
}
