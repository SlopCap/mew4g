#include <windows.h>
static void out(const char* s){DWORD w;WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),s,(DWORD)lstrlenA(s),&w,0);}
void entry(void){
 WNDCLASSA wc; memset(&wc,0,sizeof(wc)); wc.lpfnWndProc=DefWindowProcA; wc.lpszClassName="Probe";
 RegisterClassA(&wc);
 HWND h=CreateWindowExA(0,"Probe","Probe",WS_OVERLAPPEDWINDOW,0,0,320,240,0,0,0,0);
 HDC dc=GetDC(h);
 out("probe dc ok\n");
 ReleaseDC(h,dc);
 out("probe release ok\n");
 DestroyWindow(h);
 out("probe destroy ok\n");
 ExitProcess(0);
}
