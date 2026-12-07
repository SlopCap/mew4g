#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static void fail(const char* s, DWORD code) {
    out(s);
    ExitProcess(code);
}

static const char* kDir = "C:\\mew4g_chtest";
static const char* kSub = "C:\\mew4g_chtest\\sub";
static const char* kDir2 = "C:\\mew4g_chtest2";

static const char* kFileA = "C:\\mew4g_chtest\\a.txt";
static const char* kFileB = "C:\\mew4g_chtest\\b.txt";
static const char* kFileC = "C:\\mew4g_chtest\\sub\\c.txt";
static const char* kFileD = "C:\\mew4g_chtest\\d.txt";

static void ascii_to_wide(const char* src, WCHAR* dst, int cap) {
    int i = 0;
    for (; src[i] && i + 1 < cap; i++)
        dst[i] = (WCHAR)(unsigned char)src[i];
    dst[i] = 0;
}

static int wide_equals_ascii(const WCHAR* w, const char* a) {
    while (*w && *a) {
        if (*w != (WCHAR)(unsigned char)*a)
            return 0;
        w++;
        a++;
    }
    return *w == 0 && *a == 0;
}

static void make_dir(const char* path) {
    if (!CreateDirectoryA(path, 0) && GetLastError() != ERROR_ALREADY_EXISTS)
        fail("filechange: create directory failed\n", 10);
}

static BOOL write_new(const char* path, const char* text) {
    HANDLE h = CreateFileA(path, GENERIC_WRITE | GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    if (h == INVALID_HANDLE_VALUE)
        return FALSE;
    DWORD written = 0;
    BOOL ok = !text || WriteFile(h, text, (DWORD)lstrlenA(text), &written, 0);
    CloseHandle(h);
    return ok;
}

static void clear_test_files(void) {
    DeleteFileA(kFileA);
    DeleteFileA(kFileB);
    DeleteFileA(kFileC);
    DeleteFileA(kFileD);
}

typedef struct {
    DWORD action;
    WCHAR name[128];
} NotifyRec;

// Static: a large stack frame needs the MinGW stack-probe helper, which the
// -nostdlib fixtures do not link.
static BYTE g_buffer[4096];
static NotifyRec g_records[16];

static int parse_records(const BYTE* buffer, DWORD bytes, NotifyRec* records, int cap) {
    DWORD off = 0;
    int n = 0;
    while (off + 12 <= bytes && n < cap) {
        const BYTE* p = buffer + off;
        DWORD next = *(const DWORD*)(p + 0);
        DWORD action = *(const DWORD*)(p + 4);
        DWORD name_len = *(const DWORD*)(p + 8);
        if (name_len > 512 || off + 12 + name_len > bytes)
            break;
        records[n].action = action;
        int w = 0;
        for (; w + 1 < (int)(sizeof(records[n].name) / sizeof(WCHAR)) && (DWORD)w * 2 < name_len; w++)
            records[n].name[w] = ((const WCHAR*)(p + 12))[w];
        records[n].name[w] = 0;
        n++;
        if (!next)
            break;
        off += next;
    }
    return n;
}

static int has_record(const NotifyRec* records, int count, DWORD action, const char* name) {
    for (int i = 0; i < count; i++) {
        if (records[i].action == action && wide_equals_ascii(records[i].name, name))
            return 1;
    }
    return 0;
}

static void watch_tests(void) {
    clear_test_files();
    make_dir(kDir);
    make_dir(kDir2);

    HANDLE watch = FindFirstChangeNotificationA(kDir, FALSE, FILE_NOTIFY_CHANGE_FILE_NAME);
    if (watch == INVALID_HANDLE_VALUE)
        fail("filechange: notification create failed\n", 20);
    if (WaitForSingleObject(watch, 0) != WAIT_TIMEOUT)
        fail("filechange: fresh notification signaled\n", 21);

    if (!write_new(kFileA, "one"))
        fail("filechange: create watched file failed\n", 22);
    if (WaitForSingleObject(watch, 3000) != WAIT_OBJECT_0)
        fail("filechange: file add not signaled\n", 23);

    if (!FindNextChangeNotification(watch))
        fail("filechange: rearm failed\n", 24);
    if (WaitForSingleObject(watch, 0) != WAIT_TIMEOUT)
        fail("filechange: rearm left it signaled\n", 25);

    if (!DeleteFileA(kFileA))
        fail("filechange: delete watched file failed\n", 26);
    if (WaitForSingleObject(watch, 3000) != WAIT_OBJECT_0)
        fail("filechange: file delete not signaled\n", 27);

    // A wrong-type close must not remove the unrelated handle.
    HANDLE event = CreateEventA(0, TRUE, FALSE, 0);
    if (!event || FindCloseChangeNotification(event) || GetLastError() != ERROR_INVALID_HANDLE ||
        !SetEvent(event) || WaitForSingleObject(event, 0) != WAIT_OBJECT_0 || !CloseHandle(event))
        fail("filechange: wrong-type close damaged event\n", 40);
    // Change notification handles belong to FindCloseChangeNotification.
    if (CloseHandle(watch))
        fail("filechange: CloseHandle accepted a notification\n", 28);
    if (GetLastError() != ERROR_INVALID_HANDLE)
        fail("filechange: CloseHandle error wrong\n", 29);
    if (!FindCloseChangeNotification(watch))
        fail("filechange: notification close failed\n", 30);

    WCHAR wide_dir[64];
    ascii_to_wide(kDir2, wide_dir, 64);
    HANDLE watch_w = FindFirstChangeNotificationW(wide_dir, TRUE, FILE_NOTIFY_CHANGE_FILE_NAME);
    if (watch_w == INVALID_HANDLE_VALUE)
        fail("filechange: wide notification create failed\n", 31);
    if (!write_new("C:\\mew4g_chtest2\\w.txt", "wide"))
        fail("filechange: wide watched file failed\n", 32);
    if (WaitForSingleObject(watch_w, 3000) != WAIT_OBJECT_0)
        fail("filechange: wide notification not signaled\n", 33);
    if (!FindCloseChangeNotification(watch_w))
        fail("filechange: wide notification close failed\n", 34);
    DeleteFileA("C:\\mew4g_chtest2\\w.txt");

    if (FindFirstChangeNotificationA("C:\\mew4g_chtest\\missing", FALSE,
                                     FILE_NOTIFY_CHANGE_FILE_NAME) != INVALID_HANDLE_VALUE)
        fail("filechange: missing directory accepted\n", 35);
    if (GetLastError() != ERROR_PATH_NOT_FOUND)
        fail("filechange: missing directory error wrong\n", 36);
    if (FindFirstChangeNotificationA(kDir, FALSE, 0) != INVALID_HANDLE_VALUE)
        fail("filechange: empty filter accepted\n", 37);
    if (GetLastError() != ERROR_INVALID_PARAMETER)
        fail("filechange: empty filter error wrong\n", 38);
    if (FindCloseChangeNotification((HANDLE)(DWORD_PTR)0x12345678))
        fail("filechange: close of bogus handle succeeded\n", 39);
}

static HANDLE open_dir(const char* path, DWORD flags) {
    return CreateFileA(path, FILE_LIST_DIRECTORY,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, 0,
                       OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | flags, 0);
}

static volatile DWORD g_completion;
static VOID CALLBACK change_completion(DWORD error, DWORD bytes, LPOVERLAPPED ov) {
    (void)ov;
    g_completion = !error && bytes ? 1 : 2;
}

static DWORD WINAPI delayed_create(void* arg) {
    Sleep(100);
    return write_new((const char*)arg, "sync") ? 0 : 1;
}

static HANDLE g_sync_dir, g_sync_ready;
static DWORD WINAPI blocked_read(void* arg) {
    (void)arg;
    DWORD bytes = 0;
    SetEvent(g_sync_ready);
    return ReadDirectoryChangesW(g_sync_dir, g_buffer, sizeof(g_buffer), TRUE,
                                 FILE_NOTIFY_CHANGE_FILE_NAME, &bytes, 0, 0)
        ? 1 : GetLastError();
}

static void read_tests(void) {
    clear_test_files(); make_dir(kDir); make_dir(kSub); clear_test_files();
    DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME;
    DWORD bytes = 0;
    HANDLE dir = open_dir(kDir, 0);
    HANDLE writer = CreateThread(0, 0, delayed_create, (void*)kFileA, 0, 0);
    if (dir == INVALID_HANDLE_VALUE || !writer ||
        !ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, filter, &bytes, 0, 0) ||
        !has_record(g_records, parse_records(g_buffer, bytes, g_records, 16), FILE_ACTION_ADDED, "a.txt"))
        fail("filechange: blocking read failed\n", 51);
    if (WaitForSingleObject(writer, 2000) != WAIT_OBJECT_0) fail("filechange: writer stuck\n", 52);
    CloseHandle(writer); CloseHandle(dir); DeleteFileA(kFileA);

    dir = open_dir(kDir, FILE_FLAG_OVERLAPPED);
    OVERLAPPED ov = {0}; HANDLE event = CreateEventA(0, TRUE, FALSE, 0); ov.hEvent = event;
    if (dir == INVALID_HANDLE_VALUE || !ov.hEvent ||
        !ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, filter, 0, &ov, 0) ||
        WaitForSingleObject(ov.hEvent, 0) != WAIT_TIMEOUT || !write_new(kFileD, "event") ||
        WaitForSingleObject(ov.hEvent, 3000) != WAIT_OBJECT_0 ||
        !GetOverlappedResult(dir, &ov, &bytes, FALSE) ||
        !has_record(g_records, parse_records(g_buffer, bytes, g_records, 16), FILE_ACTION_ADDED, "d.txt"))
        fail("filechange: pending event read failed\n", 53);
    DeleteFileA(kFileD);
    memset(&ov, 0, sizeof(ov)); g_completion = 0;
    if (!ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, filter, 0, &ov, change_completion) ||
        !write_new(kFileD, "apc") || SleepEx(3000, TRUE) != WAIT_IO_COMPLETION || g_completion != 1)
        fail("filechange: completion routine failed\n", 54);
    memset(&ov, 0, sizeof(ov)); ov.hEvent = event;
    if (!ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, filter, 0, &ov, 0) ||
        !MoveFileExA(kFileD, kFileB, MOVEFILE_REPLACE_EXISTING) ||
        WaitForSingleObject(event, 3000) != WAIT_OBJECT_0 ||
        !GetOverlappedResult(dir, &ov, &bytes, FALSE))
        fail("filechange: rename read failed\n", 60);
    int count = parse_records(g_buffer, bytes, g_records, 16);
    if (!has_record(g_records, count, FILE_ACTION_RENAMED_OLD_NAME, "d.txt") ||
        !has_record(g_records, count, FILE_ACTION_RENAMED_NEW_NAME, "b.txt"))
        fail("filechange: rename not reported\n", 61);
    memset(&ov, 0, sizeof(ov)); ov.hEvent = event;
    if (!ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, FILE_NOTIFY_CHANGE_SIZE, 0, &ov, 0) ||
        !write_new(kFileB, "larger contents") || WaitForSingleObject(event, 3000) != WAIT_OBJECT_0 ||
        !GetOverlappedResult(dir, &ov, &bytes, FALSE) ||
        !has_record(g_records, parse_records(g_buffer, bytes, g_records, 16), FILE_ACTION_MODIFIED, "b.txt"))
        fail("filechange: modification not reported\n", 65);
    memset(&ov, 0, sizeof(ov)); ov.hEvent = event;
    if (!ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, filter, 0, &ov, 0) ||
        !DeleteFileA(kFileB) || WaitForSingleObject(event, 3000) != WAIT_OBJECT_0 ||
        !GetOverlappedResult(dir, &ov, &bytes, FALSE) ||
        !has_record(g_records, parse_records(g_buffer, bytes, g_records, 16), FILE_ACTION_REMOVED, "b.txt"))
        fail("filechange: deletion not reported\n", 66);
    memset(&ov, 0, sizeof(ov)); ov.hEvent = event;
    if (!ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, filter, 0, &ov, 0) ||
        !write_new(kFileC, "child") || WaitForSingleObject(event, 3000) != WAIT_OBJECT_0 ||
        !GetOverlappedResult(dir, &ov, &bytes, FALSE) ||
        !has_record(g_records, parse_records(g_buffer, bytes, g_records, 16), FILE_ACTION_ADDED, "sub\\c.txt"))
        fail("filechange: subtree notification failed\n", 62);
    DeleteFileA(kFileC);
    memset(&ov, 0, sizeof(ov)); ov.hEvent = event;
    if (!ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, FILE_NOTIFY_CHANGE_DIR_NAME, 0, &ov, 0) ||
        !write_new(kFileC, "filtered") || WaitForSingleObject(event, 100) != WAIT_TIMEOUT ||
        !CancelIoEx(dir, &ov) || WaitForSingleObject(event, 3000) != WAIT_OBJECT_0 ||
        GetOverlappedResult(dir, &ov, &bytes, FALSE) || GetLastError() != ERROR_OPERATION_ABORTED)
        fail("filechange: filter or event cancellation failed\n", 63);
    DeleteFileA(kFileC);
    memset(&ov, 0, sizeof(ov)); ov.hEvent = event;
    if (!ReadDirectoryChangesW(dir, g_buffer, 12, TRUE, filter, 0, &ov, 0) ||
        !write_new(kFileD, "overflow") || WaitForSingleObject(event, 3000) != WAIT_OBJECT_0 ||
        !GetOverlappedResult(dir, &ov, &bytes, FALSE) || bytes != 0)
        fail("filechange: overflow not reported\n", 67);
    DeleteFileA(kFileD);
    HANDLE port = CreateIoCompletionPort(dir, 0, 123, 0);
    memset(&ov, 0, sizeof(ov));
    if (!port || !ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, filter, 0, &ov, 0) ||
        !write_new(kFileD, "iocp")) fail("filechange: port submission failed\n", 55);
    ULONG_PTR key = 0; LPOVERLAPPED done = 0;
    if (!GetQueuedCompletionStatus(port, &bytes, &key, &done, 3000) || key != 123 || done != &ov || !bytes)
        fail("filechange: port completion failed\n", 56);
    DeleteFileA(kFileD);
    memset(&ov, 0, sizeof(ov));
    if (!ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, filter, 0, &ov, 0) ||
        !CancelIoEx(dir, &ov) || GetQueuedCompletionStatus(port, &bytes, &key, &done, 3000) ||
        GetLastError() != ERROR_OPERATION_ABORTED || done != &ov)
        fail("filechange: cancellation failed\n", 57);
    if (ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), FALSE, 0, &bytes, &ov, 0) ||
        GetLastError() != ERROR_INVALID_PARAMETER)
        fail("filechange: empty filter accepted\n", 58);
    HANDLE file = CreateFileA(kFileA, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              0, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0);
    if (file == INVALID_HANDLE_VALUE ||
        ReadDirectoryChangesW(file, g_buffer, sizeof(g_buffer), FALSE, filter, &bytes, 0, 0) ||
        GetLastError() != ERROR_INVALID_PARAMETER)
        fail("filechange: file handle accepted\n", 59);
    CloseHandle(file);
    memset(&ov, 0, sizeof(ov));
    if (!ReadDirectoryChangesW(dir, g_buffer, sizeof(g_buffer), TRUE, filter, 0, &ov, 0) ||
        !CloseHandle(dir) || GetQueuedCompletionStatus(port, &bytes, &key, &done, 3000) ||
        GetLastError() != ERROR_OPERATION_ABORTED || done != &ov)
        fail("filechange: close cancellation failed\n", 64);
    CloseHandle(event); CloseHandle(port); clear_test_files();
    g_sync_dir = open_dir(kDir, 0); g_sync_ready = CreateEventA(0, TRUE, FALSE, 0);
    writer = CreateThread(0, 0, blocked_read, 0, 0, 0);
    if (g_sync_dir == INVALID_HANDLE_VALUE || !g_sync_ready || !writer ||
        WaitForSingleObject(g_sync_ready, 2000) != WAIT_OBJECT_0)
        fail("filechange: synchronous cancellation setup failed\n", 68);
    Sleep(100);
    if (!CloseHandle(g_sync_dir) || WaitForSingleObject(writer, 3000) != WAIT_OBJECT_0 ||
        !GetExitCodeThread(writer, &bytes) || bytes != ERROR_OPERATION_ABORTED)
        fail("filechange: synchronous close cancellation failed\n", 69);
    CloseHandle(writer); CloseHandle(g_sync_ready);
}

void entry(void) {
    watch_tests();
    read_tests();
    out("filechange ok\n");
    ExitProcess(0);
}
