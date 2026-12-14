// London Probe: read-only ReShade API20 D3D11/D3D12 pipeline discovery.
// No native context state mutations, shader replacement, or game hooks outside ReShade.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <reshade.hpp>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
using namespace reshade::api;
namespace {
std::mutex mu;std::atomic<bool> active{false};
constexpr size_t maxbytes=128ull*1024*1024;
constexpr unsigned maxrecords=3000,maxgeometry=128;
struct Shader {uint32_t hash=0;char stage='?';};
struct Cached {std::string name;std::vector<uint8_t> data;};
struct PSO {uint32_t vs=0,ps=0,cs=0;uint64_t layout=0;};
struct List {uint64_t graphics=0,compute=0,rt=0,ds=0,table=0,layout=0;unsigned tables=0;float w=0,h=0;};
std::unordered_map<device*,std::unordered_map<uint64_t,PSO>> pipelines;
std::unordered_map<command_list*,List> lists;
std::unordered_map<uint64_t,Cached> cache;
std::unordered_set<uint64_t> written;
std::unordered_map<uint64_t,unsigned> seen;
std::string dir;FILE* out=nullptr;device* owner=nullptr;
size_t bytes=0,dropped=0;unsigned frames=0,records=0,geometry=0,suppressed=0,serial=0;
bool keydown=false;
bool supported(device* d){return d->get_api()==device_api::d3d11||d->get_api()==device_api::d3d12;}
uint32_t crc(const void* p,size_t n){auto b=static_cast<const uint8_t*>(p);uint32_t h=~0u;while(n--){h^=*b++;for(int k=0;k<8;++k)h=(h>>1)^((0u-(h&1u))&0xedb88320u);}return ~h;}
void log(const char* s){reshade::log::message(reshade::log::level::info,s);}
void init(device* d,pipeline_layout layout,uint32_t count,const pipeline_subobject* sub,pipeline p){
 if(!supported(d))return;
 std::lock_guard lock(mu);PSO v{};v.layout=layout.handle;
 for(uint32_t i=0;i<count;++i){
  char stage=0;const char* prefix=nullptr;
  switch(sub[i].type){
   case pipeline_subobject_type::vertex_shader:stage='V';prefix="vs";break;
   case pipeline_subobject_type::pixel_shader:stage='P';prefix="ps";break;
   case pipeline_subobject_type::compute_shader:stage='C';prefix="cs";break;
   default:continue;
  }
  if(!sub[i].count||!sub[i].data)continue;
  const auto& sh=*static_cast<const shader_desc*>(sub[i].data);
  if(!sh.code||!sh.code_size)continue;
  auto h=crc(sh.code,sh.code_size);if(stage=='V')v.vs=h;else if(stage=='P')v.ps=h;else v.cs=h;
  uint64_t k=(uint64_t(stage)<<32)|h;
  if(cache.count(k))continue;
  if(cache.size()>=16000||sh.code_size>maxbytes-bytes){++dropped;continue;}
  try{char n[64];sprintf_s(n,"%s_%08X.dxbc",prefix,h);Cached c;c.name=n;auto data=static_cast<const uint8_t*>(sh.code);c.data.assign(data,data+sh.code_size);cache.emplace(k,std::move(c));bytes+=sh.code_size;}catch(...){++dropped;}
 }
 if(v.vs||v.ps||v.cs)pipelines[d][p.handle]=v;
}
void destroy(device* d,pipeline p){std::lock_guard lock(mu);auto i=pipelines.find(d);if(i!=pipelines.end())i->second.erase(p.handle);}
void destroy_device(device* d){std::lock_guard lock(mu);pipelines.erase(d);if(d==owner){active=false;frames=0;if(out)fclose(out);out=nullptr;owner=nullptr;}}
void reset(command_list* c){std::lock_guard lock(mu);lists.erase(c);}
void bind(command_list* c,pipeline_stage stages,pipeline p){
 if(!supported(c->get_device()))return;
 std::lock_guard lock(mu);auto& l=lists[c];
 auto bits=uint32_t(stages);
 if(bits&uint32_t(pipeline_stage::pixel_shader))l.graphics=p.handle;
 if(bits&uint32_t(pipeline_stage::compute_shader))l.compute=p.handle;
 // A combined DX12 PSO can be bound using an aggregate stage mask.
 auto i=pipelines.find(c->get_device());
 if(i!=pipelines.end()){auto f=i->second.find(p.handle);if(f!=i->second.end()&&c->get_device()->get_api()==device_api::d3d12){
  if(f->second.ps)l.graphics=p.handle;if(f->second.cs)l.compute=p.handle;
 }}
}
void targets(command_list* c,uint32_t n,const resource_view* r,resource_view d){
 if(!supported(c->get_device()))return;std::lock_guard lock(mu);auto& l=lists[c];l.rt=n&&r?r[0].handle:0;l.ds=d.handle;
}
void viewport_bind(command_list* c,uint32_t first,uint32_t n,const viewport* v){
 if(!supported(c->get_device())||first||!n||!v)return;std::lock_guard lock(mu);auto& l=lists[c];l.w=v[0].width;l.h=v[0].height;
}
void table_bind(command_list* c,shader_stage,pipeline_layout layout,uint32_t first,uint32_t n,const descriptor_table* t,uint32_t,const uint32_t*){
 if(!active.load(std::memory_order_relaxed)||!supported(c->get_device()))return;std::lock_guard lock(mu);auto& l=lists[c];l.layout=layout.handle;l.table=n&&t?t[0].handle:0;l.tables=n;
}
void record(command_list* c,char kind,uint32_t x,uint32_t y,uint32_t z){
 if(!active.load(std::memory_order_relaxed))return;
 std::lock_guard lock(mu);if(!out||c->get_device()!=owner||records>=maxrecords)return;
 auto it=lists.find(c);if(it==lists.end())return;auto& l=it->second;bool compute=kind=='C';uint64_t p=compute?l.compute:l.graphics;
 auto i=pipelines.find(owner);PSO v{};if(i!=pipelines.end()){auto f=i->second.find(p);if(f!=i->second.end())v=f->second;}
 const bool full=compute||(x<=6&&y<=1);uint64_t k=p*1099511628211ull^l.rt;k=k*1099511628211ull^l.ds;k=k*1099511628211ull^uint64_t(std::max(l.w,0.f));k=k*1099511628211ull^uint64_t(std::max(l.h,0.f));
 if(seen[k]++>=(full?4u:1u)||(!full&&geometry>=maxgeometry)){++suppressed;return;}
 if(!full)++geometry;++records;
 fprintf(out,"%u %c list=%p pso=%llx VS=%08X PS=%08X CS=%08X dim=%ux%ux%u viewport=%.0fx%.0f rt=%llx ds=%llx root=%llx table=%llx tables=%u\n",records,kind,c,(unsigned long long)p,v.vs,v.ps,v.cs,x,y,z,l.w,l.h,(unsigned long long)l.rt,(unsigned long long)l.ds,(unsigned long long)(l.layout?l.layout:v.layout),(unsigned long long)l.table,l.tables);
}
bool draw(command_list* c,uint32_t x,uint32_t y,uint32_t,uint32_t){record(c,'P',x,y,1);return false;}
bool indexed(command_list* c,uint32_t x,uint32_t y,uint32_t,int32_t,uint32_t){record(c,'P',x,y,1);return false;}
bool dispatch(command_list* c,uint32_t x,uint32_t y,uint32_t z){record(c,'C',x,y,z);return false;}
bool indirect(command_list* c,indirect_command type,resource,uint64_t,uint32_t n,uint32_t){record(c,type==indirect_command::dispatch?'C':'I',n,1,1);return false;}
void finish(){
 for(auto& [k,v]:cache){if(written.count(k))continue;std::ofstream f(std::filesystem::path(dir)/"shaders"/v.name,std::ios::binary);f.write(reinterpret_cast<const char*>(v.data.data()),v.data.size());f.close();if(f)written.insert(k);}
 fprintf(out,"cache=%zu bytes=%zu dropped=%zu written=%zu\n",cache.size(),bytes,dropped,written.size());fclose(out);out=nullptr;owner=nullptr;active=false;log("[LondonProbe] Capture written");
}
void present(effect_runtime* r){
 if(!supported(r->get_device()))return;
 DWORD fg=0;GetWindowThreadProcessId(GetForegroundWindow(),&fg);bool down=fg==GetCurrentProcessId()&&(GetAsyncKeyState(VK_CONTROL)&0x8000)&&(GetAsyncKeyState(VK_F6)&0x8000);
 std::lock_guard lock(mu);bool pressed=down&&!keydown;keydown=down;
 if(out){if(r->get_device()!=owner)return;fprintf(out,"PRESENT records=%u suppressed=%u\n",records,suppressed);if(--frames==0){finish();return;}records=geometry=suppressed=0;seen.clear();return;}
 if(!pressed)return;
 char file[MAX_PATH];sprintf_s(file,"%s\\capture_%lu_%llu_%u.txt",dir.c_str(),GetCurrentProcessId(),GetTickCount64(),serial++);
 fopen_s(&out,file,"w");if(!out)return;owner=r->get_device();frames=3;records=geometry=suppressed=0;seen.clear();fprintf(out,"London Probe v0.1.0 backend=%s CRC32; recorded command order, not execution order\n",owner->get_api()==device_api::d3d12?"D3D12":"D3D11");active=true;log("[LondonProbe] Capturing");
}
}
extern "C" __declspec(dllexport) const char* NAME="London Probe | Legion Enhanced";
extern "C" __declspec(dllexport) const char* DESCRIPTION="Ctrl+F6: bounded DX11/DX12 pipeline capture.";
BOOL APIENTRY DllMain(HMODULE m,DWORD reason,LPVOID){
 if(reason==DLL_PROCESS_ATTACH){
  if(!reshade::register_addon(m))return FALSE;
  char path[MAX_PATH]{};GetModuleFileNameA(m,path,MAX_PATH);dir=path;auto slash=dir.find_last_of('\\');if(slash==std::string::npos){reshade::unregister_addon(m);return FALSE;}dir.resize(slash);dir+="\\LondonShaderDumps";CreateDirectoryA(dir.c_str(),nullptr);CreateDirectoryA((dir+"\\shaders").c_str(),nullptr);
  reshade::register_event<reshade::addon_event::init_pipeline>(init);
  reshade::register_event<reshade::addon_event::destroy_pipeline>(destroy);
  reshade::register_event<reshade::addon_event::destroy_device>(destroy_device);
  reshade::register_event<reshade::addon_event::destroy_command_list>(reset);
  reshade::register_event<reshade::addon_event::reset_command_list>(reset);
  reshade::register_event<reshade::addon_event::bind_pipeline>(bind);
  reshade::register_event<reshade::addon_event::bind_render_targets_and_depth_stencil>(targets);
  reshade::register_event<reshade::addon_event::bind_viewports>(viewport_bind);
  reshade::register_event<reshade::addon_event::bind_descriptor_tables>(table_bind);
  reshade::register_event<reshade::addon_event::draw>(draw);
  reshade::register_event<reshade::addon_event::draw_indexed>(indexed);
  reshade::register_event<reshade::addon_event::dispatch>(dispatch);
  reshade::register_event<reshade::addon_event::draw_or_dispatch_indirect>(indirect);
  reshade::register_event<reshade::addon_event::reshade_present>(present);
 }else if(reason==DLL_PROCESS_DETACH){active=false;if(out)fclose(out);out=nullptr;reshade::unregister_addon(m);}
 return TRUE;
}
