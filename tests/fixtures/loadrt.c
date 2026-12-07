#include <windows.h>
static void out(const char* s){DWORD w;WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),s,(DWORD)lstrlenA(s),&w,0);}
void entry(void){
 HMODULE v=LoadLibraryA("vcruntime140.dll");
 if(!v){out("vcruntime load failed\n");ExitProcess(1);} 
 void* p=GetProcAddress(v,"_CxxThrowException");
 if(!p){out("vcruntime symbol failed\n");ExitProcess(2);} 
 out("vcruntime ok\n");
 ExitProcess(0);
}
