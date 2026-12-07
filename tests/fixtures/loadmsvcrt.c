#include <windows.h>
#include <setjmp.h>
#include <errno.h>
#include <fcntl.h>

typedef int (__cdecl *setjmp3_fn)(void*, int, ...);
typedef void (__cdecl *longjmp_fn)(void*, int);
typedef int (__cdecl *read_fn)(int, void*, unsigned);
typedef int (__cdecl *close_fn)(int);
typedef int (__cdecl *fdopen_fn)(int, int);
typedef int* (__cdecl *errno_fn)(void);
typedef int (__cdecl *wctomb_fn)(char*, wchar_t);
typedef unsigned (__cdecl *wcstombs_fn)(char*, const wchar_t*, unsigned);
typedef void* (__cdecl *onexit_fn)(void*);
typedef void (__cdecl *exit_fn)(int);
typedef unsigned (__cdecl *controlfp_fn)(unsigned, unsigned);
static void out(const char* s);
static volatile int callback_order;
static volatile int unwind_called;
static void __stdcall jump_unwind(void* buffer) {
 DWORD* words = (DWORD*)buffer;
 if (words[7] == 3 && words[10] == 0x1234) unwind_called++;
}
static void __cdecl callback1(void) { callback_order = callback_order * 10 + 1; }
static void __cdecl callback2(void) { callback_order = callback_order * 10 + 2; }
static void __cdecl callback_check(void) {
 if (callback_order != 21) ExitProcess(55);
 out("msvcrt ok\n");
}
static void out(const char* s){DWORD w;WriteFile(GetStdHandle(STD_OUTPUT_HANDLE),s,(DWORD)lstrlenA(s),&w,0);}
void entry(void){
 HMODULE v=LoadLibraryA("msvcrt.dll");
 if(!v){out("msvcrt load failed\n");ExitProcess(1);} 
 if(!GetProcAddress(v,"_CxxThrowException") || !GetProcAddress(v,"__CxxFrameHandler3")){
  out("msvcrt symbols failed\n");ExitProcess(2);} 
 setjmp3_fn sj = (setjmp3_fn)GetProcAddress(v, "_setjmp3");
 longjmp_fn lj = (longjmp_fn)GetProcAddress(v, "longjmp");
 read_fn rd = (read_fn)GetProcAddress(v, "_read");
 close_fn cl = (close_fn)GetProcAddress(v, "_close");
 fdopen_fn fdopen = (fdopen_fn)GetProcAddress(v, "_open_osfhandle");
 errno_fn ep = (errno_fn)GetProcAddress(v, "_errno");
 wctomb_fn wc = (wctomb_fn)GetProcAddress(v, "wctomb");
 wcstombs_fn wcs = (wcstombs_fn)GetProcAddress(v, "wcstombs");
 onexit_fn onexit = (onexit_fn)GetProcAddress(v, "_onexit");
 exit_fn quit = (exit_fn)GetProcAddress(v, "exit");
 controlfp_fn controlfp = (controlfp_fn)GetProcAddress(v, "_controlfp");
 if (!sj || !lj || !rd || !cl || !fdopen || !ep || !wc || !wcs || !onexit || !quit || !controlfp) ExitProcess(3);
 unsigned oldfp = controlfp(0, 0);
 if ((controlfp(0x100, 0x300) & 0x300) != 0x100 ||
     (controlfp(0, 0) & 0x300) != 0x100) ExitProcess(15);
 unsigned short hw; unsigned mx;
 __asm__ volatile("fnstcw %0" : "=m"(hw));
 __asm__ volatile("stmxcsr %0" : "=m"(mx));
 if ((hw & 0xc00) != 0x400 || (mx & 0x6000) != 0x2000) ExitProcess(16);
 controlfp(oldfp, 0x300);
 for (unsigned mode = 0; mode <= 0x3000000; mode += 0x1000000) {
  if ((controlfp(mode, 0x3000000) & 0x3000000) != mode ||
      (controlfp(0, 0) & 0x3000000) != mode) ExitProcess(17);
 }
 controlfp(oldfp, 0x3000000);
 jmp_buf env;
 volatile int result = sj(env, 0);
 if (!result) lj(env, 7);
 if (result != 7) ExitProcess(4);
 result = sj(env, 0);
 if (!result) lj(env, 0);
 if (result != 1) ExitProcess(5);
 DWORD frame[4] = {0, 0, 0, 5};
 __asm__ volatile("movl %%fs:0,%0; movl %1,%%fs:0" : "=&r"(frame[0]) : "r"(frame) : "memory");
 result = sj(env, 3, jump_unwind, 3, 0x1234);
 if (!result) lj(env, 9);
 __asm__ volatile("movl %0,%%fs:0" : : "r"(frame[0]) : "memory");
 if (result != 9 || unwind_called != 1) ExitProcess(14);
 /* operator new[] must come from the same heap as malloc/free, so the
  * CRT's free() can release it and delete[] can release malloc blocks. */
 {
  typedef void* (__cdecl *new_array_fn)(unsigned);
  typedef void (__cdecl *delete_array_fn)(void*);
  typedef void* (__cdecl *malloc_fn)(unsigned);
  typedef void (__cdecl *free_fn2)(void*);
  new_array_fn na = (new_array_fn)GetProcAddress(v, "??_U@YAPAXI@Z");
  delete_array_fn da = (delete_array_fn)GetProcAddress(v, "??_V@YAXPAX@Z");
  malloc_fn ml = (malloc_fn)GetProcAddress(v, "malloc");
  free_fn2 fr = (free_fn2)GetProcAddress(v, "free");
  if (!na || !da || !ml || !fr) ExitProcess(18);
  void* nb = na(37);
  if (!nb) ExitProcess(18);
  *(volatile char*)nb = 1;
  fr(nb);
  void* mb = ml(24);
  if (!mb) ExitProcess(18);
  *(volatile char*)mb = 1;
  da(mb);
 }
 /* LdrLockLoaderLock must really lock (recursively) and report LOCK_ACQUIRED;
  * LdrAddRefDll rejects unknown bases with STATUS_INVALID_HANDLE. */
 {
  typedef unsigned (__stdcall *ldr_lock_fn)(unsigned, unsigned*, unsigned*);
  typedef unsigned (__stdcall *ldr_unlock_fn)(unsigned, unsigned);
  typedef unsigned (__stdcall *ldr_addref_fn)(unsigned, unsigned);
  HMODULE nt = LoadLibraryA("ntdll.dll");
  ldr_lock_fn llock = nt ? (ldr_lock_fn)GetProcAddress(nt, "LdrLockLoaderLock") : 0;
  ldr_unlock_fn lunlock = nt ? (ldr_unlock_fn)GetProcAddress(nt, "LdrUnlockLoaderLock") : 0;
  ldr_addref_fn ladd = nt ? (ldr_addref_fn)GetProcAddress(nt, "LdrAddRefDll") : 0;
  unsigned disp = 0, cookie = 0;
  if (!llock || !lunlock || !ladd) ExitProcess(19);
  if (llock(0, &disp, &cookie)) ExitProcess(20);
  if (disp != 1) ExitProcess(21);
  if (lunlock(0, cookie)) ExitProcess(22);
  if (llock(0, &disp, &cookie) || llock(0, &disp, &cookie) ||
      lunlock(0, cookie) || lunlock(0, cookie)) ExitProcess(23);
  if (ladd(0, (unsigned)(ULONG_PTR)v) != 0) ExitProcess(24);
  if (ladd(0, 0) != 0xC0000008u) ExitProcess(25);
 }
 *ep() = 0;
 char dummy;
 if (rd(-1, &dummy, 1) != -1 || *ep() != EBADF) ExitProcess(6);
 char converted[4];
 if (wc(converted, L'\u20ac') != -1 || wcs(converted, L"\u20ac", 4) != (unsigned)-1) ExitProcess(7);
 char path[MAX_PATH];
 HANDLE f = INVALID_HANDLE_VALUE;
 for (unsigned attempt = 0; attempt < 100 && f == INVALID_HANDLE_VALUE; ++attempt) {
  lstrcpyA(path, "C:\\crt_text_00000000_00.tmp");
  DWORD tick = GetTickCount();
  for (int i = 0; i < 8; ++i) { path[12 + i] = "0123456789abcdef"[tick & 15]; tick >>= 4; }
  path[21] = '0' + attempt / 10; path[22] = '0' + attempt % 10;
  f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, 0, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, 0);
 }
 DWORD n;
 if (f == INVALID_HANDLE_VALUE || !WriteFile(f, "\r\nx", 3, &n, 0) ||
     SetFilePointer(f, 0, 0, FILE_BEGIN) != 0) ExitProcess(8);
 int fd = fdopen((int)f, _O_TEXT);
 char c = 0;
 if (fd < 0 || rd(fd, &c, 1) != 1 || c != '\n' || rd(fd, &c, 1) != 1 || c != 'x' || cl(fd)) ExitProcess(9);
 {
  /* _wsopen defaults to text mode without _O_TEXT, and _clearfp reports the
   * previous status word and clears the exception flags. */
  typedef int (__cdecl *wsopen_fn)(const wchar_t*, int, int, int);
  typedef unsigned (__cdecl *clearfp_fn)(void);
  wsopen_fn wsopen = (wsopen_fn)GetProcAddress(v, "_wsopen");
  clearfp_fn clearfp = (clearfp_fn)GetProcAddress(v, "_clearfp");
  wchar_t wpath[MAX_PATH];
  if (!wsopen || !clearfp || !MultiByteToWideChar(CP_ACP, 0, path, -1, wpath, MAX_PATH))
   ExitProcess(20);
  int wfd = wsopen(wpath, 0 /*_O_RDONLY*/, 0x40 /*_SH_DENYNO*/, 0);
  if (wfd < 0 || rd(wfd, &c, 1) != 1 || c != '\n' || cl(wfd)) ExitProcess(21);
  double fp_tmp = 0;
  __asm__ volatile("fldz\n\tfldz\n\tfdivp %%st, %%st(1)\n\tfstp %0\n\tfwait" : "=m"(fp_tmp));
  (void)fp_tmp;
  unsigned fp0 = clearfp();
  unsigned fp1 = clearfp();
  if (!(fp0 & 0x3f)) ExitProcess(22);
  if (fp1 & 0x3f) ExitProcess(23);
 }
 DeleteFileA(path);
 HANDLE pr, pw;
 if (!CreatePipe(&pr, &pw, 0, 0) || !WriteFile(pw, "\r\nA\rBZ", 6, &n, 0) || n != 6 || !CloseHandle(pw)) ExitProcess(12);
 fd = fdopen((int)pr, _O_TEXT);
 if (fd < 0 || rd(fd, &c, 1) != 1 || c != '\n' ||
     rd(fd, &c, 1) != 1 || c != 'A' || rd(fd, &c, 1) != 1 || c != '\r' ||
     rd(fd, &c, 1) != 1 || c != 'B' || rd(fd, &c, 1) != 1 || c != 'Z' ||
     rd(fd, &c, 1) != 0 || cl(fd)) ExitProcess(13);
 if (!onexit(callback_check) || !onexit(callback1) || !onexit(callback2)) ExitProcess(10);
 quit(0); ExitProcess(11);
}
