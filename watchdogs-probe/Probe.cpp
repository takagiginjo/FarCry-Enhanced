// Disrupt Probe, adapted from Gabarsolon/dlss-addons (MIT).
// Original copyright (c) 2026 Gabarsolon; see LICENSE.
// Upstream commit d48a7918f9a3e85ec74d7c8c20d9b568a8fb7202
// Metadata and optional bounded constant buffer snapshots only. Never replaces a game pass.
// Ctrl+F6 records 3 frames: fullscreen draws and dispatches with shaders, textures and
// constant buffers, plus one geometry draw per render target set.
// Output: wdprobe\ next to the add-on.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <reshade.hpp>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <d3d11.h>
#include <cstdio>
#include <cstdint>
#include <mutex>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>

using namespace reshade::api;

namespace {

std::mutex g_mutex;
std::unordered_map<uint64_t, uint32_t> g_shader_hash;
std::string g_dir;
FILE *g_log = nullptr;
int g_frames_left = 0;
std::atomic<bool> g_active{false};
bool g_capture_constants=false;
uint32_t g_records=0;
size_t g_cached_bytes=0,g_dropped=0;
struct Cached {std::string name;std::vector<uint8_t> bytes;};
std::unordered_map<uint64_t,Cached> g_cache;
std::unordered_set<uint64_t> g_written;
constexpr size_t max_cache=128ull*1024*1024;
constexpr uint32_t max_records=2000;
constexpr uint32_t max_geometry=96;
uint32_t g_geometry=0,g_suppressed=0;
std::unordered_map<uint64_t,unsigned> g_seen_fullscreen;
int g_capture_index = 0;
bool g_key_down = false;
uint32_t g_event = 0;

struct PendingBuffer { ID3D11Buffer *staging; UINT size; uint32_t event; char stage; UINT slot; };
std::vector<PendingBuffer> g_pending;
std::unordered_set<uint64_t> g_seen_geometry;
std::unordered_set<std::string> g_seen_offsets;

uint32_t crc32(const void *data, size_t size)
{
    const auto *p=static_cast<const uint8_t*>(data); uint32_t h=~0u;
    while(size--){h^=*p++;for(int k=0;k<8;++k)h=(h>>1)^((0u-(h&1u))&0xedb88320u);}
    return ~h;
}
void dump_cache()
{
    size_t written=0,failed=0;
    for(const auto &pair:g_cache){
        if(g_written.count(pair.first))continue;
        std::ofstream out(std::filesystem::path(g_dir)/"shaders"/pair.second.name,std::ios::binary);
        out.write(reinterpret_cast<const char*>(pair.second.bytes.data()),pair.second.bytes.size());out.close();
        if(out){g_written.insert(pair.first);++written;}else ++failed;
    }
    fprintf(g_log,"CACHE new=%zu total=%zu bytes=%zu dropped=%zu failed=%zu\n",written,g_cache.size(),g_cached_bytes,g_dropped,failed);
}
void on_init_pipeline(device *dev, pipeline_layout,uint32_t count, const pipeline_subobject *subobjects, pipeline handle)
{
	if(dev->get_api()!=device_api::d3d11)return;
	for (uint32_t i = 0; i < count; ++i)
	{
		const char *prefix = nullptr;
		switch (subobjects[i].type)
		{
		case pipeline_subobject_type::vertex_shader: prefix = "vs"; break;
		case pipeline_subobject_type::pixel_shader: prefix = "ps"; break;
		case pipeline_subobject_type::compute_shader: prefix = "cs"; break;
		case pipeline_subobject_type::geometry_shader: prefix = "gs"; break;
		case pipeline_subobject_type::hull_shader: prefix = "hs"; break;
		case pipeline_subobject_type::domain_shader: prefix = "ds"; break;
		default: continue;
		}

		const auto *desc = static_cast<const shader_desc *>(subobjects[i].data);
		if (desc == nullptr || desc->code == nullptr || desc->code_size == 0)
			continue;

		const uint32_t hash = crc32(desc->code, desc->code_size);
		const std::lock_guard<std::mutex> lock(g_mutex);
		g_shader_hash[handle.handle] = hash;

		const uint64_t key=(uint64_t(subobjects[i].type)<<32)|hash;
        if(g_cache.count(key))continue;
        if(g_cache.size()>=16000||desc->code_size>max_cache-g_cached_bytes){++g_dropped;continue;}
        try{
            char name[64];snprintf(name,sizeof(name),"%s_%08X.dxbc",prefix,hash);
            Cached entry;entry.name=name;
            auto *bytes=static_cast<const uint8_t*>(desc->code);
            entry.bytes.assign(bytes,bytes+desc->code_size);
            g_cache.emplace(key,std::move(entry));g_cached_bytes+=desc->code_size;
        }catch(...){++g_dropped;}
	}
}

uint32_t hash_of(ID3D11DeviceChild *shader)
{
	const auto it = g_shader_hash.find(reinterpret_cast<uint64_t>(shader));
	return it != g_shader_hash.end() ? it->second : 0;
}

void log_view(const char *label, UINT slot, ID3D11View *view)
{
	ID3D11Resource *resource = nullptr;
	view->GetResource(&resource);
	if (resource == nullptr)
		return;

	D3D11_RESOURCE_DIMENSION dimension;
	resource->GetType(&dimension);
	if (dimension == D3D11_RESOURCE_DIMENSION_TEXTURE2D)
	{
		D3D11_TEXTURE2D_DESC d;
		static_cast<ID3D11Texture2D *>(resource)->GetDesc(&d);
		fprintf(g_log, "    %s%u res=%p %ux%u fmt=%d mips=%u array=%u samples=%u\n",
			label, slot, resource, d.Width, d.Height, static_cast<int>(d.Format), d.MipLevels, d.ArraySize, d.SampleDesc.Count);
	}
	else
	{
		fprintf(g_log, "    %s%u res=%p dimension=%d\n", label, slot, resource, static_cast<int>(dimension));
	}
	resource->Release();
}

void queue_constant_buffers(ID3D11DeviceContext *ctx, char stage, bool snapshot=false)
{
	ID3D11Buffer *buffers[8] = {};
	if (stage == 'v') ctx->VSGetConstantBuffers(0, 8, buffers);
	else if (stage == 'p') ctx->PSGetConstantBuffers(0, 8, buffers);
	else ctx->CSGetConstantBuffers(0, 8, buffers);

	ID3D11Device *dev = nullptr;
	ctx->GetDevice(&dev);

	for (UINT slot = 0; slot < 8; ++slot)
	{
		if (buffers[slot] == nullptr)
			continue;

		D3D11_BUFFER_DESC desc;
		buffers[slot]->GetDesc(&desc);
		D3D11_BUFFER_DESC staging_desc = {};
		staging_desc.ByteWidth = desc.ByteWidth;
		staging_desc.Usage = D3D11_USAGE_STAGING;
		staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

		ID3D11Buffer *staging = nullptr;
		if (snapshot && g_capture_constants && g_pending.size()<192 && desc.ByteWidth <= 4096 && SUCCEEDED(dev->CreateBuffer(&staging_desc, nullptr, &staging)))
		{
			ctx->CopyResource(staging, buffers[slot]);
			g_pending.push_back({ staging, desc.ByteWidth, g_event, stage, slot });
		}
		fprintf(g_log, "    %ccb%u res=%p size=%u\n", stage, slot, buffers[slot], desc.ByteWidth);
		buffers[slot]->Release();
	}
	dev->Release();
}

void record_graphics(command_list *cmd_list, uint32_t vertices, uint32_t instances)
{
    if(!g_active.load(std::memory_order_relaxed)||cmd_list->get_device()->get_api()!=device_api::d3d11)return;
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_frames_left == 0 || g_log == nullptr)
		return;
	++g_event;

	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
	if(!ctx||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE||g_records>=max_records)return;
	const bool fullscreen = vertices <= 6 && instances <= 1;

	ID3D11RenderTargetView *rtvs[8] = {};
	ID3D11DepthStencilView *dsv = nullptr;
	ctx->OMGetRenderTargets(8, rtvs, &dsv);

	uint64_t key = reinterpret_cast<uint64_t>(dsv);
	for (ID3D11RenderTargetView *rtv : rtvs)
		key = key * 1099511628211ull ^ reinterpret_cast<uint64_t>(rtv);

	{
		D3D11_VIEWPORT v[8] = {}; UINT n = 8;
		ctx->RSGetViewports(&n, v);
		if (n != 0 && v[0].Width >= 1280 && g_seen_offsets.insert(std::to_string(v[0].TopLeftX) + " " + std::to_string(v[0].TopLeftY) + " " + std::to_string(v[0].Width)).second)
			fprintf(g_log, "VIEWPORT event=%u topleft=%.4f,%.4f size=%.4fx%.4f\n", g_event, v[0].TopLeftX, v[0].TopLeftY, v[0].Width, v[0].Height);
	}

	// one geometry draw per render target set and pixel shader
	ID3D11PixelShader *key_ps = nullptr;
	ctx->PSGetShader(&key_ps, nullptr, nullptr);
	const uint32_t ph=hash_of(key_ps);
	key = key * 1099511628211ull ^ ph;
	if (key_ps != nullptr) key_ps->Release();
	ID3D11VertexShader* key_vs=nullptr;ctx->VSGetShader(&key_vs,nullptr,nullptr);
	key=key*1099511628211ull^hash_of(key_vs);if(key_vs)key_vs->Release();
	D3D11_VIEWPORT key_vp{};UINT key_n=1;ctx->RSGetViewports(&key_n,&key_vp);
	key=key*1099511628211ull^uint64_t(key_vp.Width);key=key*1099511628211ull^uint64_t(key_vp.Height);
	// Limit repeated tiny quads/lighting draws by shader + target + viewport.
	// Keep two occurrences so target ping-pong and late composites remain visible.
	const bool take=fullscreen?g_seen_fullscreen[key]++<2:(g_geometry<max_geometry&&g_seen_geometry.insert(key).second);
	if(!take)++g_suppressed;
	if (take)
	{
		++g_records;if(!fullscreen)++g_geometry;
		ID3D11VertexShader *vs = nullptr;
		ID3D11PixelShader *ps = nullptr;
		ctx->VSGetShader(&vs, nullptr, nullptr);
		ctx->PSGetShader(&ps, nullptr, nullptr);
		D3D11_VIEWPORT vp = {};
		UINT vp_count = 1;
		ctx->RSGetViewports(&vp_count, &vp);

		fprintf(g_log, "[%u] %s ctx=%p vertices=%u instances=%u vs=%08x ps=%08x viewport=%gx%g\n",
			g_event, fullscreen ? "FULLSCREEN" : "GEOMETRY", ctx, vertices, instances,
			hash_of(vs), hash_of(ps), vp.Width, vp.Height);

		for (UINT i = 0; i < 8; ++i)
			if (rtvs[i] != nullptr)
				log_view("rt", i, rtvs[i]);
		if (dsv != nullptr)
			log_view("depth", 0, dsv);

		ID3D11ShaderResourceView *srvs[24] = {};
		ctx->PSGetShaderResources(0, 24, srvs);
		for (UINT i = 0; i < 24; ++i)
		{
			if (srvs[i] == nullptr)
				continue;
			if (fullscreen)
				log_view("t", i, srvs[i]);
			srvs[i]->Release();
		}

		// Reserve expensive readbacks for post-processing and known motion/resolve variants.
		const bool important=fullscreen&&!dsv&&(vp.Width>=960||ph==0x8032AD49||ph==0xE29C3783||ph==0xF107EB20||ph==0x76CA3073||ph==0x11DB178B||ph==0xFD0F3B06||ph==0x2EA81216||ph==0x6E94A097);
		queue_constant_buffers(ctx, 'v',important);
		if (fullscreen) queue_constant_buffers(ctx, 'p',important);

		if (vs != nullptr) vs->Release();
		if (ps != nullptr) ps->Release();
	}

	for (ID3D11RenderTargetView *rtv : rtvs)
		if (rtv != nullptr)
			rtv->Release();
	if (dsv != nullptr)
		dsv->Release();
}

bool on_draw(command_list *cmd_list, uint32_t vertices, uint32_t instances, uint32_t, uint32_t)
{
	record_graphics(cmd_list, vertices, instances);
	return false;
}

bool on_draw_indexed(command_list *cmd_list, uint32_t indices, uint32_t instances, uint32_t, int32_t, uint32_t)
{
	record_graphics(cmd_list, indices, instances);
	return false;
}

bool on_dispatch(command_list *cmd_list, uint32_t x, uint32_t y, uint32_t z)
{
    if(!g_active.load(std::memory_order_relaxed)||cmd_list->get_device()->get_api()!=device_api::d3d11)return false;
	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_frames_left == 0 || g_log == nullptr)
		return false;
	++g_event;

	auto *ctx = reinterpret_cast<ID3D11DeviceContext *>(cmd_list->get_native());
	if(!ctx||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE||g_records>=max_records)return false;
	++g_records;
	ID3D11ComputeShader *cs = nullptr;
	ctx->CSGetShader(&cs, nullptr, nullptr);
	fprintf(g_log, "[%u] DISPATCH ctx=%p groups=%ux%ux%u cs=%08x\n", g_event, ctx, x, y, z, hash_of(cs));
	if (cs != nullptr)
		cs->Release();

	ID3D11ShaderResourceView *srvs[24] = {};
	ctx->CSGetShaderResources(0, 24, srvs);
	for (UINT i = 0; i < 24; ++i)
		if (srvs[i] != nullptr)
		{
			log_view("t", i, srvs[i]);
			srvs[i]->Release();
		}

	ID3D11UnorderedAccessView *uavs[8] = {};
	ctx->CSGetUnorderedAccessViews(0, 8, uavs);
	for (UINT i = 0; i < 8; ++i)
		if (uavs[i] != nullptr)
		{
			log_view("u", i, uavs[i]);
			uavs[i]->Release();
		}

	queue_constant_buffers(ctx, 'c');
	return false;
}

void flush_buffers(ID3D11DeviceContext *immediate)
{
	for (const PendingBuffer &pending : g_pending)
	{
		D3D11_MAPPED_SUBRESOURCE mapped;
		if (SUCCEEDED(immediate->Map(pending.staging, 0, D3D11_MAP_READ, 0, &mapped)))
		{
			const float *values = static_cast<const float *>(mapped.pData);
			fprintf(g_log, "CB event=%u stage=%c slot=%u\n", pending.event, pending.stage, pending.slot);
			for (UINT i = 0; i + 4 <= pending.size / 4; i += 4)
				fprintf(g_log, "  c%u %.9g %.9g %.9g %.9g\n", i / 4, values[i], values[i + 1], values[i + 2], values[i + 3]);
			immediate->Unmap(pending.staging, 0);
		}
		pending.staging->Release();
	}
	g_pending.clear();
}

void on_present(effect_runtime *runtime)
{
	if(runtime->get_device()->get_api()!=device_api::d3d11)return;
    DWORD fg=0;GetWindowThreadProcessId(GetForegroundWindow(),&fg);
    const bool down = fg==GetCurrentProcessId() && (GetAsyncKeyState(VK_CONTROL)&0x8000) && (GetAsyncKeyState(VK_F6)&0x8000);
	const bool pressed = down && !g_key_down;
	g_key_down = down;

	const std::lock_guard<std::mutex> lock(g_mutex);
	if (g_frames_left > 0)
	{
		if (--g_frames_left > 0)
		{
			fprintf(g_log, "=== PRESENT records=%u suppressed=%u ===\n",g_records,g_suppressed);g_records=0;g_geometry=0;g_suppressed=0;g_seen_fullscreen.clear();
			g_seen_geometry.clear();
			g_seen_offsets.clear();
			return;
		}

		auto *dev = reinterpret_cast<ID3D11Device *>(runtime->get_device()->get_native());
		ID3D11DeviceContext *immediate = nullptr;
		dev->GetImmediateContext(&immediate);
		flush_buffers(immediate);
		immediate->Release();
		g_active.store(false,std::memory_order_relaxed);
        fprintf(g_log,"END records=%u suppressed=%u\n",g_records,g_suppressed);dump_cache();
		fclose(g_log);
		g_log = nullptr;
		reshade::log::message(reshade::log::level::info, "wdprobe: capture written");
	}
	else if (pressed)
	{
		char path[MAX_PATH];
		snprintf(path, sizeof(path), "%s\\capture_%lu_%llu_%02d.txt", g_dir.c_str(),GetCurrentProcessId(),GetTickCount64(),g_capture_index++);
		g_log = fopen(path, "w");
		if (g_log == nullptr)
			return;
		g_capture_constants=(GetAsyncKeyState(VK_SHIFT)&0x8000)!=0;
        fprintf(g_log,"Disrupt Probe v0.1.1 CRC32; constants=%d; max records/frame=%u\n",g_capture_constants,max_records);
        g_records=0;g_geometry=0;g_suppressed=0;g_seen_fullscreen.clear();g_frames_left = 3;g_active.store(true,std::memory_order_relaxed);
        reshade::log::message(reshade::log::level::info,"[DisruptProbe] Capture started");
		g_event = 0;
		g_seen_geometry.clear();
			g_seen_offsets.clear();
	}
}

void on_destroy_pipeline(device *, pipeline handle)
{
	const std::lock_guard<std::mutex> lock(g_mutex);
	g_shader_hash.erase(handle.handle);
}

}

extern "C" __declspec(dllexport) const char *NAME = "Disrupt Probe | Watch Dogs Enhanced";
extern "C" __declspec(dllexport) const char *DESCRIPTION = "Ctrl+F6 capture; Ctrl+Shift+F6 with bounded constant snapshots.";

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID)
{
	if (reason == DLL_PROCESS_ATTACH)
	{
		if (!reshade::register_addon(module))
			return FALSE;

		char path[MAX_PATH];
		GetModuleFileNameA(module, path, MAX_PATH);
		g_dir = path;
		g_dir.resize(g_dir.find_last_of('\\'));
		g_dir += "\\DisruptShaderDumps";
		CreateDirectoryA(g_dir.c_str(), nullptr);
		CreateDirectoryA((g_dir + "\\shaders").c_str(), nullptr);

		reshade::register_event<reshade::addon_event::init_pipeline>(on_init_pipeline);
		reshade::register_event<reshade::addon_event::destroy_pipeline>(on_destroy_pipeline);
		reshade::register_event<reshade::addon_event::draw>(on_draw);
		reshade::register_event<reshade::addon_event::draw_indexed>(on_draw_indexed);
		reshade::register_event<reshade::addon_event::dispatch>(on_dispatch);
		reshade::register_event<reshade::addon_event::reshade_present>(on_present);
	}
	else if (reason == DLL_PROCESS_DETACH)
	{
        for(auto &pending:g_pending)pending.staging->Release();g_pending.clear();
        if(g_log){fclose(g_log);g_log=nullptr;}
		reshade::unregister_addon(module);
	}
	return TRUE;
}
