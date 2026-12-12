// Standalone native Dunia capture, ReShade API 20, D3D11 only.
// Shader hashes and binding discovery credited to HenDGS/fc5-dlss and Luma Framework.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <unordered_map>
#include <mutex>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include "VectorMBBytecode.h"
using Microsoft::WRL::ComPtr;
namespace ra=reshade::api;
namespace {
constexpr uint32_t MV=0x47C5C6CD,TAA=0x902DA714,ADS=0x76DF16DF,SHARP=0xF73CAD14;
struct Snapshot {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11ShaderResourceView> view;
    UINT width=0,height=0;
};
struct State {
    std::unordered_map<uint64_t,uint32_t> hashes;
    ComPtr<ID3D11ShaderResourceView> producer_depth;
    ComPtr<ID3D11Resource> producer_motion, taa_target;
    Snapshot motion, depth;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> cb;
    UINT width=0,height=0;
    bool ready=false,done=false;
    bool trace=false, trace_pending=false, last_drawn=false; UINT trace_count=0,last_trace_count=0;
    uint64_t frames=0, producers=0, captures=0, draws=0, skips=0;
};
std::recursive_mutex mutex;
std::unordered_map<ra::device*,State> states;
thread_local bool busy=false;
struct Guard { Guard(){busy=true;} ~Guard(){busy=false;} };
bool enabled=true,no_sharpen=true;
int diagnostic=0; // session only: 0 off, 1 motion, 2 depth, 3 rejection, 4 passthrough marker
bool dirty=false; ULONGLONG edited_at=0;
float shutter=50,scale_x=1,scale_y=1,max_travel=24;
bool rockport=false;
float rockport_strength=65;
float saturation=73,contrast=30,temperature=-100,darkness=0;
float depth_reject=100,velocity_reject=100,color_reject=100,edge_protect=100;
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
    WritePrivateProfileStringW(L"VectorMB",L"DisableSharpening",no_sharpen?L"1":L"0",ini);
    WritePrivateProfileStringW(L"VectorMB",L"RockportEnabled",rockport?L"1":L"0",ini);
    saveFloat(L"ShutterSpeed",shutter);saveFloat(L"VelocityScaleX",scale_x);
    saveFloat(L"VelocityScaleY",scale_y);saveFloat(L"MaxTravel1080p",max_travel);
    saveFloat(L"RockportStrength",rockport_strength);saveFloat(L"Saturation",saturation);
    saveFloat(L"Contrast",contrast);saveFloat(L"Temperature",temperature);saveFloat(L"Darkness",darkness);
    saveFloat(L"DepthRejection",depth_reject);saveFloat(L"VelocityRejection",velocity_reject);
    saveFloat(L"ColorRejection",color_reject);saveFloat(L"EdgeProtection",edge_protect);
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
        if(so[i].type!=ra::pipeline_subobject_type::pixel_shader&&so[i].type!=ra::pipeline_subobject_type::compute_shader) continue;
        if(!so[i].count||!so[i].data) continue;
        auto& sh=*static_cast<const ra::shader_desc*>(so[i].data);
        if(!sh.code||!sh.code_size) continue;
        auto h=crc(sh.code,sh.code_size);
        if(so[i].type==ra::pipeline_subobject_type::pixel_shader||h==MV) {
            std::lock_guard lock(mutex);states[d].hashes[p.handle]=h;
        }
    }
}
void destroy_pipeline(ra::device* d,ra::pipeline p) {
    std::lock_guard lock(mutex);auto it=states.find(d);if(it!=states.end())it->second.hashes.erase(p.handle);
}
void destroy_device(ra::device* d) { std::lock_guard lock(mutex);states.erase(d); }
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
bool dispatch(ra::command_list* cl,uint32_t,uint32_t,uint32_t) {
    if(busy)return false;auto* ctx=context(cl);if(!ctx)return false;
    std::lock_guard lock(mutex);auto it=states.find(cl->get_device());if(it==states.end())return false;
    auto& s=it->second;
    ComPtr<ID3D11ComputeShader> cs;ctx->CSGetShader(cs.GetAddressOf(),nullptr,nullptr);
    if(hash(s,cs.Get())!=MV)return false;
    s.producer_depth.Reset();s.producer_motion.Reset();++s.producers;
    ComPtr<ID3D11UnorderedAccessView> u;ctx->CSGetShaderResources(0,1,s.producer_depth.GetAddressOf());
    ctx->CSGetUnorderedAccessViews(0,1,u.GetAddressOf());
    if(u)u->GetResource(s.producer_motion.GetAddressOf());
    return false; // Never replace or interfere with native MV generation.
}
// Bounded, on-demand GPU pass metadata only. No staging/readback or shader dumping.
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
    if(used>0)log(msg);
}
bool process(ra::command_list* cl,UINT count,UINT instances,UINT first,INT base,UINT firstinst,bool indexed) {
    if(busy||instances!=1)return false;auto* ctx=context(cl);if(!ctx)return false;
    std::lock_guard lock(mutex);auto it=states.find(cl->get_device());if(it==states.end())return false;
    auto& s=it->second;if(s.done&&!s.trace)return false;
    ComPtr<ID3D11PixelShader> original;ctx->PSGetShader(original.GetAddressOf(),nullptr,nullptr);
    const auto h=hash(s,original.Get());
    Guard guard;
    trace_draw(s,ctx,h,count,indexed);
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
        s.ready=false;s.taa_target.Reset();
        if(!single||!source||source.Get()!=s.producer_motion.Get()||!t2||!s.producer_depth)return false;
        ComPtr<ID3D11Resource> color;t2->GetResource(color.GetAddressOf());
        if(!texture(color.Get(),sd)||sd.Width!=td.Width||sd.Height!=td.Height)return false;
        if(!copy(ctx,t0.Get(),DXGI_FORMAT_R8G8_UNORM,s.motion)||
           !copy(ctx,s.producer_depth.Get(),DXGI_FORMAT_R32_FLOAT,s.depth))return false;
        if(s.depth.width!=td.Width||s.depth.height!=td.Height)return false;
        s.taa_target=target;s.width=td.Width;s.height=td.Height;s.ready=true;++s.captures;
        return false;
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
    if(!enabled&&!diagnostic&&!no_sharpen&&!rockport)return false;
    ComPtr<ID3D11Device> dev;ctx->GetDevice(dev.GetAddressOf());
    if(!s.ps&&FAILED(dev->CreatePixelShader(g_VectorMB,sizeof(g_VectorMB),nullptr,s.ps.GetAddressOf())))return false;
    if(!s.cb) {
        D3D11_BUFFER_DESC bd{};bd.ByteWidth=64;bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        if(FAILED(dev->CreateBuffer(&bd,nullptr,s.cb.GetAddressOf())))return false;
    }
    // Preserve original PS and dynamic linkage; skip if class instances exist.
    ID3D11ClassInstance* classes[256]{};UINT cn=256;ComPtr<ID3D11PixelShader> previous;
    ctx->PSGetShader(previous.GetAddressOf(),classes,&cn);
    for(UINT i=0;i<std::min(cn,256u);++i)if(classes[i])classes[i]->Release();
    if(cn)return false;
    ID3D11ShaderResourceView* saved[3]{};ctx->PSGetShaderResources(0,3,saved);
    ComPtr<ID3D11Buffer> prevcb;ctx->PSGetConstantBuffers(0,1,prevcb.GetAddressOf());
    const float cb[16]={float(td.Width),float(td.Height),shutter/100,diagnostic?float(diagnostic+1):(enabled?1.f:0.f),
        scale_x,scale_y,max_travel,rockport?rockport_strength/100.f:0.f,
        saturation/100,contrast/100,temperature/100,darkness/100,
        depth_reject/100,velocity_reject/100,color_reject/100,edge_protect/100};
    ctx->UpdateSubresource(s.cb.Get(),0,nullptr,cb,0,0);
    ID3D11Buffer* buffer=s.cb.Get();
    ID3D11ShaderResourceView* resources[]={t0.Get(),s.motion.view.Get(),s.depth.view.Get()};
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
void present(ra::command_queue* q,ra::swapchain*,const ra::rect*,const ra::rect*,uint32_t,const ra::rect*) {
    if(q->get_device()->get_api()!=ra::device_api::d3d11)return;
    std::lock_guard lock(mutex);auto it=states.find(q->get_device());if(it==states.end())return;
    auto& s=it->second;s.last_drawn=s.done;s.ready=false;s.done=false;s.taa_target.Reset();s.producer_depth.Reset();s.producer_motion.Reset();
    if(s.trace) {
        char m[128];sprintf_s(m,"[DuniaTrace] END frame=%llu records=%u (limit=160)",s.frames,s.trace_count);log(m);
        s.last_trace_count=s.trace_count;s.trace=false;
    }
    if(s.trace_pending){s.trace_pending=false;s.trace=true;s.trace_count=0;log("[DuniaTrace] BEGIN next frame: fullscreen candidate passes, max 160 records");}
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
        if(key(5,VK_F6)){s.trace=true;s.trace_count=0;log("[DuniaTrace] BEGIN next frame: fullscreen candidate passes, max 160 records");}
        if(change){save();char m[192];sprintf_s(m,"[FarCry VectorMB] enabled=%d debug=%d shutter=%.0f%% Rockport=%d strength=%.0f%%",enabled,diagnostic,shutter,rockport,rockport_strength);log(m);}
    }
    if(++s.frames%300==0){char m[256];sprintf_s(m,"[FarCry VectorMB] frame=%llu producer=%llu snapshots=%llu drawn=%llu skipped=%llu shutter=%.0f%%",
        s.frames,s.producers,s.captures,s.draws,s.skips,shutter);log(m);}
}
void overlay(ra::effect_runtime* runtime) {
    std::lock_guard lock(mutex);
    bool changed=false;
    ImGui::TextUnformatted("FarCry Enhanced | Dunia Lab v0.3.2");
    ImGui::TextWrapped("Standalone D3D11. Native TAA / SDR / 100% scale recommended.");
    if(ImGui::CollapsingHeader("Vector Motion Blur",ImGuiTreeNodeFlags_DefaultOpen)) {
        changed |= ImGui::Checkbox("Enable Vector Motion Blur",&enabled);
        changed |= ImGui::SliderFloat("Shutter Speed",&shutter,0,100,"%.0f%%");
        changed |= ImGui::SliderFloat("Maximum travel at 1080p",&max_travel,1,96,"%.0f px");
        ImGui::TextUnformatted("32 candidate taps; travel cap scales with shutter.");
        changed |= ImGui::Checkbox("Bypass temporal sharpening when effects are off",&no_sharpen);
        ImGui::TextWrapped("Active blur or grading replaces the temporal sharpening pass.");
    }
    if(ImGui::CollapsingHeader("Rockport | Hope County",ImGuiTreeNodeFlags_DefaultOpen)) {
        changed |= ImGui::Checkbox("Enable Rockport atmosphere",&rockport);
        changed |= ImGui::SliderFloat("Rockport intensity",&rockport_strength,0,100,"%.0f%%");
        changed |= ImGui::SliderFloat("Saturation",&saturation,0,150,"%.0f%%");
        changed |= ImGui::SliderFloat("Contrast",&contrast,0,100,"%.0f%%");
        changed |= ImGui::SliderFloat("Color temperature",&temperature,-100,100,"%.0f");
        changed |= ImGui::SliderFloat("Darkness",&darkness,0,60,"%.0f%%");
        ImGui::TextWrapped("Negative temperature cools shadows. Darkness is a midtone curve, not native exposure.");
        if(ImGui::Button("Reset Rockport controls")) {
            rockport_strength=65;saturation=73;contrast=30;temperature=-100;darkness=0;changed=true;
        }
    }
    if(ImGui::CollapsingHeader("Diagnostics / rejection",ImGuiTreeNodeFlags_DefaultOpen)) {
        const char* modes[]={"Off","Motion vectors","Raw depth","Edge rejection confidence","Passthrough + green marker"};
        ImGui::Combo("Visualization",&diagnostic,modes,IM_ARRAYSIZE(modes));
        changed |= ImGui::SliderFloat("Depth rejection",&depth_reject,0,200,"%.0f%%");
        changed |= ImGui::SliderFloat("Velocity rejection",&velocity_reject,0,200,"%.0f%%");
        changed |= ImGui::SliderFloat("Color rejection",&color_reject,0,200,"%.0f%%");
        changed |= ImGui::SliderFloat("Edge protection",&edge_protect,0,100,"%.0f%%");
        changed |= ImGui::SliderFloat("Velocity X scale",&scale_x,-4,4,"%.2f");
        changed |= ImGui::SliderFloat("Velocity Y scale",&scale_y,-4,4,"%.2f");
        ImGui::TextWrapped("100% = original rejection. 0% disables that test; values above 100% tighten it.");
        if(ImGui::Button("Reset blur diagnostics")) {
            diagnostic=0;depth_reject=velocity_reject=color_reject=edge_protect=100;scale_x=scale_y=1;max_travel=24;changed=true;
        }
        auto it=runtime?states.find(runtime->get_device()):states.end();
        if(it!=states.end()) {
            auto& st=it->second;
            ImGui::Separator();
            ImGui::Text("Last frame replacement: %s",st.last_drawn?"executed":"not executed");
            ImGui::Text("Scene %u x %u | vectors %u x %u | depth %u x %u",st.width,st.height,st.motion.width,st.motion.height,st.depth.width,st.depth.height);
            ImGui::Text("Producers: %llu | snapshots: %llu",static_cast<unsigned long long>(st.producers),static_cast<unsigned long long>(st.captures));
            ImGui::Text("Replacements: %llu | skipped consumers: %llu",static_cast<unsigned long long>(st.draws),static_cast<unsigned long long>(st.skips));
            if(ImGui::Button("Capture next frame to ReShade.log"))st.trace_pending=true;
            ImGui::Text("Trace: %s | last capture: %u records",st.trace_pending?"queued":st.trace?"capturing":"idle",st.last_trace_count);
        } else ImGui::TextUnformatted("Waiting for native Dunia rendering.");
        ImGui::TextWrapped("Trace records up to 160 candidate fullscreen passes; no GPU readback. Bloom, fog and AO are not yet hooked.");
    }
    if(changed)markEdited();
    if(ImGui::Button("Save settings now"))save();
    ImGui::TextUnformatted(dirty?"Settings pending autosave":"Settings saved");
    ImGui::TextWrapped("F5 Rockport | F6 trace | F7 blur | F8 vectors | F9/F10 shutter | Shift+F9/F10 Rockport strength");
}
}
extern "C" __declspec(dllexport) const char* NAME="FarCry VectorMB";
extern "C" __declspec(dllexport) const char* DESCRIPTION="Independent native Dunia vector blur and sharpening bypass";
BOOL APIENTRY DllMain(HMODULE module,DWORD reason,LPVOID) {
    if(reason==DLL_PROCESS_ATTACH) {
        if(!reshade::register_addon(module))return FALSE;
        GetModuleFileNameW(module,ini,MAX_PATH);
        if(auto* end=wcsrchr(ini,L'\\'))wcscpy_s(end+1,MAX_PATH-(end+1-ini),L"FarCry-VectorMB.ini");
        enabled=GetPrivateProfileIntW(L"VectorMB",L"Enabled",1,ini)!=0;
        no_sharpen=GetPrivateProfileIntW(L"VectorMB",L"DisableSharpening",1,ini)!=0;
        shutter=readFloat(L"ShutterSpeed",50,0,100);scale_x=readFloat(L"VelocityScaleX",1,-4,4);
        scale_y=readFloat(L"VelocityScaleY",1,-4,4);max_travel=readFloat(L"MaxTravel1080p",24,1,96);
        rockport=GetPrivateProfileIntW(L"VectorMB",L"RockportEnabled",0,ini)!=0;
        rockport_strength=readFloat(L"RockportStrength",65,0,100);
        saturation=readFloat(L"Saturation",73,0,150);contrast=readFloat(L"Contrast",30,0,100);
        temperature=readFloat(L"Temperature",-100,-100,100);darkness=readFloat(L"Darkness",0,0,60);
        depth_reject=readFloat(L"DepthRejection",100,0,200);velocity_reject=readFloat(L"VelocityRejection",100,0,200);
        color_reject=readFloat(L"ColorRejection",100,0,200);edge_protect=readFloat(L"EdgeProtection",100,0,100);
        reshade::register_event<reshade::addon_event::init_pipeline>(init_pipeline);
        reshade::register_event<reshade::addon_event::destroy_pipeline>(destroy_pipeline);
        reshade::register_event<reshade::addon_event::destroy_device>(destroy_device);
        reshade::register_event<reshade::addon_event::dispatch>(dispatch);
        reshade::register_event<reshade::addon_event::draw>(draw);
        reshade::register_event<reshade::addon_event::draw_indexed>(draw_indexed);
        reshade::register_event<reshade::addon_event::present>(present);
        reshade::register_overlay("FarCry Enhanced",overlay);
    } else if(reason==DLL_PROCESS_DETACH){reshade::unregister_overlay("FarCry Enhanced",overlay);reshade::unregister_addon(module);}
    return TRUE;
}
