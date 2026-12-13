// Project Gughech: bounded one-frame GPU timestamp diagnostic, DX11/API20.
// No shader replacement, state reset, Present hook replacement or synchronous readback.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <reshade.hpp>
#include <atomic>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
using Microsoft::WRL::ComPtr;
using namespace reshade::api;
namespace {
constexpr unsigned cap=4096;
std::mutex mu;
std::atomic<bool> active{false};
std::unordered_map<device*,std::unordered_map<uint64_t,uint32_t>> shaders;
struct Sample {uint32_t hash;char kind;UINT w,h;};
std::vector<Sample> samples;
std::vector<ComPtr<ID3D11Query>> marks;
ComPtr<ID3D11Query> disjoint;
ComPtr<ID3D11DeviceContext> immediate;
device* owner=nullptr;
bool pending=false,down=false,truncated=false;
unsigned polls=0,serial=0;
std::string directory;
uint32_t crc(const void* data,size_t n){
 uint32_t h=~0u;auto p=static_cast<const uint8_t*>(data);
 while(n--){h^=*p++;for(int i=0;i<8;++i)h=(h>>1)^((0u-(h&1u))&0xedb88320u);}return ~h;
}
void log(const char* m){reshade::log::message(reshade::log::level::info,m);}
void init_pipeline(device* d,pipeline_layout,uint32_t n,const pipeline_subobject* so,pipeline p){
 if(d->get_api()!=device_api::d3d11)return;
 for(uint32_t i=0;i<n;++i){
  if(so[i].type!=pipeline_subobject_type::pixel_shader&&so[i].type!=pipeline_subobject_type::compute_shader)continue;
  if(!so[i].count||!so[i].data)continue;auto& sh=*static_cast<const shader_desc*>(so[i].data);
  if(!sh.code||!sh.code_size)continue;
  std::lock_guard lock(mu);shaders[d][p.handle]=crc(sh.code,sh.code_size);
 }
}
void destroy_pipeline(device* d,pipeline p){std::lock_guard lock(mu);auto i=shaders.find(d);if(i!=shaders.end())i->second.erase(p.handle);}
void reset(){
 active.store(false,std::memory_order_relaxed);pending=false;owner=nullptr;
 samples.clear();marks.clear();disjoint.Reset();immediate.Reset();polls=0;truncated=false;
}
void destroy_device(device* d){std::lock_guard lock(mu);if(owner==d)reset();shaders.erase(d);}
void stamp(command_list* cl,char kind){
 if(!active.load(std::memory_order_relaxed)||cl->get_device()->get_api()!=device_api::d3d11)return;
 std::lock_guard lock(mu);if(!active.load(std::memory_order_relaxed)||cl->get_device()!=owner)return;
 auto* c=reinterpret_cast<ID3D11DeviceContext*>(cl->get_native());
 if(c!=immediate.Get())return;
 if(samples.size()>=cap){if(!truncated){c->End(marks[cap].Get());truncated=true;}return;}
 uint64_t key=0;UINT w=0,h=0;
 if(kind=='C'){ComPtr<ID3D11ComputeShader> s;c->CSGetShader(s.GetAddressOf(),nullptr,nullptr);key=reinterpret_cast<uint64_t>(s.Get());}
 else{ComPtr<ID3D11PixelShader> s;c->PSGetShader(s.GetAddressOf(),nullptr,nullptr);key=reinterpret_cast<uint64_t>(s.Get());D3D11_VIEWPORT vp{};UINT n=1;c->RSGetViewports(&n,&vp);if(n){w=UINT(vp.Width);h=UINT(vp.Height);}}
 uint32_t hash=0;auto it=shaders.find(owner);if(it!=shaders.end()){auto f=it->second.find(key);if(f!=it->second.end())hash=f->second;}
 c->End(marks[samples.size()].Get());samples.push_back({hash,kind,w,h});
}
bool draw(command_list* c,uint32_t,uint32_t,uint32_t,uint32_t){stamp(c,'P');return false;}
bool indexed(command_list* c,uint32_t,uint32_t,uint32_t,int32_t,uint32_t){stamp(c,'P');return false;}
bool dispatch(command_list* c,uint32_t,uint32_t,uint32_t){stamp(c,'C');return false;}
bool indirect(command_list* c,indirect_command type,resource,uint64_t,uint32_t,uint32_t){stamp(c,type==indirect_command::dispatch?'C':'P');return false;}
void begin(device* d){
 auto* native=reinterpret_cast<ID3D11Device*>(d->get_native());
 native->GetImmediateContext(immediate.GetAddressOf());if(!immediate){reset();return;}
 D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
 if(FAILED(native->CreateQuery(&q,disjoint.GetAddressOf()))){reset();return;}
 q.Query=D3D11_QUERY_TIMESTAMP;marks.resize(cap+1);
 for(auto& m:marks)if(FAILED(native->CreateQuery(&q,m.GetAddressOf()))){reset();log("[Gughech GPU] Query allocation failed");return;}
 samples.reserve(cap);owner=d;immediate->Begin(disjoint.Get());
 active.store(true,std::memory_order_relaxed);log("[Gughech GPU] Capturing next frame");
}
void poll(){
 D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
 HRESULT hr=immediate->GetData(disjoint.Get(),&dj,sizeof(dj),D3D11_ASYNC_GETDATA_DONOTFLUSH);
 if(hr==S_FALSE){if(++polls>120){log("[Gughech GPU] Query timeout");reset();}return;}
 if(FAILED(hr)||dj.Disjoint||!dj.Frequency||samples.empty()){log("[Gughech GPU] Invalid/disjoint sample");reset();return;}
 std::vector<UINT64> ticks(samples.size()+1);
 for(size_t i=0;i<ticks.size();++i){
  hr=immediate->GetData(marks[i].Get(),&ticks[i],sizeof(UINT64),D3D11_ASYNC_GETDATA_DONOTFLUSH);
  if(hr==S_FALSE){if(++polls>120)reset();return;}if(FAILED(hr)){reset();return;}
 }
 char path[MAX_PATH];sprintf_s(path,"%s\\gpu_%lu_%llu_%u.csv",directory.c_str(),GetCurrentProcessId(),GetTickCount64(),serial++);
 FILE* f=nullptr;fopen_s(&f,path,"w");
 if(f){fprintf(f,"# GPU timestamp intervals; not exact isolated shader durations; truncated=%d, events=%zu\n",truncated,samples.size());
 fprintf(f,"event,stage,crc32,viewport_w,viewport_h,interval_ms\n");
 for(size_t i=0;i<samples.size();++i){auto& s=samples[i];double ms=ticks[i+1]>=ticks[i]?1000.0*double(ticks[i+1]-ticks[i])/double(dj.Frequency):0;
 fprintf(f,"%zu,%c,%08X,%u,%u,%.6f\n",i,s.kind,s.hash,s.w,s.h,ms);}
 fclose(f);log("[Gughech GPU] CSV written");}
 reset();
}
void present(effect_runtime* r){
 if(r->get_device()->get_api()!=device_api::d3d11)return;
 DWORD fg=0;GetWindowThreadProcessId(GetForegroundWindow(),&fg);
 bool key=fg==GetCurrentProcessId()&&(GetAsyncKeyState(VK_CONTROL)&0x8000)&&(GetAsyncKeyState(VK_F7)&0x8000);
 std::lock_guard lock(mu);bool pressed=key&&!down;down=key;
 if(owner&&owner!=r->get_device())return;
 if(active.load(std::memory_order_relaxed)){
  active.store(false,std::memory_order_relaxed);
  if(!truncated)immediate->End(marks[samples.size()].Get());
  immediate->End(disjoint.Get());pending=true;return;
 }
 if(pending){poll();return;}
 if(pressed)begin(r->get_device());
}
}
extern "C" __declspec(dllexport) const char* NAME="Gughech GPU Probe";
extern "C" __declspec(dllexport) const char* DESCRIPTION="Ctrl+F7: one-frame GPU timestamp interval CSV.";
BOOL APIENTRY DllMain(HMODULE m,DWORD reason,LPVOID){
 if(reason==DLL_PROCESS_ATTACH){
  if(!reshade::register_addon(m))return FALSE;
  char path[MAX_PATH]{};GetModuleFileNameA(m,path,MAX_PATH);directory=path;
  auto slash=directory.find_last_of('\\');if(slash==std::string::npos){reshade::unregister_addon(m);return FALSE;}
  directory.resize(slash);directory+="\\GughechGPUProfiles";CreateDirectoryA(directory.c_str(),nullptr);
  reshade::register_event<reshade::addon_event::init_pipeline>(init_pipeline);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(destroy_pipeline);
  reshade::register_event<reshade::addon_event::destroy_device>(destroy_device);
  reshade::register_event<reshade::addon_event::draw>(draw);
  reshade::register_event<reshade::addon_event::draw_indexed>(indexed);
  reshade::register_event<reshade::addon_event::dispatch>(dispatch);
  reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(indirect);
  reshade::register_event<reshade::addon_event::reshade_present>(present);
 }else if(reason==DLL_PROCESS_DETACH){reset();reshade::unregister_addon(m);}
 return TRUE;
}
