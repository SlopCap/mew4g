#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int write_text(const char* path, const char* text) {
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    DWORD written = 0;
    BOOL ok = WriteFile(h, text, (DWORD)lstrlenA(text), &written, 0);
    CloseHandle(h);
    return ok && written == (DWORD)lstrlenA(text);
}

static int read_text_is(const char* path, const char* want) {
    char buf[64] = {};
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    DWORD got = 0;
    BOOL ok = ReadFile(h, buf, sizeof(buf) - 1, &got, 0);
    CloseHandle(h);
    return ok && got == (DWORD)lstrlenA(want) && lstrcmpA(buf, want) == 0;
}

static void double_nul(char* dst, const char* src) {
    lstrcpyA(dst, src);
    dst[lstrlenA(src) + 1] = 0;
}

void entry(void) {
    char path[MAX_PATH];
    if (SHGetFolderPathA(0, CSIDL_APPDATA, 0, 0, path) != S_OK || path[0] == 0) {
        out("shell appdata failed\n");
        ExitProcess(1);
    }
    if (!SHGetSpecialFolderPathA(0, path, CSIDL_PERSONAL, TRUE)) {
        out("shell documents failed\n");
        ExitProcess(2);
    }
    if (SHGetFolderPathA(0, 0x7fff, 0, 0, path) != E_INVALIDARG) {
        out("shell unknown csidl accepted\n");
        ExitProcess(8);
    }
    const char* created = "C:\\users\\user\\Documents\\Mew4gShell";
    if (SHCreateDirectoryExA(0, created, 0) != 0) {
        out("shell mkdir failed\n");
        ExitProcess(3);
    }
    if (GetFileAttributesA(created) == INVALID_FILE_ATTRIBUTES) {
        out("shell mkdir verify failed\n");
        ExitProcess(4);
    }
    ULARGE_INTEGER free_bytes = {}, total_bytes = {}, total_free = {};
    if (!SHGetDiskFreeSpaceExA("C:\\", &free_bytes, &total_bytes, &total_free) ||
        total_bytes.QuadPart == 0) {
        out("shell disk space failed\n");
        ExitProcess(5);
    }
    {
        char src[MAX_PATH], dst[MAX_PATH], ren[MAX_PATH], destdir[MAX_PATH], dest[MAX_PATH];
        char from[MAX_PATH + 2], to[MAX_PATH + 2];
        lstrcpyA(dst, created); lstrcatA(dst, "\\op_copy.txt");
        lstrcpyA(ren, created); lstrcatA(ren, "\\op_renamed.txt");
        lstrcpyA(destdir, created); lstrcatA(destdir, "\\op_dest");
        lstrcpyA(dest, destdir); lstrcatA(dest, "\\op_renamed.txt");
        lstrcpyA(src, created); lstrcatA(src, "\\op_src.txt");
        if (SHCreateDirectoryExA(0, destdir, 0) != 0 || !write_text(src, "payload")) {
            out("shell fileop setup failed\n");
            ExitProcess(9);
        }

        SHFILEOPSTRUCTA op;
        ZeroMemory(&op, sizeof(op));
        op.wFunc = FO_COPY;
        double_nul(from, src);
        double_nul(to, dst);
        op.pFrom = from;
        op.pTo = to;
        op.fFlags = FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
        if (SHFileOperationA(&op) != 0 || op.fAnyOperationsAborted || !read_text_is(dst, "payload")) {
            out("shell fileop copy failed\n");
            ExitProcess(10);
        }

        ZeroMemory(&op, sizeof(op));
        op.wFunc = FO_RENAME;
        double_nul(from, dst);
        double_nul(to, ren);
        op.pFrom = from;
        op.pTo = to;
        if (SHFileOperationA(&op) != 0 || !read_text_is(ren, "payload")) {
            out("shell fileop rename failed\n");
            ExitProcess(11);
        }

        ZeroMemory(&op, sizeof(op));
        op.wFunc = FO_MOVE;
        double_nul(from, ren);
        lstrcpyA(to, destdir); lstrcatA(to, "\\");
        to[lstrlenA(to) + 1] = 0;
        op.pFrom = from;
        op.pTo = to;
        op.fFlags = FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
        if (SHFileOperationA(&op) != 0 || !read_text_is(dest, "payload") ||
            GetFileAttributesA(ren) != INVALID_FILE_ATTRIBUTES) {
            out("shell fileop move failed\n");
            ExitProcess(12);
        }

        ZeroMemory(&op, sizeof(op));
        op.wFunc = FO_DELETE;
        lstrcpyA(from, src);
        from[lstrlenA(src) + 1] = 0;
        lstrcatA(from + lstrlenA(src) + 1, dest);
        from[lstrlenA(src) + 1 + lstrlenA(dest) + 1] = 0;
        op.pFrom = from;
        op.fFlags = FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
        if (SHFileOperationA(&op) != 0 ||
            GetFileAttributesA(src) != INVALID_FILE_ATTRIBUTES ||
            GetFileAttributesA(dest) != INVALID_FILE_ATTRIBUTES) {
            out("shell fileop delete failed\n");
            ExitProcess(13);
        }

        {
            const WCHAR* wsrc = L"C:\\users\\user\\Documents\\Mew4gShell\\op_wide.txt";
            const WCHAR* wdst = L"C:\\users\\user\\Documents\\Mew4gShell\\op_wide_copy.txt";
            WCHAR wfrom[MAX_PATH + 2], wto[MAX_PATH + 2];
            if (!write_text("C:\\users\\user\\Documents\\Mew4gShell\\op_wide.txt", "wide")) {
                out("shell fileop wide setup failed\n");
                ExitProcess(14);
            }
            lstrcpyW(wfrom, wsrc);
            wfrom[lstrlenW(wsrc) + 1] = 0;
            lstrcpyW(wto, wdst);
            wto[lstrlenW(wdst) + 1] = 0;
            SHFILEOPSTRUCTW opw;
            ZeroMemory(&opw, sizeof(opw));
            opw.wFunc = FO_COPY;
            opw.pFrom = wfrom;
            opw.pTo = wto;
            opw.fFlags = FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
            if (SHFileOperationW(&opw) != 0 ||
                !read_text_is("C:\\users\\user\\Documents\\Mew4gShell\\op_wide_copy.txt", "wide")) {
                out("shell fileop wide failed\n");
                ExitProcess(15);
            }
            DeleteFileA("C:\\users\\user\\Documents\\Mew4gShell\\op_wide.txt");
            DeleteFileA("C:\\users\\user\\Documents\\Mew4gShell\\op_wide_copy.txt");
        }
        RemoveDirectoryA(destdir);
    }
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(L"foo \"bar baz\"", &argc);
    if (!argv || argc != 2 || lstrcmpW(argv[1], L"bar baz") != 0) {
        out("shell command line failed\n");
        ExitProcess(6);
    }
    LocalFree(argv);
    /* argv[0] is not backslash-escaped: a quoted program path ending in a
     * backslash must not consume the arguments after it. */
    argc = 0;
    argv = CommandLineToArgvW(L"\"C:\\Program Files\\\" arg1", &argc);
    if (!argv || argc != 2 || lstrcmpW(argv[0], L"C:\\Program Files\\") != 0 ||
        lstrcmpW(argv[1], L"arg1") != 0) {
        out("shell command line argv0 failed\n");
        ExitProcess(7);
    }
    LocalFree(argv);
    out("shell ok\n");
    ExitProcess(0);
}
