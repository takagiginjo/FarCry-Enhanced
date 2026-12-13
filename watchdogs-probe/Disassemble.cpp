// Offline DXBC disassembly. No game process access or modification.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <vector>
#include <iterator>
namespace fs=std::filesystem;
int wmain(int argc,wchar_t** argv){
    fs::path root=argc>1?fs::path(argv[1]):fs::path(L"DisruptShaderDumps");
    if(!fs::is_directory(root)){std::wcerr<<L"Missing capture folder: "<<root<<L"\n";return 1;}
    size_t ok=0,failed=0;
    for(auto& entry:fs::recursive_directory_iterator(root,fs::directory_options::skip_permission_denied)){
        if(!entry.is_regular_file()||entry.path().extension()!=L".dxbc")continue;
        try{
            std::ifstream in(entry.path(),std::ios::binary);
            std::vector<char> data((std::istreambuf_iterator<char>(in)),{});
            Microsoft::WRL::ComPtr<ID3DBlob> asm_blob;
            HRESULT hr=data.empty()?E_FAIL:D3DDisassemble(data.data(),data.size(),
                D3D_DISASM_ENABLE_INSTRUCTION_NUMBERING|D3D_DISASM_ENABLE_DEFAULT_VALUE_PRINTS,
                nullptr,asm_blob.GetAddressOf());
            if(FAILED(hr)||!asm_blob){std::wcerr<<L"Failed: "<<entry.path()<<L" HRESULT "<<std::hex<<hr<<std::dec<<L"\n";++failed;continue;}
            auto dest=entry.path();dest.replace_extension(L".asm");
            std::ofstream out(dest,std::ios::binary);
            size_t n=asm_blob->GetBufferSize();auto p=static_cast<const char*>(asm_blob->GetBufferPointer());
            if(n&&p[n-1]==0)--n;out.write(p,n);out.close();
            if(out)++ok;else ++failed;
        }catch(...){++failed;}
    }
    std::cout<<"Disassembled "<<ok<<" shaders; "<<failed<<" failures.\n";
    return failed||!ok?2:0;
}
