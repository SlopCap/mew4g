// Exercises the Win32 service-layer surface a game uses around its HTTP
// backend and diagnostics:
//   - WinHTTP: synchronous request/response, WinHttpWriteData, option queries,
//     and an asynchronous request driven entirely by WINHTTP_CALLBACK_STATUS_*
//     notifications (plus the REQUEST_ERROR path).
//   - getnameinfo with Windows NI_* flags.
//   - RegisterEventSourceA / ReportEventA / DeregisterEventSource.
//   - OpenThread(GetCurrentThreadId()).
//   - mmioCreateChunk for RIFF and LIST chunks.
//
// WinHTTP talks to tests/fixtures/fake_libcurl.c, installed by services.sh.
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <winhttp.h>
#include <mmsystem.h>
#include <iphlpapi.h>
#include <winsvc.h>

#define BODY_SIZE 16384

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static void fail(const char* what, unsigned code) {
    out(what);
    out("\n");
    ExitProcess(code);
}

static int body_pattern_ok(const unsigned char* p, unsigned n) {
    for (unsigned i = 0; i < n; i++) {
        if (p[i] != (unsigned char)((i * 7) & 0xff))
            return 0;
    }
    return 1;
}

// ── WinHTTP ──────────────────────────────────────────────────────────────

static HINTERNET g_request;
static int g_ctx_marker;
static int g_expect_error;
static int g_error_seen;
static int g_failed;
static int g_created;
static int g_send_complete;
static int g_headers;
static int g_data;
static int g_reads;
static int g_closing;
static unsigned char g_body[BODY_SIZE];
static DWORD g_total;
static DWORD g_error_result;
static DWORD g_error_code;

static void CALLBACK http_cb(HINTERNET h, DWORD_PTR context, DWORD status,
                             void* info, DWORD len) {
    switch (status) {
    case WINHTTP_CALLBACK_STATUS_HANDLE_CREATED:
        g_created++;
        break;

    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        g_send_complete++;
        if (h != g_request)
            g_failed = 1;
        if (context != (DWORD_PTR)&g_ctx_marker)
            g_failed = 2;
        if (!WinHttpReceiveResponse(h, 0))
            g_failed = 3;
        break;

    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: {
        g_headers++;
        DWORD code = 0, size = sizeof(code);
        if (!WinHttpQueryHeaders(h,
                                 WINHTTP_QUERY_STATUS_CODE |
                                     WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &code, &size,
                                 WINHTTP_NO_HEADER_INDEX) ||
            code != 200) {
            g_failed = 4;
            break;
        }
        if (!WinHttpQueryDataAvailable(h, 0))
            g_failed = 5;
        break;
    }

    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE: {
        g_data++;
        DWORD avail = info ? *(DWORD*)info : 0;
        DWORD take = avail < 1024 ? avail : 1024;
        if (take == 0)
            take = 1; // still issue one read so READ_COMPLETE reports EOF
        if (!WinHttpReadData(h, g_body + g_total, take, 0))
            g_failed = 6;
        break;
    }

    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE: {
        g_reads++;
        if (info != g_body + g_total) {
            g_failed = 7;
            break;
        }
        if (len) {
            if (g_total + len > sizeof(g_body)) {
                g_failed = 8;
                break;
            }
            g_total += len;
            if (!WinHttpQueryDataAvailable(h, 0))
                g_failed = 9;
        } else {
            if (!WinHttpCloseHandle(h))
                g_failed = 10;
            g_request = 0;
        }
        break;
    }

    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
        g_closing++;
        break;

    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR: {
        WINHTTP_ASYNC_RESULT* result = (WINHTTP_ASYNC_RESULT*)info;
        if (!result) {
            g_failed = 11;
            break;
        }
        g_error_result = result->dwResult;
        g_error_code = result->dwError;
        if (g_expect_error) {
            g_error_seen = 1;
            WinHttpCloseHandle(h);
            g_request = 0;
        } else {
            g_failed = 12;
        }
        break;
    }

    default:
        break;
    }
}

static void test_winhttp_redirects(void) {
    HINTERNET session = WinHttpOpen(L"test", WINHTTP_ACCESS_TYPE_NO_PROXY, 0, 0, 0);
    HINTERNET connect = session ? WinHttpConnect(session, L"example.test", 80, 0) : 0;
    HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", L"/redirect-http", 0, 0, 0, 0) : 0;
    if (!request || !WinHttpSendRequest(request, 0, 0, 0, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, 0))
        fail("services http redirect failed", 60);
    WinHttpCloseHandle(request);
    request = WinHttpOpenRequest(connect, L"GET", L"/redirect-downgrade", 0, 0, 0, WINHTTP_FLAG_SECURE);
    if (!request || !WinHttpSendRequest(request, 0, 0, 0, 0, 0, 0) ||
        WinHttpReceiveResponse(request, 0) || GetLastError() != ERROR_WINHTTP_SECURE_FAILURE)
        fail("services https downgrade accepted", 61);
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
}

static void test_winhttp_sync(void) {
    HINTERNET session = WinHttpOpen(L"mew4g-services",
                                    WINHTTP_ACCESS_TYPE_NO_PROXY, 0, 0, 0);
    if (!session)
        fail("services winhttp open failed", 20);
    HINTERNET connect = WinHttpConnect(session, L"127.0.0.1", 18080, 0);
    if (!connect)
        fail("services winhttp connect failed", 21);

    HINTERNET request = WinHttpOpenRequest(connect, L"GET", L"/sync", 0, 0, 0, 0);
    if (!request)
        fail("services winhttp request failed", 22);

    wchar_t url[128];
    DWORD url_len = sizeof(url);
    if (!WinHttpQueryOption(request, WINHTTP_OPTION_URL, url, &url_len) ||
        lstrcmpW(url, L"http://127.0.0.1:18080/sync"))
        fail("services winhttp URL option failed", 23);

    // The async sample assigns its callback context with SetOption and passes
    // 0 to SendRequest; both the request and QueryOption must keep it.
    void* context = &g_ctx_marker;
    if (!WinHttpSetOption(request, WINHTTP_OPTION_CONTEXT_VALUE, &context,
                          sizeof(context)))
        fail("services winhttp context option failed", 24);
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        fail("services winhttp send failed", 25);

    DWORD got_context = 0, got_len = sizeof(got_context);
    if (!WinHttpQueryOption(request, WINHTTP_OPTION_CONTEXT_VALUE, &got_context,
                            &got_len) ||
        got_context != (DWORD)(DWORD_PTR)&g_ctx_marker)
        fail("services winhttp context query failed", 26);

    if (!WinHttpReceiveResponse(request, 0))
        fail("services winhttp receive failed", 27);

    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(request,
                             WINHTTP_QUERY_STATUS_CODE |
                                 WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &size,
                             WINHTTP_NO_HEADER_INDEX) ||
        status != 200)
        fail("services winhttp status query failed", 28);

    DWORD content_length = 0;
    size = sizeof(content_length);
    if (!WinHttpQueryHeaders(request,
                             WINHTTP_QUERY_CONTENT_LENGTH |
                                 WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &content_length,
                             &size, WINHTTP_NO_HEADER_INDEX) ||
        content_length != BODY_SIZE)
        fail("services winhttp length query failed", 29);

    DWORD available = 0;
    if (!WinHttpQueryDataAvailable(request, &available) ||
        available != BODY_SIZE)
        fail("services winhttp data available failed", 30);

    unsigned char head[64];
    DWORD read = 0;
    if (!WinHttpReadData(request, head, sizeof(head), &read) ||
        read != sizeof(head) || !body_pattern_ok(head, read))
        fail("services winhttp read failed", 31);
    if (!WinHttpCloseHandle(request))
        fail("services winhttp close failed", 32);

    // POST with optional data plus a WinHttpWriteData chunk.
    request = WinHttpOpenRequest(connect, L"POST", L"/post", 0, 0, 0, 0);
    if (!request ||
        !WinHttpSendRequest(request, L"Content-Type: text/plain\r\n", (DWORD)-1,
                            (void*)"a", 1, 3, 0))
        fail("services winhttp post failed", 33);
    DWORD written = 0;
    if (!WinHttpWriteData(request, "bc", 2, &written) || written != 2)
        fail("services winhttp write failed", 34);
    if (!WinHttpReceiveResponse(request, 0))
        fail("services winhttp post response failed", 35);
    if (!WinHttpCloseHandle(request))
        fail("services winhttp post close failed", 37);

    if (!WinHttpCloseHandle(connect) || !WinHttpCloseHandle(session))
        fail("services winhttp sync close failed", 36);
}

static void test_winhttp_async(void) {
    g_created = g_send_complete = g_headers = g_data = g_reads = g_closing = 0;
    g_failed = 0;
    g_total = 0;
    g_error_seen = 0;
    g_error_result = g_error_code = 0;

    HINTERNET session = WinHttpOpen(L"mew4g-services-async",
                                    WINHTTP_ACCESS_TYPE_NO_PROXY, 0, 0,
                                    WINHTTP_FLAG_ASYNC);
    if (!session)
        fail("services winhttp async open failed", 40);
    if (WinHttpSetStatusCallback(session,
                                 (WINHTTP_STATUS_CALLBACK)http_cb,
                                 WINHTTP_CALLBACK_FLAG_ALL_NOTIFICATIONS,
                                 0) == WINHTTP_INVALID_STATUS_CALLBACK)
        fail("services winhttp callback failed", 41);

    HINTERNET connect = WinHttpConnect(session, L"127.0.0.1", 18080, 0);
    if (!connect)
        fail("services winhttp async connect failed", 42);
    HINTERNET request = WinHttpOpenRequest(connect, L"GET", L"/async", 0, 0, 0, 0);
    if (!request)
        fail("services winhttp async request failed", 43);

    void* context = &g_ctx_marker;
    if (!WinHttpSetOption(request, WINHTTP_OPTION_CONTEXT_VALUE, &context,
                          sizeof(context)))
        fail("services winhttp async context failed", 44);

    g_request = request;
    g_expect_error = 0;
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        fail("services winhttp async send failed", 45);
    if (GetLastError() != ERROR_IO_PENDING)
        fail("services winhttp async send not pending", 46);
    if (g_failed)
        fail("services winhttp async callback failed", 47);
    if (g_created < 2 || g_send_complete != 1 || g_headers != 1 ||
        g_data < 2 || g_reads < 2 || g_closing != 1)
        fail("services winhttp async notification counts failed", 48);
    if (g_request != 0)
        fail("services winhttp async request not closed", 49);
    if (g_total != BODY_SIZE || !body_pattern_ok(g_body, BODY_SIZE))
        fail("services winhttp async body failed", 50);

    // The stub fails any URL containing "/fail"; ReceiveResponse must report
    // it through REQUEST_ERROR instead of returning FALSE.
    HINTERNET fail_connect = WinHttpConnect(session, L"127.0.0.1", 18080, 0);
    HINTERNET fail_request = fail_connect
                                 ? WinHttpOpenRequest(fail_connect, L"GET",
                                                      L"/fail", 0, 0, 0, 0)
                                 : 0;
    if (!fail_request)
        fail("services winhttp async error request failed", 51);
    context = &g_ctx_marker;
    if (!WinHttpSetOption(fail_request, WINHTTP_OPTION_CONTEXT_VALUE, &context,
                          sizeof(context)))
        fail("services winhttp async error context failed", 52);

    g_request = fail_request;
    g_expect_error = 1;
    if (!WinHttpSendRequest(fail_request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                            WINHTTP_NO_REQUEST_DATA, 0, 0, 0))
        fail("services winhttp async error send failed", 53);
    if (GetLastError() != ERROR_IO_PENDING ||
        !g_error_seen ||
        g_error_result != 1 /* WinHttpReceiveResponse */ ||
        g_error_code != ERROR_WINHTTP_CANNOT_CONNECT)
        fail("services winhttp async request error failed", 54);
    g_expect_error = 0;

    if (!WinHttpCloseHandle(fail_connect) || !WinHttpCloseHandle(connect) ||
        !WinHttpCloseHandle(session))
        fail("services winhttp async close failed", 55);
}

// ── getnameinfo ──────────────────────────────────────────────────────────

static void test_getnameinfo(void) {
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(8080);
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");

    char host[64];
    char service[32];
    int rc = getnameinfo((struct sockaddr*)&addr, sizeof(addr), host,
                         sizeof(host), service, sizeof(service),
                         NI_NUMERICHOST | NI_NUMERICSERV);
    if (rc != 0 || lstrcmpA(host, "127.0.0.1") ||
        lstrcmpA(service, "8080"))
        fail("services getnameinfo failed", 60);

    // Windows reports a bad address through WSAEFAULT rather than EAI_*.
    if (getnameinfo(0, 0, host, sizeof(host), service, sizeof(service),
                    NI_NUMERICHOST) != WSAEFAULT)
        fail("services getnameinfo error mapping failed", 61);
}

// ── Event logging ────────────────────────────────────────────────────────

static HANDLE g_event_race_source;
static volatile LONG g_event_race_stop;
static volatile LONG g_event_race_reports;

static DWORD WINAPI event_race_worker(void* arg) {
    (void)arg;
    const char* strings[1] = {"detail"};
    while (!InterlockedCompareExchange(&g_event_race_stop, 0, 0)) {
        ReportEventA(g_event_race_source, EVENTLOG_INFORMATION_TYPE, 0, 1000, 0, 1, 0,
                     strings, 0);
        InterlockedIncrement(&g_event_race_reports);
    }
    return 0;
}

static void test_event_log(void) {
    if (RegisterEventSourceA(0, 0))
        fail("services event source NULL source accepted", 70);

    HANDLE source = RegisterEventSourceA(0, "mew4g-services");
    if (!source)
        fail("services event source registration failed", 71);

    const char* strings[1] = {"detail"};
    if (!ReportEventA(source, EVENTLOG_INFORMATION_TYPE, 0, 1000, 0, 1, 0,
                      strings, 0))
        fail("services event report failed", 72);
    if (!DeregisterEventSource(source))
        fail("services event source deregister failed", 73);
    if (DeregisterEventSource(source))
        fail("services event source double deregister accepted", 74);
    if (ReportEventA(source, EVENTLOG_INFORMATION_TYPE, 0, 1000, 0, 1, 0,
                     strings, 0))
        fail("services event report after deregister accepted", 75);

    /* Reporting from another thread while the source is deregistered must not
     * touch the freed source object. */
    g_event_race_source = RegisterEventSourceA(0, "mew4g-race");
    if (!g_event_race_source)
        fail("services race source registration failed", 76);
    g_event_race_stop = 0;
    g_event_race_reports = 0;
    HANDLE reporter = CreateThread(0, 0, event_race_worker, 0, 0, 0);
    if (!reporter)
        fail("services race reporter create failed", 77);
    Sleep(20);
    if (!DeregisterEventSource(g_event_race_source))
        fail("services race deregister failed", 78);
    InterlockedExchange(&g_event_race_stop, 1);
    if (WaitForSingleObject(reporter, 2000) != WAIT_OBJECT_0)
        fail("services race reporter hung", 79);
    CloseHandle(reporter);
    if (!g_event_race_reports)
        fail("services race reporter did not report", 80);
}

// ── OpenThread ───────────────────────────────────────────────────────────

static void test_open_thread(void) {
    DWORD id = GetCurrentThreadId();
    HANDLE thread = OpenThread(THREAD_QUERY_INFORMATION, FALSE, id);
    if (!thread)
        fail("services OpenThread failed", 80);
    if (GetThreadId(thread) != id)
        fail("services OpenThread wrong thread", 81);
    if (!CloseHandle(thread))
        fail("services OpenThread close failed", 82);

    SetLastError(0);
    if (OpenThread(THREAD_QUERY_INFORMATION, FALSE, 0x7ffffff0u) ||
        GetLastError() != ERROR_INVALID_PARAMETER)
        fail("services OpenThread missing thread accepted", 83);
}

// ── mmioCreateChunk ──────────────────────────────────────────────────────

static void read_chunk_header(const char* path, unsigned fourcc,
                              unsigned type) {
    HMMIO h = mmioOpenA((char*)path, 0, MMIO_READ);
    if (!h)
        fail("services mmio reopen failed", 90);
    unsigned char bytes[16];
    if (mmioRead(h, (char*)bytes, sizeof(bytes)) != sizeof(bytes) ||
        bytes[0] != (unsigned char)fourcc || bytes[1] != (unsigned char)(fourcc >> 8) ||
        bytes[2] != (unsigned char)(fourcc >> 16) ||
        bytes[3] != (unsigned char)(fourcc >> 24) ||
        bytes[4] != 8 || bytes[5] != 0 || bytes[6] != 0 || bytes[7] != 0 ||
        bytes[8] != (unsigned char)type || bytes[9] != (unsigned char)(type >> 8) ||
        bytes[10] != (unsigned char)(type >> 16) ||
        bytes[11] != (unsigned char)(type >> 24) ||
        bytes[12] != 'd' || bytes[13] != 'a' || bytes[14] != 't' ||
        bytes[15] != 'a')
        fail("services mmio chunk header failed", 91);
    mmioClose(h, 0);
}

static void test_mmio_create_chunk(void) {
    char riff_path[] = "C:\\services_riff.dat";
    HMMIO h = mmioOpenA(riff_path, 0, MMIO_WRITE | MMIO_CREATE);
    if (!h)
        fail("services mmio create failed", 92);

    MMCKINFO chunk;
    memset(&chunk, 0, sizeof(chunk));
    chunk.fccType = mmioFOURCC('W', 'A', 'V', 'E');
    chunk.cksize = 8;
    if (mmioCreateChunk(h, &chunk, MMIO_CREATERIFF) != MMSYSERR_NOERROR ||
        chunk.ckid != mmioFOURCC('R', 'I', 'F', 'F') ||
        chunk.dwDataOffset != 12)
        fail("services mmioCreateChunk RIFF failed", 93);
    if (mmioWrite(h, "data", 4) != 4 || mmioAscend(h, &chunk, 0) != 0 ||
        mmioClose(h, 0) != 0)
        fail("services mmio RIFF content failed", 94);
    read_chunk_header(riff_path, mmioFOURCC('R', 'I', 'F', 'F'),
                      mmioFOURCC('W', 'A', 'V', 'E'));
    DeleteFileA(riff_path);

    char list_path[] = "C:\\services_list.dat";
    h = mmioOpenA(list_path, 0, MMIO_WRITE | MMIO_CREATE);
    if (!h)
        fail("services mmio list create failed", 95);
    memset(&chunk, 0, sizeof(chunk));
    chunk.fccType = mmioFOURCC('I', 'N', 'F', 'O');
    chunk.cksize = 8;
    if (mmioCreateChunk(h, &chunk, MMIO_CREATELIST) != MMSYSERR_NOERROR ||
        chunk.ckid != mmioFOURCC('L', 'I', 'S', 'T') ||
        chunk.dwDataOffset != 12)
        fail("services mmioCreateChunk LIST failed", 96);
    if (mmioWrite(h, "data", 4) != 4 || mmioAscend(h, &chunk, 0) != 0 ||
        mmioClose(h, 0) != 0)
        fail("services mmio LIST content failed", 97);
    read_chunk_header(list_path, mmioFOURCC('L', 'I', 'S', 'T'),
                      mmioFOURCC('I', 'N', 'F', 'O'));
    DeleteFileA(list_path);

    h = mmioOpenA(riff_path, 0, MMIO_WRITE | MMIO_CREATE);
    if (!h)
        fail("services mmio read-only setup failed", 98);
    mmioClose(h, 0);
    h = mmioOpenA(riff_path, 0, MMIO_READ);
    memset(&chunk, 0, sizeof(chunk));
    if (!h || mmioCreateChunk(h, &chunk, MMIO_CREATERIFF) != MMIOERR_CANNOTWRITE ||
        mmioClose(h, 0) != 0)
        fail("services mmio read-only accepted", 99);
    DeleteFileA(riff_path);
}

static DWORD WINAPI scm_lock_worker(void* param) {
    SC_HANDLE scm = (SC_HANDLE)param;
    SC_HANDLE lock = LockServiceDatabase(scm);
    if (lock) {
        UnlockServiceDatabase(lock);
        return 1;
    }
    return GetLastError() == ERROR_SERVICE_DATABASE_LOCKED ? 0 : 2;
}

static VOID WINAPI test_service_handler(DWORD control) {
    (void)control;
}

static void test_service_config(void) {
    SC_HANDLE scm = OpenSCManagerA(0, 0, SC_MANAGER_ALL_ACCESS);
    if (!scm) fail("service config scm open", 113);
    char deps[] = "depA\0depB\0";
    SC_HANDLE svc = CreateServiceA(scm, "Mew4gTestSvc", "Mew4g Test Service",
                                   SC_MANAGER_CREATE_SERVICE, SERVICE_WIN32_OWN_PROCESS,
                                   SERVICE_DEMAND_START, SERVICE_ERROR_NORMAL,
                                   "C:\\Mew4gTestSvc.exe", 0, 0, deps, 0, 0);
    if (!svc) fail("service config create", 114);
    BYTE buffer[1024];
    DWORD needed = 0;
    if (QueryServiceConfigA(svc, (LPQUERY_SERVICE_CONFIGA)buffer, sizeof(buffer), &needed)) {
        QUERY_SERVICE_CONFIGA* cfg = (QUERY_SERVICE_CONFIGA*)buffer;
        const char* d = cfg->lpDependencies;
        if (lstrcmpA(d, "depA") != 0 || lstrcmpA(d + 5, "depB") != 0 ||
            d[9] != 0 || d[10] != 0)
            fail("service config dependencies", 115);
    } else {
        fail("service config query", 116);
    }
    WCHAR wbuffer[1024];
    needed = 0;
    if (QueryServiceConfigW(svc, (LPQUERY_SERVICE_CONFIGW)wbuffer, sizeof(wbuffer), &needed)) {
        QUERY_SERVICE_CONFIGW* cfg = (QUERY_SERVICE_CONFIGW*)wbuffer;
        const WCHAR* d = cfg->lpDependencies;
        if (lstrcmpW(d, L"depA") != 0 || lstrcmpW(d + 5, L"depB") != 0 ||
            d[9] != 0 || d[10] != 0)
            fail("service config wide dependencies", 117);
    } else {
        fail("service config wide query", 118);
    }
    SERVICE_STATUS_HANDLE status = RegisterServiceCtrlHandlerA("Mew4gTestSvc", test_service_handler);
    if (!status || !CloseServiceHandle((SC_HANDLE)status)) fail("service status handle close", 119);
    if (!DeleteService(svc) || !CloseServiceHandle(svc)) fail("service config delete", 120);
    CloseServiceHandle(scm);
}

static void test_scm_lock(void) {
    SC_HANDLE scm = OpenSCManagerA(0, 0, SC_MANAGER_ALL_ACCESS);
    if (!scm) fail("scm open failed", 108);
    SC_HANDLE lock = LockServiceDatabase(scm);
    if (!lock) fail("scm lock failed", 109);

    HANDLE thread = CreateThread(0, 0, scm_lock_worker, scm, 0, 0);
    DWORD code = 99;
    if (!thread || WaitForSingleObject(thread, 5000) ||
        !GetExitCodeThread(thread, &code) || code)
        fail("scm lock not exclusive", 110);
    CloseHandle(thread);

    if (!UnlockServiceDatabase(lock)) fail("scm unlock failed", 111);
    lock = LockServiceDatabase(scm);
    SC_HANDLE nested = LockServiceDatabase(scm);
    if (!lock || !nested || !UnlockServiceDatabase(nested) || !UnlockServiceDatabase(lock))
        fail("scm recursive lock", 112);
    CloseServiceHandle(scm);
}

void entry(void) {
    {
        typedef HRESULT (WINAPI *OpenAvi)(void**, const char*, UINT, void*);
        HMODULE avi = LoadLibraryA("avifil32.dll");
        OpenAvi open_avi = avi ? (OpenAvi)GetProcAddress(avi, "AVIFileOpenA") : 0;
        void* file = (void*)1;
        if (!open_avi || open_avi(&file, "C:\\mew4g_missing_avi_file.avi", 0, 0) != (HRESULT)0x8004406f || file)
            fail("avi missing file", 108);
    }
    {
        typedef HANDLE (WINAPI *CreateIcmp)(void);
        typedef BOOL (WINAPI *CloseIcmp)(HANDLE);
        typedef DWORD (WINAPI *SendIcmp)(HANDLE, DWORD, void*, WORD, void*, void*, DWORD, DWORD);
        HMODULE dll = LoadLibraryA("iphlpapi.dll");
        CreateIcmp create = (CreateIcmp)GetProcAddress(dll, "IcmpCreateFile");
        CloseIcmp close_icmp = (CloseIcmp)GetProcAddress(dll, "IcmpCloseHandle");
        SendIcmp send_icmp = (SendIcmp)GetProcAddress(dll, "IcmpSendEcho");
        typedef ULONG (WINAPI *Adapters)(ULONG, ULONG, void*, IP_ADAPTER_ADDRESSES*, ULONG*);
        Adapters adapters = (Adapters)GetProcAddress(dll, "GetAdaptersAddresses");
        if (!create || !close_icmp || !send_icmp || !adapters) fail("icmp exports", 100);
        ULONG needed = 0;
        ULONG ar = adapters(AF_INET, 0, 0, 0, &needed);
        if (ar == ERROR_BUFFER_OVERFLOW) {
            BYTE adapter_buf[2048];
            ULONG cap = sizeof(adapter_buf);
            IP_ADAPTER_ADDRESSES* a = (IP_ADAPTER_ADDRESSES*)adapter_buf;
            if (needed > cap || adapters(AF_INET, 0, 0, a, &cap) || !a->AdapterName ||
                !a->FirstUnicastAddress || a->IfIndex != 1 ||
                a->FirstUnicastAddress->Address.lpSockaddr->sa_family != AF_INET ||
                !a->DnsSuffix || *a->DnsSuffix ||
                a->FirstUnicastAddress->OnLinkPrefixLength == 0 ||
                a->FirstUnicastAddress->OnLinkPrefixLength > 32)
                fail("adapter addresses", 105);
            cap = sizeof(adapter_buf);
            if (adapters(AF_INET, 1, 0, a, &cap) || a->FirstUnicastAddress)
                fail("adapter skip unicast", 106);
        } else if (ar != ERROR_NO_DATA) fail("adapter sizing", 107);
        BYTE reply[64];
        if (send_icmp((HANDLE)123, 0x0100007f, "hi", 2, 0, reply, sizeof(reply), 100) ||
            GetLastError() != ERROR_INVALID_HANDLE) fail("icmp invalid handle", 101);
        HANDLE h = create();
        if (h != INVALID_HANDLE_VALUE) {
            if (send_icmp(h, 0x0100007f, "hi", 2, 0, reply, 28, 100) ||
                GetLastError() != ERROR_INSUFFICIENT_BUFFER) fail("icmp short buffer", 102);
            if (send_icmp(h, 0x0100007f, "hi", 2, 0, reply, sizeof(reply), 1000) != 1 ||
                *(DWORD*)reply != 0x0100007f || *(DWORD*)(reply + 4) ||
                *(WORD*)(reply + 12) != 2 || memcmp(reply + 28, "hi", 2))
                fail("icmp loopback", 103);
            if (!close_icmp(h) || close_icmp(h) || GetLastError() != ERROR_INVALID_HANDLE)
                fail("icmp close", 104);
        }
    }
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0)
        fail("services winsock startup failed", 1);

    test_scm_lock();
    test_service_config();
    test_getnameinfo();
    test_event_log();
    test_open_thread();
    test_mmio_create_chunk();
    test_winhttp_redirects();
    test_winhttp_sync();
    test_winhttp_async();

    WSACleanup();
    out("services ok\n");
    ExitProcess(0);
}
