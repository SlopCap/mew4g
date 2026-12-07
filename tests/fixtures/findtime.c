#include <windows.h>
#include <mmsystem.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static DWORD WINAPI timer_worker(void* unused) {
    (void)unused;
    HANDLE event = CreateEventA(0, FALSE, FALSE, 0);
    if (!event) return 1;
    for (int i = 0; i < 20; ++i) {
        UINT id = timeSetEvent(1, 0, (LPTIMECALLBACK)event, 0,
                               TIME_ONESHOT | TIME_CALLBACK_EVENT_SET);
        if (!id || WaitForSingleObject(event, 1000) != WAIT_OBJECT_0) {
            CloseHandle(event);
            return 1;
        }
    }
    CloseHandle(event);
    return 0;
}

void entry(void) {
    const char* a = "C:\\find_a.txt";
    const char* b = "C:\\find_b.txt";
    HANDLE f = CreateFileA(a, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (f == INVALID_HANDLE_VALUE) { out("find create failed\n"); ExitProcess(1); }
    CloseHandle(f);
    f = CreateFileA(b, GENERIC_WRITE, 0, 0, CREATE_ALWAYS, 0, 0);
    if (f == INVALID_HANDLE_VALUE) { out("find create failed\n"); ExitProcess(1); }
    CloseHandle(f);

    WIN32_FIND_DATAA data;
    HANDLE none = FindFirstFileExA("C:\\mew4g_no_such_match_*.xyz", FindExInfoStandard,
                                   &data, FindExSearchNameMatch, 0, 0);
    if (none != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_NOT_FOUND) {
        out("find empty enumeration failed\n"); ExitProcess(10);
    }
    WIN32_FIND_DATAW wide;
    if (FindFirstFileA("C:\\mew4g_missing_parent_7a42\\*", &data) != INVALID_HANDLE_VALUE ||
        GetLastError() != ERROR_PATH_NOT_FOUND ||
        FindFirstFileW(L"C:\\mew4g_missing_parent_7a42\\*", &wide) != INVALID_HANDLE_VALUE ||
        GetLastError() != ERROR_PATH_NOT_FOUND ||
        FindFirstFileA("C:\\find_a.txt\\*", &data) != INVALID_HANDLE_VALUE ||
        GetLastError() != ERROR_DIRECTORY ||
        FindFirstFileA("C:\\find_*.txt", NULL) != INVALID_HANDLE_VALUE ||
        GetLastError() != ERROR_INVALID_PARAMETER) {
        out("find parent path errors failed\n"); ExitProcess(25);
    }
    static WCHAR long_pattern[1200];
    for (int i = 0; i < 1199; ++i) long_pattern[i] = L'a';
    if (FindFirstFileW(0, &wide) != INVALID_HANDLE_VALUE || GetLastError() != ERROR_INVALID_PARAMETER ||
        FindFirstFileW(L"C:\\find_*.txt", 0) != INVALID_HANDLE_VALUE || GetLastError() != ERROR_INVALID_PARAMETER ||
        FindFirstFileW(long_pattern, &wide) != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILENAME_EXCED_RANGE ||
        FindFirstFileExA("C:\\find_*.txt", FindExInfoMaxInfoLevel, &data, FindExSearchNameMatch, 0, 0) != INVALID_HANDLE_VALUE ||
        GetLastError() != ERROR_INVALID_PARAMETER) {
        out("find invalid first failed\n"); ExitProcess(16);
    }
    {
        char old_cwd[512];
        DWORD old_len = GetCurrentDirectoryA(sizeof(old_cwd), old_cwd);
        HANDLE rel_file = INVALID_HANDLE_VALUE;
        HANDLE rel = INVALID_HANDLE_VALUE;
        if (old_len && old_len < sizeof(old_cwd) && SetCurrentDirectoryA("C:\\")) {
            rel_file = CreateFileA("C:\\find_rel.txt", GENERIC_WRITE, 0, 0,
                                   CREATE_ALWAYS, 0, 0);
            if (rel_file != INVALID_HANDLE_VALUE) {
                CloseHandle(rel_file);
                rel = FindFirstFileA("C:find_rel.txt", &data);
            }
            DeleteFileA("C:\\find_rel.txt");
            SetCurrentDirectoryA(old_cwd);
        }
        if (rel == INVALID_HANDLE_VALUE || lstrcmpiA(data.cFileName, "find_rel.txt")) {
            if (rel != INVALID_HANDLE_VALUE) FindClose(rel);
            out("find drive-relative failed\n"); ExitProcess(26);
        }
        FindClose(rel);
    }
    HANDLE match = FindFirstFileA("C:\\find_a??.txt", &data);
    if (match == INVALID_HANDLE_VALUE || lstrcmpiA(data.cFileName, "find_a.txt") || !FindClose(match)) {
        out("find question mark before dot failed\n"); ExitProcess(21);
    }
    match = FindFirstFileA("C:\\find_a.txt??", &data);
    if (match == INVALID_HANDLE_VALUE || lstrcmpiA(data.cFileName, "find_a.txt") || !FindClose(match)) {
        out("find question mark at end failed\n"); ExitProcess(22);
    }
    match = FindFirstFileA("C:\\find_a?txt", &data);
    if (match != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_NOT_FOUND) {
        if (match != INVALID_HANDLE_VALUE) FindClose(match);
        out("find question mark dot crossing failed\n"); ExitProcess(23);
    }
    match = FindFirstFileA("C:\\find_a.txt.*z", &data);
    if (match != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_NOT_FOUND) {
        if (match != INVALID_HANDLE_VALUE) FindClose(match);
        out("find missing extension suffix failed\n"); ExitProcess(24);
    }
    HANDLE find = FindFirstFileA("C:\\find_*.txt", &data);
    if (find == INVALID_HANDLE_VALUE) { out("find first failed\n"); ExitProcess(2); }
    HANDLE duplicate = NULL;
    if (CloseHandle(find) || GetLastError() != ERROR_INVALID_HANDLE ||
        DuplicateHandle(GetCurrentProcess(), find, GetCurrentProcess(), &duplicate, 0, FALSE,
                        DUPLICATE_SAME_ACCESS)) {
        out("find wrong handle operation failed\n"); ExitProcess(19);
    }
    if (FindNextFileA(find, 0) || GetLastError() != ERROR_INVALID_PARAMETER ||
        FindNextFileW(find, 0) || GetLastError() != ERROR_INVALID_PARAMETER) {
        out("find null next failed\n"); ExitProcess(17);
    }
    int count = 1;
    while (FindNextFileA(find, &data))
        count++;
    if (!FindClose(find) || FindClose(find) || GetLastError() != ERROR_INVALID_HANDLE) {
        out("find close validation failed\n"); ExitProcess(20);
    }
    if (count != 2) { out("find count failed\n"); ExitProcess(3); }
    DeleteFileA(a);
    DeleteFileA(b);

    SYSTEMTIME st1, st2;
    GetSystemTime(&st1);
    if (st1.wYear < 2020) { out("system time failed\n"); ExitProcess(4); }
    FILETIME ft, lft;
    if (!SystemTimeToFileTime(&st1, &ft)) { out("time convert failed\n"); ExitProcess(5); }
    if (!FileTimeToSystemTime(&ft, &st2) || st2.wYear != st1.wYear || st2.wDay != st1.wDay) {
        out("time roundtrip failed\n"); ExitProcess(6);
    }
    if (!FileTimeToLocalFileTime(&ft, &lft) || CompareFileTime(&ft, &ft) != 0) {
        out("file time failed\n"); ExitProcess(7);
    }
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    if (now.dwHighDateTime == 0 && now.dwLowDateTime == 0) {
        out("filetime now failed\n"); ExitProcess(8);
    }
    if (timeGetTime() == 0) { out("timeGetTime failed\n"); ExitProcess(9); }
    {
        struct { MMTIME t; DWORD guard[3]; } m = {0};
        TIMECAPS caps;
        m.guard[0] = 0x12345678; m.guard[1] = 0x9abcdef0; m.guard[2] = 0x76543210;
        if (timeGetSystemTime(&m.t, sizeof(m.t)) != TIMERR_NOERROR || m.t.wType != TIME_MS ||
            m.guard[0] != 0x12345678 || m.guard[1] != 0x9abcdef0 || m.guard[2] != 0x76543210 ||
            timeGetDevCaps(&caps, sizeof(caps)) != TIMERR_NOERROR ||
            timeGetDevCaps(NULL, sizeof(caps)) != TIMERR_NOCANDO ||
            timeGetDevCaps(&caps, sizeof(caps) - 1) != TIMERR_NOCANDO ||
            timeBeginPeriod(0) != TIMERR_NOCANDO || timeEndPeriod(caps.wPeriodMax + 1) != TIMERR_NOCANDO ||
            timeBeginPeriod(caps.wPeriodMin) != TIMERR_NOERROR ||
            timeEndPeriod(caps.wPeriodMin) != TIMERR_NOERROR ||
            timeKillEvent(0x7fffffff) != MMSYSERR_INVALPARAM) {
            out("multimedia timer bounds failed\n"); ExitProcess(18);
        }
    }
    {
        HANDLE event = CreateEventA(0, FALSE, FALSE, 0);
        if (!event) { out("multimedia timer event failed\n"); ExitProcess(26); }
        for (int i = 0; i < 32; ++i) {
            UINT id = timeSetEvent(2, 0, (LPTIMECALLBACK)event, 0,
                                   TIME_ONESHOT | TIME_CALLBACK_EVENT_SET);
            if (!id || WaitForSingleObject(event, 1000) != WAIT_OBJECT_0) {
                out("multimedia timer reuse failed\n"); ExitProcess(27);
            }
        }
        CloseHandle(event);
        HANDLE workers[4];
        for (int i = 0; i < 4; ++i) {
            workers[i] = CreateThread(0, 0, timer_worker, 0, 0, 0);
            if (!workers[i]) { out("timer worker create failed\n"); ExitProcess(30); }
        }
        for (int i = 0; i < 4; ++i) {
            DWORD result = 1;
            if (WaitForSingleObject(workers[i], 10000) != WAIT_OBJECT_0 ||
                !GetExitCodeThread(workers[i], &result) || result) {
                out("concurrent timer reuse failed\n"); ExitProcess(31);
            }
            CloseHandle(workers[i]);
        }
    }
    {
        TIME_ZONE_INFORMATION zone;
        DWORD status = GetTimeZoneInformation(&zone);
        FILETIME utc, local;
        GetSystemTimeAsFileTime(&utc);
        if (status == TIME_ZONE_ID_INVALID || !FileTimeToLocalFileTime(&utc, &local)) {
            out("time zone query failed\n"); ExitProcess(28);
        }
        LONGLONG utc_ticks = ((ULONGLONG)utc.dwHighDateTime << 32) | utc.dwLowDateTime;
        LONGLONG local_ticks = ((ULONGLONG)local.dwHighDateTime << 32) | local.dwLowDateTime;
        LONG bias = zone.Bias + (status == TIME_ZONE_ID_DAYLIGHT ? zone.DaylightBias : zone.StandardBias);
        if (utc_ticks - local_ticks != (LONGLONG)bias * (60LL * 10000000LL)) {
            out("time zone bias failed\n"); ExitProcess(29);
        }
    }
    {
        SYSTEMTIME st = {2024, 2, 0, 29, 23, 59, 59, 0}, round;
        WORD date = 0, time = 0;
        FILETIME value, again;
        if (!SystemTimeToFileTime(&st, &value) || !FileTimeToDosDateTime(&value, &date, &time) ||
            !DosDateTimeToFileTime(date, time, &again) || !FileTimeToSystemTime(&again, &round) ||
            round.wYear != 2024 || round.wMonth != 2 || round.wDay != 29 ||
            round.wHour != 23 || round.wMinute != 59 || round.wSecond != 58) {
            out("time dos roundtrip failed\n"); ExitProcess(12);
        }
        if (DosDateTimeToFileTime((WORD)((44 << 9) | (2 << 5) | 30), 0, &again) ||
            GetLastError() != ERROR_INVALID_PARAMETER ||
            DosDateTimeToFileTime(0x21, (WORD)(31 << 11), &again)) {
            out("time invalid dos date failed\n"); ExitProcess(13);
        }
        st.wDay = 30;
        if (SystemTimeToFileTime(&st, &again) || GetLastError() != ERROR_INVALID_PARAMETER) {
            out("time invalid system date failed\n"); ExitProcess(14);
        }
        st.wYear = 1969; st.wMonth = 12; st.wDay = 31;
        st.wHour = 23; st.wMinute = 59; st.wSecond = 59;
        if (!SystemTimeToFileTime(&st, &value) || !FileTimeToSystemTime(&value, &round) ||
            round.wYear != 1969 || round.wSecond != 59 || FileTimeToDosDateTime(&value, &date, &time)) {
            out("time epoch or dos range failed\n"); ExitProcess(15);
        }
    }

    {
        TIME_ZONE_INFORMATION tz = {0};
        SYSTEMTIME date = {2020, 7, 0, 1, 12, 0, 0, 123};
        tz.Bias = 300;
        tz.DaylightBias = -60;
        tz.DaylightDate.wYear = 2020; tz.DaylightDate.wMonth = 3;
        tz.DaylightDate.wDay = 8; tz.DaylightDate.wHour = 2;
        tz.StandardDate.wYear = 2020; tz.StandardDate.wMonth = 11;
        tz.StandardDate.wDay = 1; tz.StandardDate.wHour = 2;
        if (!SystemTimeToTzSpecificLocalTime(&tz, &date, &date) ||
            date.wHour != 8 || date.wMilliseconds != 123) {
            out("time zone absolute rule or alias failed\n"); ExitProcess(11);
        }
    }

    out("findtime ok\n");
    ExitProcess(0);
}
