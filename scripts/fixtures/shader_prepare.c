/* Actual background preparation of loaded fragment programs with real FXC and
 * the real disk cache. Authored microcode only; no graphics device. */
#include <windows.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rsx_fp_decompiler.h"

static DWORD owner_thread;static volatile LONG worker_compiles,owner_compiles;
static HANDLE entered,release_worker;static volatile LONG hold;
static HRESULT authored_compile(LPCVOID source,SIZE_T bytes,LPCSTR name,const D3D_SHADER_MACRO* defines,
 ID3DInclude* include,LPCSTR entry,LPCSTR target,UINT flags1,UINT flags2,ID3DBlob** code,ID3DBlob** error)
{
 if(GetCurrentThreadId()==owner_thread)InterlockedIncrement(&owner_compiles);
 else{
  InterlockedIncrement(&worker_compiles);
  if(hold){SetEvent(entered);WaitForSingleObject(release_worker,10000);}
 }
 return D3DCompile(source,bytes,name,defines,include,entry,target,flags1,flags2,code,error);
}
#define D3DCompile authored_compile
#include "rsx_shader_prepare_backend.h"
#include "rsx_shader_bytecode_backend.h"
#undef D3DCompile

#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL prepare line=%d %s\n",__LINE__,#x);exit(1);}}while(0)
static u8 code[4096];
static void word(u8*p,u32 w){w=(w<<16)|(w>>16);p[0]=(u8)(w>>24);p[1]=(u8)(w>>16);p[2]=(u8)(w>>8);p[3]=(u8)w;}
static u32 program(unsigned instructions,int constant,int value)
{
 memset(code,0,sizeof code);u32 off=0;
 for(unsigned i=0;i<instructions;i++){
  word(code+off,0x01001E00u|(i+1==instructions));
  word(code+off+4,(constant?2u:1u)|0x1C9DC000u);
  word(code+off+8,0);word(code+off+12,0);off+=16;
  if(constant){memset(code+off,value,16);off+=16;}
 }
 return off;
}
static char text[262144];static rsx_fp_constant_block block;
static const char* renderer_text(void)
{ u32 n=0;CHECK(rsx_fp_decompile_buffered_ex(code,sizeof code,0x440u,0,text,sizeof text,&n,&block)>0);return text; }
static void drain(unsigned done)
{
 for(int i=0;i<2000;i++){
  EnterCriticalSection(&s_shader_prepare.lock);
  unsigned n=s_shader_prepare.cached+s_shader_prepare.compiled+s_shader_prepare.failed;
  LeaveCriticalSection(&s_shader_prepare.lock);
  if(n>=done)return;
  Sleep(5);
 }
 CHECK(!"the workers finish");
}
static DWORD WINAPI let_go(LPVOID arg){(void)arg;Sleep(200);SetEvent(release_worker);return 0;}
static void owner_gets(const char* source,int compiles)
{
 ID3DBlob *blob=NULL,*error=NULL,*direct=NULL;LONG before=owner_compiles;
 CHECK(SUCCEEDED(fp_compile_cached(1,source,&blob,&error)) && blob);
 CHECK(owner_compiles-before==compiles);CHECK(compiles || s_fp_disk_origin==1);
 CHECK(SUCCEEDED(D3DCompile(source,strlen(source),"guest_fp",NULL,NULL,"main","ps_5_0",0,0,&direct,&error)));
 CHECK(blob->lpVtbl->GetBufferSize(blob)==direct->lpVtbl->GetBufferSize(direct));
 CHECK(!memcmp(blob->lpVtbl->GetBufferPointer(blob),direct->lpVtbl->GetBufferPointer(direct),direct->lpVtbl->GetBufferSize(direct)));
 blob->lpVtbl->Release(blob);direct->lpVtbl->Release(direct);
}
int main(int argc,char** argv)
{
 CHECK(argc==3);owner_thread=GetCurrentThreadId();
 int on=!strcmp(argv[2],"on"),disk=strcmp(argv[2],"no-disk")!=0;
 CHECK(SetEnvironmentVariableA("RSX_SHADER_DISK_CACHE",disk?argv[1]:"0"));
 CHECK(_putenv_s("RSX_SHADER_PREPARE",!strcmp(argv[2],"off")?"":"1")==0);
 entered=CreateEventA(NULL,FALSE,FALSE,NULL);release_worker=CreateEventA(NULL,FALSE,FALSE,NULL);
 u32 bytes=program(2,1,7);
 if(!on){
  CHECK(!rsx_shader_prepare_fragment(code,bytes,0x440u,0));CHECK(!s_shader_prepare.count);
  owner_gets(renderer_text(),1);CHECK(worker_compiles==0);shader_prepare_finish();
  printf("PASS shader prepare %s\n",argv[2]);return 0;
 }
 /* A handed-over program is an ordinary disk hit at its first draw. */
 CHECK(rsx_shader_prepare_fragment(code,bytes,0x440u,0));
 /* The caller may change the bytes at once. Other constants are the same program. */
 bytes=program(2,1,9);CHECK(!rsx_shader_prepare_fragment(code,bytes,0x440u,0));
 drain(1);CHECK(worker_compiles==1 && s_shader_prepare.compiled==1);owner_gets(renderer_text(),0);
 CHECK(shader_prepare_was_seen(rsx_fp_structural_hash(code,sizeof code,0),0x440u,0));
 CHECK(!shader_prepare_was_seen(rsx_fp_structural_hash(code,sizeof code,0),0x440u,4));
 /* Another shader control is another program. */
 CHECK(rsx_shader_prepare_fragment(code,bytes,0x400u,0));drain(2);CHECK(s_shader_prepare.compiled==2);
 /* The renderer needs a program while a worker compiles it: one compile in all. */
 bytes=program(5,1,3);hold=1;CHECK(rsx_shader_prepare_fragment(code,bytes,0x440u,0));
 CHECK(WaitForSingleObject(entered,10000)==WAIT_OBJECT_0);
 HANDLE t=CreateThread(NULL,0,let_go,NULL,0,NULL);
 owner_gets(renderer_text(),0);CHECK(worker_compiles==3 && s_shader_prepare.waits==1);
 WaitForSingleObject(t,INFINITE);CloseHandle(t);hold=0;
 /* A program that never came through the loader compiles as before. */
 program(7,1,1);owner_gets(renderer_text(),1);
 /* Refusals: no bytes, no end instruction. */
 CHECK(!rsx_shader_prepare_fragment(NULL,16,0x440u,0));CHECK(!rsx_shader_prepare_fragment(code,0,0x440u,0));
 program(9,1,1);CHECK(!rsx_shader_prepare_fragment(code,32,0x440u,0));
 for(unsigned i=20;i<60;i++){bytes=program(i,1,1);CHECK(rsx_shader_prepare_fragment(code,bytes,0x440u,0));}
 shader_prepare_finish();CHECK(!s_shader_prepare.head);
 CHECK(!rsx_shader_prepare_fragment(code,program(80,1,1),0x440u,0));
 printf("PASS shader prepare on\n");return 0;
}
