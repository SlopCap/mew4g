#include "win32/kernel32/internal.h"

extern "C" {

// ---------------------------------------------------------------------------
// Console, pipes and processes
// ---------------------------------------------------------------------------

BOOL MEW4GAPI AllocConsole(void) {
    return TRUE_;
}

BOOL MEW4GAPI FreeConsole(void) {
    return TRUE_;
}

BOOL MEW4GAPI AttachConsole(u32 process_id) {
    // The guest only ever sees its own process (no parent console, no other
    // process to attach to), so this always fails like a Windows process with
    // no console. ERROR_INVALID_HANDLE is what Windows reports in that case.
    (void)process_id;
    teb_set_last_error(ERROR_INVALID_HANDLE);
    return FALSE_;
}

u32 MEW4GAPI GetConsoleWindow(void) {
    return 0;
}

BOOL MEW4GAPI WriteConsoleA(u32 h, const void* buf, u32 chars, u32* written, void* res) {
    (void)res;
    return WriteFile(h, buf, chars, written, nullptr);
}

BOOL MEW4GAPI WriteConsoleW(u32 h, const u16* buf, u32 chars, u32* written, void* res) {
    (void)res;
    if (!buf) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    // Console output is UTF-8 on the host side; convert before writing.
    usize bytes = (usize)chars * 4 + 1;
    char* tmp = (char*)malloc(bytes);
    if (!tmp)
        return FALSE_;
    i32 n = utf16_to_utf8(buf, (i32)chars, tmp, (i32)bytes);
    u32 out = 0;
    BOOL ok = WriteFile(h, tmp, n > 0 ? (u32)n : 0, &out, nullptr);
    free(tmp);
    if (written)
        *written = ok ? chars : 0;
    return ok;
}

BOOL MEW4GAPI ReadConsoleA(u32 h, void* buf, u32 chars, u32* read, void* res) {
    (void)res;
    if (!buf) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    u8* dst = (u8*)buf;
    u32 total = 0;
    while (total < chars) {
        u32 got = 0;
        if (!ReadFile(h, dst + total, 1, &got, nullptr)) {
            if (total > 0)
                break;
            if (read) *read = 0;
            return FALSE_;
        }
        if (got == 0)
            break;
        total += got;
        if (dst[total - 1] == '\n')
            break;
    }
    if (read)
        *read = total;
    return TRUE_;
}

BOOL MEW4GAPI ReadConsoleW(u32 h, u16* buf, u32 chars, u32* read, void* res) {
    (void)res;
    if (!buf) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    char tmp[1024];
    u32 want = chars < sizeof(tmp) ? chars : (u32)sizeof(tmp) - 1;
    u32 got = 0;
    if (!ReadConsoleA(h, tmp, want, &got, nullptr))
        return FALSE_;
    tmp[got] = 0;
    i32 n = utf8_to_utf16(tmp, -1, buf, (i32)chars);
    if (read)
        *read = n > 0 ? (u32)n : 0;
    return TRUE_;
}

BOOL MEW4GAPI ReadConsoleInputA(u32 h, void* records, u32 count, u32* read) {
    (void)h; (void)records; (void)count;
    if (read)
        *read = 0;
    return TRUE_;
}

BOOL MEW4GAPI ReadConsoleInputW(u32 h, void* records, u32 count, u32* read) {
    return ReadConsoleInputA(h, records, count, read);
}

BOOL MEW4GAPI PeekConsoleInputA(u32 h, void* records, u32 count, u32* read) {
    (void)h; (void)records; (void)count;
    if (read)
        *read = 0;
    return TRUE_;
}

BOOL MEW4GAPI GetNumberOfConsoleInputEvents(u32 h, u32* count) {
    (void)h;
    if (count)
        *count = 0;
    return TRUE_;
}

BOOL MEW4GAPI GetConsoleScreenBufferInfo(u32 h, CONSOLE_SCREEN_BUFFER_INFO_* info) {
    (void)h;
    if (!info)
        return FALSE_;
    info->dwSize.X = 80;
    info->dwSize.Y = 300;
    info->dwCursorPosition.X = 0;
    info->dwCursorPosition.Y = 0;
    info->wAttributes = 7;
    info->srWindow.Left = 0;
    info->srWindow.Top = 0;
    info->srWindow.Right = 79;
    info->srWindow.Bottom = 24;
    info->dwMaximumWindowSize.X = 120;
    info->dwMaximumWindowSize.Y = 50;
    return TRUE_;
}

BOOL MEW4GAPI SetConsoleScreenBufferSize(u32 h, u32 size) {
    (void)h; (void)size;
    return TRUE_;
}

BOOL MEW4GAPI SetConsoleTextAttribute(u32 h, u16 attr) {
    (void)h; (void)attr;
    return TRUE_;
}

BOOL MEW4GAPI SetConsoleTitleW(const u16* title) {
    (void)title;
    return TRUE_;
}

BOOL MEW4GAPI SetConsoleWindowInfo(u32 h, BOOL absolute, const SMALL_RECT_* rect) {
    (void)h; (void)absolute; (void)rect;
    return TRUE_;
}

BOOL MEW4GAPI Beep(u32 freq, u32 duration) {
    (void)freq; (void)duration;
    return TRUE_;
}

BOOL MEW4GAPI SetLocalTime(const SYSTEMTIME* t) {
    (void)t;
    return TRUE_;
}


} // extern "C"
