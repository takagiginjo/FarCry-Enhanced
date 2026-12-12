// FarCry VectorMB companion: D3D11 pass, ABI v1. No ReShade or NGX dependency.
// Called synchronously after Luma's original full-screen resolve, within its scoped state guard.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <new>
#include <cmath>
#include "VectorMBBytecode.h"
using Microsoft::WRL::ComPtr;
namespace {
struct State {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11Texture2D> scratch;
    ComPtr<ID3D11ShaderResourceView> color;
    ComPtr<ID3D11PixelShader> shader;
    ComPtr<ID3D11Buffer> constants;
    UINT width=0,height=0;
    DXGI_FORMAT format=DXGI_FORMAT_UNKNOWN;
};
bool Single(const D3D11_TEXTURE2D_DESC& d) {
    return d.ArraySize==1 && d.MipLevels==1 && d.SampleDesc.Count==1;
}
bool ColorFormat(DXGI_FORMAT resource, DXGI_FORMAT view) {
    if(view==DXGI_FORMAT_R8G8B8A8_UNORM)
        return resource==view || resource==DXGI_FORMAT_R8G8B8A8_TYPELESS;
    if(view==DXGI_FORMAT_R16G16B16A16_FLOAT)
        return resource==view || resource==DXGI_FORMAT_R16G16B16A16_TYPELESS;
    return false;
}
HRESULT Prepare(State& s, ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& desc, DXGI_FORMAT fmt) {
    if(s.device.Get()!=dev) return E_INVALIDARG;
    if(!s.shader) {
        HRESULT hr=dev->CreatePixelShader(g_VectorMB,sizeof(g_VectorMB),nullptr,s.shader.GetAddressOf());
        if(FAILED(hr)) return hr;
    }
    if(!s.constants) {
        D3D11_BUFFER_DESC bd{}; bd.ByteWidth=32; bd.Usage=D3D11_USAGE_DEFAULT;
        bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        HRESULT hr=dev->CreateBuffer(&bd,nullptr,s.constants.GetAddressOf());
        if(FAILED(hr)) return hr;
    }
    if(s.color && s.width==desc.Width && s.height==desc.Height && s.format==fmt) return S_OK;
    D3D11_TEXTURE2D_DESC td{}; td.Width=desc.Width; td.Height=desc.Height;
    td.MipLevels=td.ArraySize=td.SampleDesc.Count=1; td.Format=fmt;
    td.Usage=D3D11_USAGE_DEFAULT; td.BindFlags=D3D11_BIND_SHADER_RESOURCE;
    ComPtr<ID3D11Texture2D> scratch; ComPtr<ID3D11ShaderResourceView> view;
    HRESULT hr=dev->CreateTexture2D(&td,nullptr,scratch.GetAddressOf()); if(FAILED(hr)) return hr;
    hr=dev->CreateShaderResourceView(scratch.Get(),nullptr,view.GetAddressOf()); if(FAILED(hr)) return hr;
    s.scratch=scratch; s.color=view; s.width=desc.Width; s.height=desc.Height; s.format=fmt;
    return S_OK;
}
}
extern "C" __declspec(dllexport) UINT WINAPI DuniaBlur_Version() { return 1; }
extern "C" __declspec(dllexport) void WINAPI DuniaBlur_Destroy(void* p) { delete static_cast<State*>(p); }
extern "C" __declspec(dllexport) HRESULT WINAPI DuniaBlur_Draw(void** state,
    ID3D11DeviceContext* ctx, ID3D11RenderTargetView* target, ID3D11Texture2D* motion,
    ID3D11Texture2D* depth, float shutter, float sx, float sy, UINT mode) {
    if(!state||!ctx||!target||!motion||!depth||!std::isfinite(shutter)||!std::isfinite(sx)||!std::isfinite(sy))
        return E_INVALIDARG;
    if(ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE || (mode!=1 && mode!=2) || (mode==1 && shutter<=0))
        return S_FALSE;
    ComPtr<ID3D11Device> dev; ctx->GetDevice(dev.GetAddressOf()); if(!dev) return E_FAIL;
    ComPtr<ID3D11Resource> res; target->GetResource(res.GetAddressOf());
    ComPtr<ID3D11Texture2D> output;
    if(!res || FAILED(res.As(&output))) return S_FALSE;
    D3D11_TEXTURE2D_DESC td{},md{},dd{}; output->GetDesc(&td); motion->GetDesc(&md); depth->GetDesc(&dd);
    D3D11_RENDER_TARGET_VIEW_DESC tv{}; target->GetDesc(&tv);
    if(!Single(td)||!Single(md)||!Single(dd)||tv.ViewDimension!=D3D11_RTV_DIMENSION_TEXTURE2D||
       tv.Texture2D.MipSlice!=0||!ColorFormat(td.Format,tv.Format)||md.Width!=dd.Width||md.Height!=dd.Height||
       !md.Width||!md.Height||md.Format!=DXGI_FORMAT_R16G16_FLOAT||dd.Format!=DXGI_FORMAT_R32_FLOAT)
        return S_FALSE;
    ComPtr<ID3D11Device> mvDev,dDev,oDev;
    motion->GetDevice(mvDev.GetAddressOf()); depth->GetDevice(dDev.GetAddressOf()); output->GetDevice(oDev.GetAddressOf());
    if(mvDev.Get()!=dev.Get()||dDev.Get()!=dev.Get()||oDev.Get()!=dev.Get()) return E_INVALIDARG;
    if(!*state) {
        State* fresh=new(std::nothrow) State; if(!fresh) return E_OUTOFMEMORY;
        fresh->device=dev; *state=fresh;
    }
    auto& s=*static_cast<State*>(*state);
    HRESULT hr=Prepare(s,dev.Get(),td,tv.Format); if(FAILED(hr)) return hr;
    ComPtr<ID3D11ShaderResourceView> mv,dp;
    hr=dev->CreateShaderResourceView(motion,nullptr,mv.GetAddressOf()); if(FAILED(hr)) return hr;
    hr=dev->CreateShaderResourceView(depth,nullptr,dp.GetAddressOf()); if(FAILED(hr)) return hr;
    const float constants[8]={float(td.Width),float(td.Height),shutter,float(mode),sx,sy,0.035f,64.f};
    ctx->UpdateSubresource(s.constants.Get(),0,nullptr,constants,0,0);
    // Original resolve has finished. Copy to a separate texture before sampling;
    // never read and write the same RTV. The host restores ALL original game state.
    ID3D11ShaderResourceView* nulls[3]={};
    ctx->PSSetShaderResources(0,3,nulls);
    ctx->OMSetRenderTargets(0,nullptr,nullptr);
    ctx->CopyResource(s.scratch.Get(),output.Get());
    ID3D11ShaderResourceView* views[]={s.color.Get(),mv.Get(),dp.Get()};
    ID3D11Buffer* cb=s.constants.Get();
    ctx->PSSetShaderResources(0,3,views);
    ctx->PSSetConstantBuffers(0,1,&cb);
    ctx->PSSetShader(s.shader.Get(),nullptr,0);
    ctx->OMSetRenderTargets(1,&target,nullptr);
    // Fullscreen VS, viewport, topology, raster and blend state from the just-completed Luma resolve.
    ctx->Draw(4,0);
    ctx->PSSetShaderResources(0,3,nulls);
    return S_OK;
}
