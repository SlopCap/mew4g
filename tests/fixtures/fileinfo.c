#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

void entry(void) {
    const char* path = "C:\\fileinfo.txt";
    SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
    DeleteFileA(path);
    HANDLE h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (h == INVALID_HANDLE_VALUE) { out("fileinfo create failed\n"); ExitProcess(1); }
    SetLastError(ERROR_SUCCESS);
    if (GetFileType((HANDLE)0x1234) != FILE_TYPE_UNKNOWN || GetLastError() != ERROR_INVALID_HANDLE ||
        GetFileType(h) != FILE_TYPE_DISK) {
        out("fileinfo file type validation failed\n"); ExitProcess(21);
    }
    DWORD w = 0;
    if (!WriteFile(h, "hello", 5, &w, 0) || w != 5) { out("fileinfo write failed\n"); ExitProcess(2); }

    {
        static union { DWORD align; BYTE bytes[12 + 2400]; } storage;
        FILE_RENAME_INFO *rename_info = (FILE_RENAME_INFO*)storage.bytes;
        rename_info->ReplaceIfExists = FALSE;
        rename_info->RootDirectory = 0;
        rename_info->FileNameLength = 2400;
        for (int i = 0; i < 1200; ++i) rename_info->FileName[i] = L'a';
        if (SetFileInformationByHandle(h, FileRenameInfo, rename_info, sizeof(storage.bytes)) ||
            GetLastError() != ERROR_FILENAME_EXCED_RANGE || GetFileSize(h, 0) != 5) {
            out("fileinfo long rename failed\n"); ExitProcess(15);
        }
    }
    FILETIME ct, at, wt;
    if (!GetFileTime(h, &ct, &at, &wt) || (wt.dwLowDateTime == 0 && wt.dwHighDateTime == 0)) {
        out("fileinfo time failed\n"); ExitProcess(3);
    }
    {
        FILETIME unchanged = {0, 0}, special = {0xffffffffu, 0xffffffffu}, after;
        if (!SetFileTime(h, 0, &unchanged, &unchanged) || !GetFileTime(h, 0, 0, &after) ||
            CompareFileTime(&wt, &after) || SetFileTime(h, 0, 0, &special) ||
            GetLastError() != ERROR_CALL_NOT_IMPLEMENTED || !GetFileTime(h, 0, 0, &after) ||
            CompareFileTime(&wt, &after)) {
            out("fileinfo unchanged timestamps failed\n"); ExitProcess(16);
        }
    }
    {
        SYSTEMTIME sample = {2024, 1, 0, 2, 3, 4, 5, 123};
        FILETIME expected, access, write;
        WIN32_FILE_ATTRIBUTE_DATA attrs;
        BY_HANDLE_FILE_INFORMATION info;
        WIN32_FIND_DATAA found;
        FILE_BASIC_INFO basic;
        HANDLE find;
        if (!SystemTimeToFileTime(&sample, &expected) ||
            !SetFileTime(h, 0, &expected, &expected) ||
            !GetFileTime(h, 0, &access, &write) ||
            CompareFileTime(&expected, &access) || CompareFileTime(&expected, &write) ||
            !GetFileAttributesExA(path, GetFileExInfoStandard, &attrs) ||
            CompareFileTime(&expected, &attrs.ftLastAccessTime) ||
            CompareFileTime(&expected, &attrs.ftLastWriteTime) ||
            !GetFileInformationByHandle(h, &info) ||
            CompareFileTime(&expected, &info.ftLastAccessTime) ||
            CompareFileTime(&expected, &info.ftLastWriteTime) ||
            !GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof(basic)) ||
            basic.LastAccessTime.QuadPart != (((LONGLONG)expected.dwHighDateTime << 32) | expected.dwLowDateTime) ||
            basic.LastWriteTime.QuadPart != (((LONGLONG)expected.dwHighDateTime << 32) | expected.dwLowDateTime)) {
            out("fileinfo subsecond timestamp failed\n"); ExitProcess(17);
        }
        find = FindFirstFileA(path, &found);
        if (find == INVALID_HANDLE_VALUE || CompareFileTime(&expected, &found.ftLastAccessTime) ||
            CompareFileTime(&expected, &found.ftLastWriteTime)) {
            out("fileinfo find timestamp failed\n"); ExitProcess(18);
        }
        FindClose(find);
    }
    if (!FlushFileBuffers(h)) { out("fileinfo flush failed\n"); ExitProcess(4); }
    if (!LockFile(h, 0, 0, 5, 0) || !UnlockFile(h, 0, 0, 5, 0)) {
        out("fileinfo lock failed\n"); ExitProcess(5);
    }
    {
        BY_HANDLE_FILE_INFORMATION volume_info;
        DWORD serial = 0, need, got;
        char full[512];
        if (!GetFileInformationByHandle(h, &volume_info) || !volume_info.dwVolumeSerialNumber ||
            !GetVolumeInformationA("C:\\", 0, 0, &serial, 0, 0, 0, 0) ||
            volume_info.dwVolumeSerialNumber != serial) {
            out("fileinfo volume serial failed\n"); ExitProcess(23);
        }
        SetLastError(0);
        need = GetFinalPathNameByHandleA(h, full, 4, 0);
        if (need <= 4 || GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
            out("fileinfo final path sizing failed\n"); ExitProcess(24);
        }
        got = GetFinalPathNameByHandleA(h, full, sizeof(full), 0);
        if (!got || got + 1 != need || full[got] != 0) {
            out("fileinfo final path failed\n"); ExitProcess(25);
        }
    }
    if (SetFilePointer(h, 2, 0, FILE_BEGIN) != 2 || !SetEndOfFile(h)) {
        out("fileinfo truncate failed\n"); ExitProcess(6);
    }
    if (GetFileSize(h, 0) != 2) { out("fileinfo size failed\n"); ExitProcess(7); }
    {
        LARGE_INTEGER distance, position;
        distance.QuadPart = 0;
        if (SetFilePointer(h, 0, 0, 99) != INVALID_SET_FILE_POINTER ||
            GetLastError() != ERROR_INVALID_PARAMETER ||
            SetFilePointerEx(h, distance, &position, 99) ||
            GetLastError() != ERROR_INVALID_PARAMETER ||
            !SetFilePointerEx(h, distance, &position, FILE_CURRENT) || position.QuadPart != 2) {
            out("fileinfo invalid seek origin failed\n"); ExitProcess(12);
        }
        distance.QuadPart = -3;
        position.QuadPart = 0x1234;
        if (SetFilePointer(h, -3, 0, FILE_CURRENT) != INVALID_SET_FILE_POINTER ||
            GetLastError() != ERROR_NEGATIVE_SEEK ||
            SetFilePointerEx(h, distance, &position, FILE_CURRENT) ||
            GetLastError() != ERROR_NEGATIVE_SEEK || position.QuadPart != 0x1234 ||
            SetFilePointer(h, 0, 0, FILE_CURRENT) != 2) {
            out("fileinfo negative seek failed\n"); ExitProcess(19);
        }
        SetLastError(ERROR_ACCESS_DENIED);
        if (SetFilePointer(h, 0, 0, FILE_CURRENT) != 2 || GetLastError() != 0) {
            out("fileinfo seek error state failed\n"); ExitProcess(13);
        }
        distance.QuadPart = ((LONGLONG)1 << 32) + 1;
        if (SetFilePointerEx(h, distance, &position, FILE_BEGIN) &&
            position.QuadPart != distance.QuadPart) {
            out("fileinfo large seek truncated\n"); ExitProcess(14);
        }
    }

    WIN32_FILE_ATTRIBUTE_DATA fad;
    {
        static WCHAR long_path[1200];
        for (int i = 0; i < 1199; ++i) long_path[i] = L'a';
        fad.dwFileAttributes = 0x12345678;
        if (GetFileAttributesExA(path, GetFileExMaxInfoLevel, &fad) ||
            GetLastError() != ERROR_INVALID_PARAMETER || fad.dwFileAttributes != 0x12345678 ||
            GetFileAttributesExW(L"C:\\fileinfo.txt", GetFileExMaxInfoLevel, &fad) ||
            GetLastError() != ERROR_INVALID_PARAMETER || fad.dwFileAttributes != 0x12345678 ||
            GetFileAttributesExW(0, GetFileExInfoStandard, &fad) ||
            GetLastError() != ERROR_INVALID_PARAMETER ||
            GetFileAttributesExW(long_path, GetFileExInfoStandard, &fad) ||
            GetLastError() != ERROR_FILENAME_EXCED_RANGE) {
            out("fileinfo attributes validation failed\n"); ExitProcess(20);
        }
    }
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad) ||
        fad.nFileSizeLow != 2 || !(fad.dwFileAttributes & FILE_ATTRIBUTE_ARCHIVE) ||
        (fad.dwFileAttributes & FILE_ATTRIBUTE_NORMAL)) {
        out("fileinfo attrs ex failed\n"); ExitProcess(8);
    }
    BY_HANDLE_FILE_INFORMATION bhfi;
    if (!GetFileInformationByHandle(h, &bhfi) || bhfi.nFileSizeLow != 2) {
        out("fileinfo handle info failed\n"); ExitProcess(9);
    }
    CloseHandle(h);

    if (!SetFileAttributesA(path, FILE_ATTRIBUTE_READONLY) ||
        !(GetFileAttributesA(path) & FILE_ATTRIBUTE_READONLY)) {
        out("fileinfo readonly failed\n"); ExitProcess(10);
    }
    if (!SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL)) {
        out("fileinfo normal failed\n"); ExitProcess(11);
    }
    DeleteFileA(path);
    out("fileinfo ok\n");
    ExitProcess(0);
}
