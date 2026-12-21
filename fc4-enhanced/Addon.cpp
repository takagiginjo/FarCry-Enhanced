// Far Cry 4 Enhanced: ReShade API20 adapter for the MIT FarCry4-DLSS temporal core.
// No independent Present, context vtable hooks, proxy DLL, Streamline or custom swap chain.
#include "common.h"
#define ImTextureID ImU64
#include <imgui.h>
#include <reshade.hpp>
#include <d3dcompiler.h>
#include <algorithm>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include "camera.h"
#include "context_state.h"
#include "scene_finder.h"
#include "low_resolution.h"
#include "upscaler.h"
#include "settings.h"
#include "log.h"
#include "KyratControls.h"
#include "KyratNativeBytecode.h"
#include "KyratCopyBytecode.h"
using namespace reshade::api;
KyratControls kyrat;
namespace {
std::recursive_mutex& mu=*new std::recursive_mutex;
device* owner=nullptr;
uint64_t backbuffer=0;
Size window_size{};
unsigned diag=0;
bool busy=false,started=false,done=false;
struct Busy{bool prev;Busy():prev(busy){busy=true;}~Busy(){busy=prev;}};
struct Mapped {uint64_t id=0;void* actual=nullptr;UINT size=0;alignas(16) float data[LARGEST_CAMERA_BUFFER/4];};
Mapped maps[16];
std::unordered_map<device*,std::unordered_map<uint64_t,uint32_t>>& hashes=*new std::unordered_map<device*,std::unordered_map<uint64_t,uint32_t>>;
std::unordered_map<command_list*,uint32_t>& bound=*new std::unordered_map<command_list*,uint32_t>;
struct State{
 ComPtr<ID3D11Resource> velocity_target,last_color;
 ComPtr<ID3D11ShaderResourceView> motion,depth;
 ComPtr<ID3D11PixelShader> post,copy;
 ComPtr<ID3D11Buffer> cb;
 ComPtr<ID3D11SamplerState> sampler;
 uint64_t frames=0,resolves=0,posts=0,targets=0;
};
State& st=*new State;
uint32_t crc(const void* p,size_t n){uint32_t h=~0u;auto b=(const uint8_t*)p;while(n--){h^=*b++;for(int k=0;k<8;++k)h=(h>>1)^((0u-(h&1u))&0xedb88320u);}return ~h;}
uint32_t hash(device* d,IUnknown* p){auto it=hashes.find(d);if(it==hashes.end())return 0;auto j=it->second.find(reinterpret_cast<uint64_t>(p));return j==it->second.end()?0:j->second;}
bool tracked(uint32_t h){return h==0x838C53D0||h==0x45A69747||h==0x4F35D53E||h==0x8E13E570||h==0x4FA8370C||h==0xEF0D132E||h==0x94BCE4CE;}
void init_pipe(device* d,pipeline_layout,uint32_t n,const pipeline_subobject* so,pipeline p){
 if(d->get_api()!=device_api::d3d11||busy||mod_is_drawing)return;
 for(uint32_t i=0;i<n;++i){
  if(so[i].type!=pipeline_subobject_type::pixel_shader&&so[i].type!=pipeline_subobject_type::vertex_shader)continue;
  if(!so[i].count||!so[i].data)continue;const auto& sh=*static_cast<const shader_desc*>(so[i].data);
  if(!sh.code||!sh.code_size)continue;uint32_t h=crc(sh.code,sh.code_size);
  if(tracked(h)){std::lock_guard lock(mu);hashes[d][p.handle]=h;}
 }
}
void destroy_pipe(device* d,pipeline p){std::lock_guard lock(mu);auto it=hashes.find(d);if(it!=hashes.end())it->second.erase(p.handle);}
void destroy_list(command_list* c){std::lock_guard lock(mu);bound.erase(c);}
void bind_pipe(command_list* c,pipeline_stage stages,pipeline p){
 if(busy||mod_is_drawing||c->get_device()->get_api()!=device_api::d3d11||!(uint32_t(stages)&uint32_t(pipeline_stage::pixel_shader)))return;
 std::lock_guard lock(mu);bound[c]=hash(c->get_device(),reinterpret_cast<IUnknown*>(p.handle));
}
void on_map(device* d,resource r,uint64_t offset,uint64_t size,map_access access,void** data){
 if(busy||mod_is_drawing||d!=owner||diag||!upscaler_is_active()||offset||access!=map_access::write_discard||!data||!*data)return;
 std::lock_guard lock(mu);auto desc=d->get_resource_desc(r);
 if(desc.type!=resource_type::buffer||!(uint32_t(desc.usage)&uint32_t(resource_usage::constant_buffer))||desc.buffer.size>LARGEST_CAMERA_BUFFER||
    !camera_wants_buffer(UINT(desc.buffer.size))||(size!=UINT64_MAX&&size!=desc.buffer.size))return;
 for(auto& m:maps)if(!m.id){m.id=r.handle;m.actual=*data;m.size=UINT(desc.buffer.size);*data=m.data;break;}
}
void on_unmap(device* d,resource r){
 if(d!=owner)return;std::lock_guard lock(mu);
 for(auto& m:maps)if(m.id==r.handle){camera_edit_buffer(m.data,m.size);memcpy(m.actual,m.data,m.size);m.id=0;break;}
}
void targets(command_list* cl,uint32_t count,const resource_view* views,resource_view depth){
 if(busy||mod_is_drawing||diag||cl->get_device()!=owner||!upscaler_is_wanted()||!count||count>8||!views)return;
 auto* c=reinterpret_cast<ID3D11DeviceContext*>(cl->get_native());if(!c||c->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
 std::lock_guard lock(mu);Busy guard;
 ID3D11RenderTargetView* rt[8]{};for(UINT i=0;i<count;++i)rt[i]=reinterpret_cast<ID3D11RenderTargetView*>(views[i].handle);
 if(count>=5&&rt[4])upscaler_remember_motion(rt[4]);
 ++st.targets;
 scene_finder_target_changed(c,count,rt,reinterpret_cast<ID3D11DepthStencilView*>(depth.handle));
}
bool same(ID3D11Resource* a,ID3D11Resource* b){if(!a||!b)return false;ComPtr<IUnknown> x,y;return SUCCEEDED(a->QueryInterface(IID_PPV_ARGS(&x)))&&SUCCEEDED(b->QueryInterface(IID_PPV_ARGS(&y)))&&x.Get()==y.Get();}
ComPtr<ID3D11Resource> res(ID3D11View* v){ComPtr<ID3D11Resource> r;if(v)v->GetResource(&r);return r;}
bool tex(ID3D11View* v,D3D11_TEXTURE2D_DESC& d){return texture_behind(v,d)&&d.ArraySize==1&&d.MipLevels==1&&d.SampleDesc.Count==1;}
bool sizeeq(const D3D11_TEXTURE2D_DESC& a,const D3D11_TEXTURE2D_DESC& b){return a.Width==b.Width&&a.Height==b.Height;}
bool bgra(DXGI_FORMAT f){return f==DXGI_FORMAT_B8G8R8A8_TYPELESS||f==DXGI_FORMAT_B8G8R8A8_UNORM||f==DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;}
bool prepare(ID3D11Device* d){
 if(!st.post&&FAILED(d->CreatePixelShader(g_KyratNative,sizeof(g_KyratNative),nullptr,&st.post)))return false;
 if(!st.cb){D3D11_BUFFER_DESC b{};b.ByteWidth=48;b.Usage=D3D11_USAGE_DEFAULT;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;if(FAILED(d->CreateBuffer(&b,nullptr,&st.cb)))return false;}
 if(!st.sampler){D3D11_SAMPLER_DESC s{};s.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;s.AddressU=s.AddressV=s.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;s.ComparisonFunc=D3D11_COMPARISON_NEVER;s.MaxLOD=D3D11_FLOAT32_MAX;if(FAILED(d->CreateSamplerState(&s,&st.sampler)))return false;}
 return true;
}
bool process(command_list* cl,UINT n,UINT instances,UINT first,INT base,UINT fi,bool indexed){
 if(busy||mod_is_drawing||diag==1||cl->get_device()!=owner||n<3||n>6||instances!=1||fi)return false;
 std::lock_guard lock(mu);auto it=bound.find(cl);if(it==bound.end()||!it->second)return false;uint32_t h=it->second;
 if(h!=0x838C53D0&&h!=0x45A69747&&h!=0x4F35D53E&&h!=0x8E13E570&&h!=0x4FA8370C)return false;
 auto* c=reinterpret_cast<ID3D11DeviceContext*>(cl->get_native());if(!c||c->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return false;
 Busy guard;ComPtr<ID3D11PixelShader> ps;ComPtr<ID3D11VertexShader> vs;ID3D11ClassInstance* ci[256]{};UINT nc=256;
 c->PSGetShader(&ps,ci,&nc);for(UINT i=0;i<std::min(nc,256u);++i)if(ci[i])ci[i]->Release();c->VSGetShader(&vs,nullptr,nullptr);
 if(nc||hash(owner,ps.Get())!=h||hash(owner,vs.Get())!=(h==0x4FA8370C?0x94BCE4CE:0xEF0D132E))return false;
 ID3D11RenderTargetView* raw[8]{};ComPtr<ID3D11RenderTargetView> rt[8];ComPtr<ID3D11DepthStencilView> ds;c->OMGetRenderTargets(8,raw,&ds);for(int i=0;i<8;++i)rt[i].Attach(raw[i]);
 D3D11_TEXTURE2D_DESC td{};if(ds||!tex(rt[0].Get(),td))return false;
 ID3D11ShaderResourceView* sr[3]{};ComPtr<ID3D11ShaderResourceView> in[3];c->PSGetShaderResources(0,3,sr);for(int i=0;i<3;++i)in[i].Attach(sr[i]);
 D3D11_TEXTURE2D_DESC d0{},d1{};if(!tex(in[0].Get(),d0))return false;
 if(h==0x838C53D0){
  if(td.Format!=DXGI_FORMAT_R16G16_TYPELESS||d0.Format!=DXGI_FORMAT_R32G8X24_TYPELESS||!sizeeq(td,d0)||!tex(in[1].Get(),d1)||!sizeeq(td,d1)||d1.Format!=DXGI_FORMAT_R16G16_TYPELESS)return false;
  st.depth=in[0];st.velocity_target=res(rt[0].Get());st.motion.Reset();
  if(!diag&&upscaler_is_active())upscaler_remember_motion(rt[0].Get());
  ++st.resolves;return false;
 }
 if(h==0x45A69747||h==0x4F35D53E||h==0x8E13E570){
  if(bgra(td.Format)&&sizeeq(td,d0)){st.last_color=res(rt[0].Get());if(h==0x8E13E570&&d0.Format==DXGI_FORMAT_R16G16_TYPELESS)st.motion=in[0];}
  // Tonemap input is HDR but same dimensions.
  return false;
 }
 if(st.velocity_target&&same(res(in[0].Get()).Get(),st.velocity_target.Get())&&td.Format==DXGI_FORMAT_R16G16_TYPELESS&&sizeeq(td,d0)){
  // The following native copy writes the resolved velocity into the game's main motion texture.
  // The producer SRV is safe to read later, unless a newer resolve supersedes it.
  st.motion=in[0];return false;
 }
 if(done||!st.last_color||!same(res(in[0].Get()).Get(),st.last_color.Get())||!bgra(d0.Format)||td.Format!=DXGI_FORMAT_B8G8R8A8_UNORM||
    td.Width!=window_size.width||td.Height!=window_size.height)return false;
 if(!same(res(rt[0].Get()).Get(),reinterpret_cast<ID3D11Resource*>(backbuffer)))return false;
 for(int i=1;i<8;++i)if(rt[i])return false;
 D3D11_VIEWPORT vp{};UINT vn=1;c->RSGetViewports(&vn,&vp);if(vn!=1||vp.TopLeftX!=0||vp.TopLeftY!=0||vp.Width!=td.Width||vp.Height!=td.Height)return false;
 if(settings.mode==Mode::DLSS&&!diag){
  if(sizeeq(td,d0))return false;
  ComPtr<ID3D11Texture2D> source=texture_behind(in[0].Get(),d0),destination=texture_behind(rt[0].Get(),td);
  ComPtr<ID3D11Device> dev;c->GetDevice(&dev);
  if(!st.copy&&FAILED(dev->CreatePixelShader(g_KyratCopy,sizeof(g_KyratCopy),nullptr,&st.copy)))return false;
  auto* reconstructed=scene_finder_try_dlss_copy(source.Get(),destination.Get());
  if(!reconstructed)return false; // native enlargement remains the fallback
  D3D11_TEXTURE2D_DESC result_desc{};
  if(!tex(reconstructed,result_desc)||!sizeeq(td,result_desc)||result_desc.Format!=DXGI_FORMAT_R8G8B8A8_UNORM)return false;
  c->PSSetShaderResources(0,1,&reconstructed);
  // CCopyProvider's UV scale belongs to the old reduced-resolution source.
  // Read output pixels by SV_Position instead, preserving the game's quad and target.
  c->PSSetShader(st.copy.Get(),nullptr,0);
  if(indexed)c->DrawIndexed(n,first,base);else c->Draw(n,first);
  c->PSSetShader(ps.Get(),nullptr,0);
  c->PSSetShaderResources(0,1,sr);
  static bool logged=false;if(!logged){log_line("Kyrat SR direct pixel copy: %ux%u -> %ux%u",result_desc.Width,result_desc.Height,td.Width,td.Height);logged=true;}
  done=true;return true;
 }
 if(!sizeeq(td,d0))return false;
 D3D11_TEXTURE2D_DESC md{},dd{};bool vectors=tex(st.motion.Get(),md)&&tex(st.depth.Get(),dd)&&sizeeq(md,dd)&&sizeeq(md,td);
 float p[12]{};kyrat_params(p,p+4,vectors,false);p[8]=float(kyrat.mb_quality);
 if(p[0]==0&&p[3]==0&&p[4]==0&&p[5]==1&&p[6]==0&&p[7]==0)return false;
 ComPtr<ID3D11Device> dev;c->GetDevice(&dev);if(!prepare(dev.Get()))return false;
 ComPtr<ID3D11Buffer> old;ComPtr<ID3D11DeviceContext1> c1;UINT offset=0,length=0;if(FAILED(c->QueryInterface(IID_PPV_ARGS(&c1))))return false;
 c1->PSGetConstantBuffers1(13,1,&old,&offset,&length);ComPtr<ID3D11SamplerState> oldsam;c->PSGetSamplers(0,1,&oldsam);
 c->UpdateSubresource(st.cb.Get(),0,nullptr,p,0,0);ID3D11Buffer* b=st.cb.Get();c->PSSetConstantBuffers(13,1,&b);
 ID3D11ShaderResourceView* v[2]={vectors?st.motion.Get():nullptr,vectors?st.depth.Get():nullptr};c->PSSetShaderResources(1,2,v);
 ID3D11SamplerState* sampler=st.sampler.Get();c->PSSetSamplers(0,1,&sampler);c->PSSetShader(st.post.Get(),nullptr,0);
 if(indexed)c->DrawIndexed(n,first,base);else c->Draw(n,first);
 c->PSSetShader(ps.Get(),nullptr,0);c->PSSetShaderResources(1,2,sr+1);sampler=oldsam.Get();c->PSSetSamplers(0,1,&sampler);
 b=old.Get();c1->PSSetConstantBuffers1(13,1,&b,&offset,&length);
 done=true;if(++st.posts==1)log_line("Kyrat native pre-HUD post pass: vectors=%d",vectors);return true;
}
bool draw(command_list* c,uint32_t n,uint32_t i,uint32_t f,uint32_t fi){return process(c,n,i,f,0,fi,false);}
bool indexed(command_list* c,uint32_t n,uint32_t i,uint32_t f,int32_t b,uint32_t fi){return process(c,n,i,f,b,fi,true);}
void present(command_queue* q,swapchain* sc,const rect*,const rect*,uint32_t,const rect*){
 auto* d=sc->get_device();if(d->get_api()!=device_api::d3d11)return;
 auto r=sc->get_current_back_buffer();auto desc=d->get_resource_desc(r);if(desc.type!=resource_type::texture_2d||desc.texture.width<640||desc.texture.height<360)return;
 std::lock_guard lock(mu);if(owner&&owner!=d)return;owner=d;backbuffer=r.handle;window_size={desc.texture.width,desc.texture.height};
 Busy guard;auto* dev=reinterpret_cast<ID3D11Device*>(d->get_native());ComPtr<ID3D11DeviceContext> c;dev->GetImmediateContext(&c);
 if(!diag&&c){scene_finder_begin_frame();scene_finder_end_frame(c.Get(),window_size);}
 st.velocity_target.Reset();st.last_color.Reset();st.motion.Reset();st.depth.Reset();done=false;
 if(++st.frames%300==0)log_line("frames=%llu native posts=%llu resolved motion=%llu target binds=%llu mode=%d status=%d",st.frames,st.posts,st.resolves,st.targets,int(settings.mode),int(upscaler_status()));
}
void destroy_sc(swapchain* sc,bool){std::lock_guard lock(mu);if(sc->get_device()==owner){backbuffer=0;st.last_color.Reset();st.motion.Reset();st.depth.Reset();st.velocity_target.Reset();}}
int get(const char* name,int def,int lo,int hi){return std::clamp(settings_read(name,def),lo,hi);}
void overlay(effect_runtime*){
 if(!imgui_function_table_instance())return;std::lock_guard lock(mu);
 ImGui::TextUnformatted("Far Cry 4 Enhanced | Adaptive VMB2 experimental");
 ImGui::Text("Frames %llu | Native post %llu | Motion resolve %llu",st.frames,st.posts,st.resolves);
 ImGui::Text("Upscaler status %d (0 waiting, 1 running, 2 failed)",int(upscaler_status()));
 int m=int(settings.mode);if(!diag&&ImGui::Combo("Reconstruction",&m,"Native\0DLAA\0DLSS\0")){
  if(m==2&&!low_resolution_is_possible()){log_line("DLSS resolution control unsupported; leaving mode unchanged");}else{choose_mode(Mode(m));settings_save("enabled",m);}
 }
 if(ImGui::Combo("DLSS quality",&settings.quality,"Quality\0Balanced\0Performance\0Ultra Performance\0"))settings_save("quality",settings.quality);
 if(ImGui::SliderInt("DLSS sharpening",&settings.sharpness,0,10))settings_save("sharpness",settings.sharpness);
 auto slider=[](const char* l,const char* key,int& v,int lo,int hi){if(ImGui::SliderInt(l,&v,lo,hi,"%d%%"))settings_save(key,v);};
 bool guards=kyrat.legacy_guards!=0;if(ImGui::Checkbox("Legacy weapon / rejection guards",&guards)){kyrat.legacy_guards=guards;settings_save("legacy_guards",guards);}
 bool mb=kyrat.motion!=0;if(ImGui::Checkbox("Vector Motion Blur",&mb)){kyrat.motion=mb;settings_save("motion",mb);}
 if(ImGui::SliderInt("Motion Blur Quality",&kyrat.mb_quality,0,1,kyrat.mb_quality?"Quality (16 samples)":"Performance (8 samples)"))settings_save("MotionBlurQuality",kyrat.mb_quality);
 slider("Shutter speed","shutter",kyrat.shutter,0,100);slider("Max travel (1080p px)","travel",kyrat.travel,8,192);
 slider("Depth rejection","rejection",kyrat.rejection,0,100);slider("DLSS shutter scale","sr_scale",kyrat.sr_scale,0,100);
 slider("Peripheral defocus","lens",kyrat.lens,0,100);slider("Defocus radius (%)","lr",kyrat.lr,0,150);slider("Defocus quality (0=8, 1=16)","lq",kyrat.lq,0,1);slider("Chromatic aberration","ca",kyrat.ca,0,100);slider("Rockport intensity","rockport",kyrat.rockport,0,100);
 slider("Saturation","saturation",kyrat.saturation,0,150);slider("Contrast","contrast",kyrat.contrast,-100,100);slider("Temperature","temperature",kyrat.temperature,-100,100);
 ImGui::TextUnformatted("Native motion blur OFF. For native first test use captured temporal AA; for DLSS/DLAA use native AA OFF.");
}
}
extern "C" __declspec(dllexport) const char* NAME="Far Cry 4 Enhanced";
extern "C" __declspec(dllexport) const char* DESCRIPTION="Native vector blur and experimental NGX reconstruction, without custom Present hooks.";
BOOL APIENTRY DllMain(HMODULE m,DWORD reason,LPVOID){
 if(reason==DLL_PROCESS_ATTACH){
  if(!reshade::register_addon(m))return FALSE;
  char folder[MAX_PATH]{};GetModuleFileNameA(m,folder,MAX_PATH);auto slash=strrchr(folder,'\\');if(!slash){reshade::unregister_addon(m);return FALSE;}slash[1]=0;
  log_open(folder);settings_load(folder);CrashGuard cg("starting");if(cg.crashed_last_time()){settings.mode=Mode::Off;settings_save("enabled",0);}
  diag=get("rtss_diagnostic",0,0,2);if(diag)settings.mode=Mode::Off;
  kyrat.legacy_guards=get("legacy_guards",1,0,1);kyrat.mb_quality=get("MotionBlurQuality",0,0,1);kyrat.motion=get("motion",1,0,1);kyrat.shutter=get("shutter",50,0,100);kyrat.travel=get("travel",96,8,192);kyrat.rejection=get("rejection",75,0,100);kyrat.lens=get("lens",0,0,100);kyrat.lr=get("lr",100,0,150);kyrat.lq=get("lq",1,0,1);kyrat.ca=get("ca",0,0,100);kyrat.rockport=get("rockport",0,0,100);kyrat.saturation=get("saturation",100,0,150);kyrat.contrast=get("contrast",0,-100,100);kyrat.temperature=get("temperature",0,-100,100);kyrat.sr_scale=get("sr_scale",65,0,100);
  log_line("Kyrat Enhanced 0.1.3 API20; rtss_diagnostic=%u; no Present vtable hook or frame generation",diag);
  if(diag==1)return TRUE;
  reshade::register_event<reshade::addon_event::init_pipeline>(init_pipe);reshade::register_event<reshade::addon_event::destroy_pipeline>(destroy_pipe);
  reshade::register_event<reshade::addon_event::destroy_command_list>(destroy_list);reshade::register_event<reshade::addon_event::bind_pipeline>(bind_pipe);
  if(!diag){reshade::register_event<reshade::addon_event::map_buffer_region>(on_map);reshade::register_event<reshade::addon_event::unmap_buffer_region>(on_unmap);reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(targets);}
  reshade::register_event<reshade::addon_event::draw>(draw);reshade::register_event<reshade::addon_event::draw_indexed>(indexed);
  reshade::register_event<reshade::addon_event::present>(present);reshade::register_event<reshade::addon_event::destroy_swapchain>(destroy_sc);
  reshade::register_overlay("Far Cry 4 Enhanced",overlay);
 }else if(reason==DLL_PROCESS_DETACH){if(diag!=1)reshade::unregister_overlay("Far Cry 4 Enhanced",overlay);reshade::unregister_addon(m);}
 return TRUE;
}
