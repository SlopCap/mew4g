#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static volatile DWORD completion_called;
static VOID CALLBACK file_completion(DWORD error, DWORD bytes, LPOVERLAPPED ov) {
    (void)ov;
    completion_called = !error && bytes == 3 ? 1 : 2;
}

static volatile DWORD copy_reason;
static DWORD CALLBACK copy_progress(LARGE_INTEGER total, LARGE_INTEGER transferred,
                                    LARGE_INTEGER stream, LARGE_INTEGER stream_transferred,
                                    DWORD stream_number, DWORD reason, HANDLE source,
                                    HANDLE destination, LPVOID data) {
    (void)total; (void)transferred; (void)stream; (void)stream_transferred;
    (void)stream_number; (void)source; (void)destination;
    copy_reason = reason;
    return (DWORD)(DWORD_PTR)data;
}

static int same(const char* a, const char* b, int n) {
    for (int i = 0; i < n; i++) {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

void entry(void) {
    const char text[] = "vfs ok";
    {
        char cwd[512];
        if (!GetCurrentDirectoryA(sizeof(cwd), cwd) ||
            (!CreateDirectoryA("C:\\mew4g_relative", 0) && GetLastError() != ERROR_ALREADY_EXISTS) ||
            !SetCurrentDirectoryA("C:\\mew4g_relative")) {
            out("vfs relative setup failed\n"); ExitProcess(30);
        }
        HANDLE relative = CreateFileA("C:relative.txt", GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
        if (relative == INVALID_HANDLE_VALUE || !CloseHandle(relative) ||
            GetFileAttributesA("C:\\mew4g_relative\\relative.txt") == INVALID_FILE_ATTRIBUTES ||
            !DeleteFileA("C:relative.txt") || !SetCurrentDirectoryA(cwd) ||
            !RemoveDirectoryA("C:\\mew4g_relative")) {
            out("vfs drive-relative path failed\n"); ExitProcess(31);
        }
    }
    {
        /* A relative SetCurrentDirectory must leave an absolute guest cwd, so
         * later relative lookups resolve against it instead of nesting it. */
        char cwd[512], relcwd[512];
        if (!GetCurrentDirectoryA(sizeof(cwd), cwd) ||
            (!CreateDirectoryA("C:\\mew4g_relcwd", 0) && GetLastError() != ERROR_ALREADY_EXISTS) ||
            !SetCurrentDirectoryA("C:\\") || !SetCurrentDirectoryA("mew4g_relcwd") ||
            !GetCurrentDirectoryA(sizeof(relcwd), relcwd) ||
            lstrcmpiA(relcwd, "C:\\mew4g_relcwd") != 0) {
            out("vfs relative cwd failed\n"); ExitProcess(32);
        }
        HANDLE relfile = CreateFileA("relfile.txt", GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
        if (relfile == INVALID_HANDLE_VALUE || !CloseHandle(relfile) ||
            GetFileAttributesA("C:\\mew4g_relcwd\\relfile.txt") == INVALID_FILE_ATTRIBUTES ||
            !DeleteFileA("relfile.txt") || !SetCurrentDirectoryA(cwd) ||
            !RemoveDirectoryA("C:\\mew4g_relcwd")) {
            out("vfs relative cwd paths failed\n"); ExitProcess(33);
        }
    }
    DWORD n = 0;
    char buf[8];
    HANDLE root = CreateFileA("C:\\..\\vfs_root_test.txt", GENERIC_WRITE, 0, 0,
                              CREATE_ALWAYS, 0, 0);
    if (root == INVALID_HANDLE_VALUE || !CloseHandle(root) ||
        !DeleteFileA("C:\\vfs_root_test.txt")) {
        out("vfs root traversal failed\n"); ExitProcess(28);
    }

    HANDLE h = CreateFileA("C:\\vfs_test.txt", GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (h == INVALID_HANDLE_VALUE) {
        out("vfs create failed\n");
        ExitProcess(1);
    }
    if (!WriteFile(h, text, 6, &n, 0) || n != 6) {
        out("vfs write failed\n");
        ExitProcess(2);
    }
    CloseHandle(h);
    {
        char path[128], *part = 0;
        WCHAR wide[128], *wpart = 0;
        DWORD n1 = SearchPathA(0, "C:\\vfs_test.txt", ".ignored", 0, 0, 0);
        DWORD n2 = SearchPathW(0, L"C:\\vfs_test.txt", L".ignored", 0, 0, 0);
        if (!n1 || n1 != n2 ||
            SearchPathA(0, "C:\\vfs_test.txt", ".ignored", n1 - 1, path, 0) != n1 ||
            SearchPathW(0, L"C:\\vfs_test.txt", L".ignored", n2 - 1, wide, 0) != n2 ||
            SearchPathA(0, "C:\\vfs_test.txt", ".ignored", 128, path, &part) != n1 - 1 ||
            SearchPathW(0, L"C:\\vfs_test.txt", L".ignored", 128, wide, &wpart) != n2 - 1 ||
            !part || !wpart || lstrcmpA(part, "vfs_test.txt") || lstrcmpW(wpart, L"vfs_test.txt")) {
            out("vfs SearchPath sizing failed\n"); ExitProcess(22);
        }
    }
    {
        OVERLAPPED ov = {0};
        h = CreateFileA("C:\\vfs_test.txt", GENERIC_WRITE, 0, 0, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, 0);
        ov.Offset = 3;
        HANDLE port = h == INVALID_HANDLE_VALUE ? 0 : CreateIoCompletionPort(h, 0, 123, 0);
        if (!port || !CloseHandle(port)) {
            out("vfs single-call completion port failed\n"); ExitProcess(32);
        }
        if (h == INVALID_HANDLE_VALUE || !WriteFileEx(h, " ok", 3, &ov, file_completion) ||
            SleepEx(100, TRUE) != WAIT_IO_COMPLETION || completion_called != 1) {
            out("vfs WriteFileEx completion failed\n"); ExitProcess(12);
        }
        CloseHandle(h);
    }

    h = CreateFileA("c:\\VFS_TEST.TXT", GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0);
    if (h == INVALID_HANDLE_VALUE) {
        out("vfs case-insensitive open failed\n");
        ExitProcess(3);
    }
    if (!ReadFile(h, buf, 6, &n, 0) || n != 6 || !same(buf, text, 6)) {
        out("vfs read failed\n");
        ExitProcess(4);
    }
    {
        typedef BOOL (WINAPI *ScatterFn)(HANDLE, FILE_SEGMENT_ELEMENT*, DWORD, DWORD*, LPOVERLAPPED);
        ScatterFn scatter = (ScatterFn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "ReadFileScatter");
        static BYTE data[4096]; FILE_SEGMENT_ELEMENT segment = {0}; OVERLAPPED ov = {0};
        segment.Buffer = data;
        ov.Offset = 2;
        if (!scatter || !scatter(h, &segment, 4, 0, &ov) ||
            ov.InternalHigh != 4 || !same((char*)data, "s ok", 4)) {
            out("vfs scatter offset failed\n"); ExitProcess(13);
        }
    }
    HANDLE dup = 0;
    if (!DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &dup, 0, FALSE,
                         DUPLICATE_SAME_ACCESS)) {
        out("vfs duplicate failed\n"); ExitProcess(7);
    }
    CloseHandle(h);
    HANDLE blocked = CreateFileA("C:\\vfs_test.txt", GENERIC_WRITE, FILE_SHARE_READ,
                                 0, CREATE_ALWAYS, 0, 0);
    if (blocked != INVALID_HANDLE_VALUE || GetLastError() != ERROR_SHARING_VIOLATION) {
        out("vfs share exclusion failed\n"); ExitProcess(8);
    }
    CloseHandle(dup);
    h = CreateFileA("C:\\vfs_test.txt", GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    HANDLE shared = CreateFileA("C:\\vfs_test.txt", GENERIC_READ, FILE_SHARE_READ, 0, OPEN_EXISTING, 0, 0);
    if (h == INVALID_HANDLE_VALUE || shared == INVALID_HANDLE_VALUE) {
        out("vfs shared read failed\n"); ExitProcess(9);
    }
    CloseHandle(h); CloseHandle(shared);
    {
        HANDLE bad = CreateFileA("C:\\vfs_test.txt", GENERIC_WRITE, 0, 0, CREATE_NEW, 0, 0);
        if (bad != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_EXISTS ||
            CreateFileA("C:\\vfs_test.txt", GENERIC_READ, 0, 0, 0, 0, 0) != INVALID_HANDLE_VALUE ||
            GetLastError() != ERROR_INVALID_PARAMETER ||
            CreateFileA("C:\\vfs_test.txt", GENERIC_READ, 0, 0, TRUNCATE_EXISTING, 0, 0) != INVALID_HANDLE_VALUE ||
            GetLastError() != ERROR_ACCESS_DENIED ||
            CreateFileW(0, GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0) != INVALID_HANDLE_VALUE) {
            out("vfs create disposition failed\n"); ExitProcess(18);
        }
        bad = CreateFileA("C:\\vfs_test.txt", GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0);
        if (bad == INVALID_HANDLE_VALUE || !ReadFile(bad, buf, 6, &n, 0) ||
            n != 6 || !same(buf, text, 6)) {
            out("vfs readonly truncate damaged file\n"); ExitProcess(19);
        }
        CloseHandle(bad);
    }

    h = CreateFileA("C:\\vfs_test.txt", GENERIC_READ, 0, 0, OPEN_ALWAYS, 0, 0);
    if (h == INVALID_HANDLE_VALUE || GetLastError() != ERROR_ALREADY_EXISTS) {
        out("vfs existing status failed\n"); ExitProcess(10);
    }
    CloseHandle(h);
    {
        const char* src = "C:\\vfs_test.txt";
        const char* dest = "C:\\vfs_copy_test.txt";
        const char* missing = "C:\\vfs_missing_test.txt";
        DeleteFileA(dest); DeleteFileA(missing);
        if (!CopyFileA(src, dest, FALSE) || CopyFileA(src, dest, TRUE) ||
            GetLastError() != ERROR_FILE_EXISTS || MoveFileA(src, dest) ||
            GetLastError() != ERROR_ALREADY_EXISTS || CopyFileA(missing, dest, FALSE) ||
            CopyFileA(src, src, FALSE) || CopyFileExA(src, src, 0, 0, 0, 0)) {
            out("vfs copy move safety failed\n"); ExitProcess(14);
        }
        h = CreateFileA(src, GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0);
        if (h == INVALID_HANDLE_VALUE || !ReadFile(h, buf, 6, &n, 0) || n != 6 ||
            !same(buf, text, 6)) {
            out("vfs copy source damaged\n"); ExitProcess(15);
        }
        CloseHandle(h);
        h = CreateFileA(dest, GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0);
        if (h == INVALID_HANDLE_VALUE || !ReadFile(h, buf, 6, &n, 0) || n != 6 ||
            !same(buf, text, 6)) {
            out("vfs copy destination damaged\n"); ExitProcess(16);
        }
        CloseHandle(h);
        if (!DeleteFileA(dest)) { out("vfs copy cleanup failed\n"); ExitProcess(17); }
        copy_reason = 99;
        if (CopyFileExA(src, dest, copy_progress, (void*)PROGRESS_STOP, 0, 0) ||
            GetLastError() != ERROR_REQUEST_ABORTED || copy_reason != CALLBACK_STREAM_SWITCH ||
            GetFileAttributesA(dest) == INVALID_FILE_ATTRIBUTES || !DeleteFileA(dest)) {
            out("vfs copy stop failed\n"); ExitProcess(23);
        }
        if (CopyFileExA(src, dest, copy_progress, (void*)PROGRESS_CANCEL, 0, 0) ||
            GetLastError() != ERROR_REQUEST_ABORTED || GetFileAttributesA(dest) != INVALID_FILE_ATTRIBUTES) {
            out("vfs copy cancel failed\n"); ExitProcess(24);
        }
    }
    {
        static WCHAR long_path[1200];
        for (int i = 0; i < 1199; ++i) long_path[i] = L'a';
        if (CopyFileW(L"C:\\vfs_test.txt", long_path, FALSE) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            CopyFileExW(L"C:\\vfs_test.txt", long_path, 0, 0, 0, 0) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            MoveFileW(L"C:\\vfs_test.txt", long_path) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            MoveFileExW(L"C:\\vfs_test.txt", long_path, 0) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            RemoveDirectoryW(long_path) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            DeleteFileW(long_path) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            CreateDirectoryW(long_path, 0) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            GetFileAttributesW(long_path) != INVALID_FILE_ATTRIBUTES || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            SetFileAttributesW(long_path, FILE_ATTRIBUTE_READONLY) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            ReplaceFileW(L"C:\\vfs_test.txt", long_path, 0, 0, 0, 0) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            CreateHardLinkW(long_path, L"C:\\vfs_test.txt", 0) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            CreateSymbolicLinkW(L"C:\\vfs_link_test", long_path, 0) || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
            CopyFileW(0, long_path, FALSE) || GetLastError() != ERROR_INVALID_PARAMETER) {
            out("vfs wide path validation failed\n"); ExitProcess(20);
        }
        h = CreateFileA("C:\\vfs_test.txt", GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0);
        if (h == INVALID_HANDLE_VALUE || !ReadFile(h, buf, 6, &n, 0) || n != 6 || !same(buf, text, 6)) {
            out("vfs wide path damaged source\n"); ExitProcess(21);
        }
        CloseHandle(h);
    }
    if (!DeleteFileA("C:\\vfs_test.txt")) {
        out("vfs delete failed\n");
        ExitProcess(5);
    }

    {
        const char* append_path = "C:\\vfs_append_test.txt";
        DeleteFileA(append_path);
        h = CreateFileA(append_path, FILE_APPEND_DATA, 0, 0, CREATE_ALWAYS, 0, 0);
        if (h == INVALID_HANDLE_VALUE || !WriteFile(h, "abc", 3, &n, 0) || n != 3 ||
            SetFilePointer(h, 0, 0, FILE_BEGIN) == INVALID_SET_FILE_POINTER ||
            !WriteFile(h, "d", 1, &n, 0) || n != 1 || GetFileSize(h, 0) != 4) {
            out("vfs append write failed\n"); ExitProcess(25);
        }
        CloseHandle(h);
        if (!DeleteFileA(append_path)) { out("vfs append cleanup failed\n"); ExitProcess(26); }
        SetLastError(0);
        if (CreateFileA("C:\\vfs_no_dir\\x", GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0) !=
                INVALID_HANDLE_VALUE || GetLastError() != ERROR_PATH_NOT_FOUND ||
            CreateFileA("C:\\vfs_no_file.txt", GENERIC_READ, 0, 0, OPEN_EXISTING, 0, 0) !=
                INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_NOT_FOUND ||
            GetFileAttributesA("C:\\vfs_no_dir\\x") != INVALID_FILE_ATTRIBUTES ||
            GetLastError() != ERROR_PATH_NOT_FOUND) {
            out("vfs path error failed\n"); ExitProcess(27);
        }
    }

    char cwd[64];
    if (GetCurrentDirectoryA(sizeof(cwd), cwd) == 0) {
        out("vfs cwd failed\n");
        ExitProcess(6);
    }

    {
        WCHAR wcwd[64];
        DWORD alen = lstrlenA(cwd);
        DWORD wlen = GetCurrentDirectoryW(64, wcwd);
        if (!wlen || GetCurrentDirectoryA(0, 0) != alen + 1 ||
            GetCurrentDirectoryA(alen, cwd) != alen + 1 ||
            GetCurrentDirectoryA(alen + 1, cwd) != alen ||
            GetCurrentDirectoryW(0, 0) != wlen + 1 ||
            GetCurrentDirectoryW(wlen, wcwd) != wlen + 1 ||
            GetCurrentDirectoryW(wlen + 1, wcwd) != wlen || wcwd[wlen] != 0) {
            out("vfs cwd sizing failed\n"); ExitProcess(11);
        }
    }
    out("vfs ok\n");
    ExitProcess(0);
}
