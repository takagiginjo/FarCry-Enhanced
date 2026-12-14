# Patch the pinned MIT upstream tree, leaving original copyright/license intact.
from pathlib import Path
import sys
root=Path(sys.argv[1])
src=root/'src'
here=Path(__file__).resolve().parent
def change(file,a,b,expected=1):
    p=src/file
    s=p.read_text(encoding='utf-8-sig')
    if s.count(a)!=expected: raise RuntimeError(f'{file}: expected {expected} anchors, found {s.count(a)}: {a[:80]}')
    p.write_text(s.replace(a,b),encoding='utf-8')
change('settings.cpp','%sdlaa.ini','%sKyrat.ini')
change('log.cpp','%sdlaa.log','%sKyrat.log')
change('settings.cpp','read_in_range("sharpness", 0, 10, 5)','read_in_range("sharpness", 0, 10, 0)')
change('settings.cpp','settings.generated_frames = read_in_range("framegen", 0, 2, 0);','settings.generated_frames = 0;')
change('context_state.cpp','    if (drawing) context->ClearState();','    // No wholesale context clear; preserve the manually captured state.',2)
change('context_state.h','ID3D11Buffer* constants[CONSTANTS] = {};','ID3D11Buffer* constants[CONSTANTS] = {};\n    UINT cb_first[CONSTANTS] = {}, cb_count[CONSTANTS] = {};')
change('context_state.cpp','context->CSGetConstantBuffers(0, CONSTANTS, constants);','context->CSGetConstantBuffers1(0, CONSTANTS, constants, cb_first, cb_count);')
change('context_state.cpp','context->CSSetConstantBuffers(0, CONSTANTS, constants);','context->CSSetConstantBuffers1(0, CONSTANTS, constants, cb_first, cb_count);')
# Never apply a pending upscale at Present (HUD may be rendered); reset if no safe transition occurred.
change('scene_finder.cpp','    run_dlss_if_enlarged();\n    window_size = new_window_size;','    window_size = new_window_size;')
change('scene_finder.cpp','if (!window_size.is_empty() && (use_dlss || settings.mode != Mode::DLSS))','if (!window_size.is_empty())')
change('upscaler.cpp','#include "shaders.h"','#include "shaders.h"\n#include "KyratControls.h"')
change('shaders.h','    float unused[2] = {};','    float unused[2] = {};\n    float post[4] = {}, grade[4] = {};')
change('shaders.h','    float2 unused;','    float2 unused;\n    float4 post, grade;')
change('shaders.h','// ---- Finish: sharpens what DLSS made ----', (here/'PostCommon.hlsli').read_text()+'\nTexture2D<float2> post_motion : register(t2);\nTexture2D<float> post_depth : register(t3);\nSamplerState post_sampler : register(s0);\n// ---- Finish: sharpens what DLSS made ----')
change('shaders.h','    float3 color = read_squeezed(pixel, 0);','    if(any(pixel>=uint2(output_size)))return;\n    float3 color = read_squeezed(pixel, 0);')
change('shaders.h','        color_output[pixel] = float4(saturate(color), 1);','        color=KyratPost(first_input,post_motion,post_depth,post_sampler,(float2(pixel)+.5)/output_size,output_size,1/render_size,post,grade,color);\n        color_output[pixel] = float4(saturate(color), 1);')
change('shaders.h','    color_output[pixel] = float4(saturate(first_input[pixel].rgb), 1);','    uint w,h;first_input.GetDimensions(w,h);if(any(pixel>=uint2(w,h)))return;\n    color_output[pixel] = float4(saturate(first_input[pixel].rgb), 1);')
change('upscaler.cpp','    ComPtr<ID3D11Buffer> constants;','    ComPtr<ID3D11Buffer> constants;\n    ComPtr<ID3D11SamplerState> post_sampler;')
change('upscaler.cpp','    const D3D11_BUFFER_DESC buffer = { sizeof(ShaderConstants)', '    D3D11_SAMPLER_DESC samp = {};samp.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;samp.AddressU=samp.AddressV=samp.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;samp.ComparisonFunc=D3D11_COMPARISON_NEVER;samp.MaxLOD=D3D11_FLOAT32_MAX;\n    if(FAILED(device->CreateSamplerState(&samp,&upscaler.post_sampler)))return false;\n    const D3D11_BUFFER_DESC buffer = { sizeof(ShaderConstants)')
change('upscaler.cpp','    clear_compute_textures(upscaler.context.Get());\n    run_shader(upscaler.finish_shader.Get(), &constants, { upscaler.dlss_output.input.Get(), upscaler.color.input.Get() },','    clear_compute_textures(upscaler.context.Get());\n    ShaderConstants finished=constants;\n    kyrat_params(finished.post,finished.grade,upscaler.had_game_motion,true);\n    ID3D11SamplerState* sampler=upscaler.post_sampler.Get();upscaler.context->CSSetSamplers(0,1,&sampler);\n    run_shader(upscaler.finish_shader.Get(), &finished, { upscaler.dlss_output.input.Get(), upscaler.color.input.Get(), upscaler.motion.input.Get(), upscaler.depth.input.Get() },')
change('upscaler.cpp','    if (!motion_target || mod_is_drawing || !upscaler_is_active()) return;','    if (!motion_target || mod_is_drawing || !upscaler_is_wanted()) return;')
change('upscaler.cpp','    if (texture.Width != upscaler.render_size.width || texture.Height != upscaler.render_size.height) return;','    if (!upscaler.render_size.is_empty() && (texture.Width != upscaler.render_size.width || texture.Height != upscaler.render_size.height)) return;')
# Disable upstream auxiliary sampler and shader hooks until ported via ReShade events.
(src/'KyratStubs.cpp').write_text('#include "ground_detail.h"\n#include "texture_detail.h"\nvoid ground_detail_set(ID3D11DeviceContext*,float){}\nvoid texture_detail_set(ID3D11DeviceContext*,int){}\n',encoding='utf-8')
