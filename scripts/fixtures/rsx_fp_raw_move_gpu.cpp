/* Register copies of a half-filled lane through the production decompiler. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include "rsx_fp_decompiler.h"
#include "rsx_fp_raw_move_programs.h"
using Microsoft::WRL::ComPtr;
static void checked(HRESULT hr,const char* what) {
    if(FAILED(hr)){fprintf(stderr,"%s: %08X\n",what,(unsigned)hr);exit(2);}
}
static ComPtr<ID3DBlob> compile(const std::string& text,const char* target) {
    ComPtr<ID3DBlob> code,error;
    HRESULT hr=D3DCompile(text.data(),text.size(),nullptr,nullptr,nullptr,"main",target,
                         0,0,&code,&error);
    if(FAILED(hr)&&error)fwrite(error->GetBufferPointer(),1,error->GetBufferSize(),stderr);
    checked(hr,"compile");return code;
}
static void swap_all(std::string& s,const std::string& from,const std::string& to) {
    auto at=s.find(from);if(at==s.npos){fprintf(stderr,"missing copy text\n");exit(2);}
    for(;at!=s.npos;at=s.find(from,at+to.size()))s.replace(at,from.size(),to);
}
/* TC0.x, .y are the halves and TC0.z the predicate of the program. The shader
 * returns the copied lane, its low half and the half read back. */
static std::string shader(unsigned mode,bool legacy) {
    const raw_move_program program=raw_move_build(mode);
    static char hlsl[65536];
    if(rsx_fp_decompile(program.code,sizeof program.code,0x40,hlsl,sizeof hlsl)!=(int)program.instructions)exit(2);
    std::string s=hlsl,entry="float4 main(PSInput input) : SV_TARGET";
    auto at=s.find(entry);if(at==s.npos)exit(2);
    s.replace(at,entry.size(),"uint4 main(PSInput input) : SV_TARGET");
    at=s.find('{',at);s.insert(at+1,"\n input.tc0=asfloat(test_bits);\n");
    const std::string tail="return (_o == _o) ? _o : (float4)0;";
    at=s.find(tail);if(at==s.npos)exit(2);
    char out[160];
    snprintf(out,sizeof out,"return uint4(rb[%u].%c, asuint(h[%u].%c), asuint(h[8].x), 0);",
             program.dst,program.lane,program.dst*2,program.view[0]);
    s.replace(at,tail.size(),out);
    if(legacy){                                             /* the text before the fix */
        char from[96],to[96];
        swap_all(s,std::string(" uint4 _b = rb[0].")+program.swz+";","");
        snprintf(from,sizeof from,"rb[%u].%c = _b.%c; r[%u].%c = asfloat(_b.%c);",
                 program.dst,program.lane,program.lane,program.dst,program.lane,program.lane);
        snprintf(to,sizeof to,"rb[%u].%c = asuint(r[%u].%c);",
                 program.dst,program.lane,program.dst,program.lane);
        swap_all(s,from,to);
    }
    return "cbuffer TestValues : register(b2) { uint4 test_bits; };\n"+s;
}
int main(int argc,char** argv) {
    bool hardware=false,legacy=false;
    for(int i=1;i<argc;++i){hardware|=!strcmp(argv[i],"--hardware");legacy|=!strcmp(argv[i],"--legacy-copy");}
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> ctx;D3D_FEATURE_LEVEL level;
    checked(D3D11CreateDevice(nullptr,hardware?D3D_DRIVER_TYPE_HARDWARE:D3D_DRIVER_TYPE_WARP,
        nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,&level,&ctx),"device");
    auto vs_code=compile("struct O { float4 p:SV_POSITION; }; O main(uint i:SV_VertexID) { O o; "
        "o.p=float4(i==2?3:-1,i==1?3:-1,0,1);return o;}","vs_5_0");
    ComPtr<ID3D11VertexShader> vs;checked(device->CreateVertexShader(vs_code->GetBufferPointer(),vs_code->GetBufferSize(),nullptr,&vs),"VS");
    D3D11_TEXTURE2D_DESC td={};td.Width=td.Height=1;td.MipLevels=td.ArraySize=1;
    td.Format=DXGI_FORMAT_R32G32B32A32_UINT;td.SampleDesc.Count=1;td.BindFlags=D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> rt,readback;checked(device->CreateTexture2D(&td,nullptr,&rt),"target");
    td.BindFlags=0;td.Usage=D3D11_USAGE_STAGING;td.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
    checked(device->CreateTexture2D(&td,nullptr,&readback),"readback");
    ComPtr<ID3D11RenderTargetView> rtv;checked(device->CreateRenderTargetView(rt.Get(),nullptr,&rtv),"RTV");
    D3D11_BUFFER_DESC bd={};bd.ByteWidth=16;bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
    ComPtr<ID3D11Buffer> values;checked(device->CreateBuffer(&bd,nullptr,&values),"values");
    D3D11_RASTERIZER_DESC rd={};rd.FillMode=D3D11_FILL_SOLID;rd.CullMode=D3D11_CULL_NONE;rd.DepthClipEnable=TRUE;
    ComPtr<ID3D11RasterizerState> raster;checked(device->CreateRasterizerState(&rd,&raster),"raster");
    D3D11_VIEWPORT vp={0,0,1,1,0,1};ctx->RSSetViewports(1,&vp);ctx->RSSetState(raster.Get());
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);ctx->VSSetShader(vs.Get(),nullptr,0);
    ID3D11RenderTargetView* target=rtv.Get();ctx->OMSetRenderTargets(1,&target,nullptr);
    ID3D11Buffer* cb=values.Get();ctx->PSSetConstantBuffers(2,1,&cb);
    const float cases[][3]={{.5f,.25f,1.f},{1.f,-2.f,1.f},{-.75f,1.5f,1.f},{0.f,1.f,1.f},
        {.5f,.25f,-1.f},{65504.f,0.000000059604644775390625f,1.f}};
    const u32 halves[][2]={{0x3800u,0x3400u},{0x3C00u,0xC000u},{0xBA00u,0x3E00u},{0u,0x3C00u},
        {0x3800u,0x3400u},{0x7BFFu,1u}};
    unsigned checks=0,failures=0;
    for(unsigned mode=0;mode<4;++mode){
        auto ps_code=compile(shader(mode,legacy),"ps_5_0");
        ComPtr<ID3D11PixelShader> ps;checked(device->CreatePixelShader(ps_code->GetBufferPointer(),ps_code->GetBufferSize(),nullptr,&ps),"PS");ctx->PSSetShader(ps.Get(),nullptr,0);
        for(unsigned i=0;i<sizeof cases/sizeof *cases;++i){
            float input[4]={cases[i][0],cases[i][1],cases[i][2],0};u32 low;memcpy(&low,input,4);
            ctx->UpdateSubresource(values.Get(),0,nullptr,input,0,0);
            ctx->Draw(3,0);ctx->CopyResource(readback.Get(),rt.Get());D3D11_MAPPED_SUBRESOURCE mapped;
            checked(ctx->Map(readback.Get(),0,D3D11_MAP_READ,0,&mapped),"map");u32 actual[4];memcpy(actual,mapped.pData,16);ctx->Unmap(readback.Get(),0);
            u32 lane=halves[i][0]|((mode==0||mode==3)?halves[i][1]<<16:0);
            u32 expected[4]={lane,low,low,0};
            bool ok=!memcmp(actual,expected,sizeof expected);++checks;if(!ok)++failures;
            printf("%s mode=%u case=%u expected=%08X/%08X actual=%08X/%08X/%08X\n",ok?"PASS":"FAIL",mode,i,lane,low,actual[0],actual[1],actual[2]);
        }
    }
    printf("checks=%u failures=%u\n",checks,failures);return failures?1:0;
}
