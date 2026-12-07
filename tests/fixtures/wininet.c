#include <winsock2.h>
#include <windows.h>
#include <wininet.h>

static HINTERNET session;
static char url[96];
static HINTERNET response;
static DWORD request_flags;
static const char* request_headers;

static void out(const char* s) {
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int contains(const char* text, const char* part) {
    for (; *text; ++text) {
        const char* a = text;
        const char* b = part;
        while (*a && *b && *a == *b) { ++a; ++b; }
        if (!*b) return 1;
    }
    return 0;
}

static DWORD WINAPI request_thread(void* unused) {
    (void)unused;
    response = InternetOpenUrlA(session, url, request_headers,
                                request_headers ? (DWORD)-1 : 0, request_flags, 0);
    return 0;
}

void entry(void) {
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd)) { out("wininet socket startup failed\n"); ExitProcess(1); }
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    int len = sizeof(addr);
    if (listener == INVALID_SOCKET || bind(listener, (struct sockaddr*)&addr, sizeof(addr)) ||
        getsockname(listener, (struct sockaddr*)&addr, &len) || listen(listener, 1)) {
        out("wininet listener failed\n"); ExitProcess(2);
    }
    wsprintfA(url, "http://127.0.0.1:%u/", (unsigned)ntohs(addr.sin_port));
    {
        char cookie[128]; DWORD size = 0;
        WCHAR wide[128]; DWORD wide_size = 128;
        if (!InternetSetCookieA(url, "session", "one; path=/") ||
            InternetGetCookieA(url, 0, 0, &size) || GetLastError() != ERROR_INSUFFICIENT_BUFFER ||
            size != 12 || !InternetGetCookieA(url, 0, cookie, &size) ||
            lstrcmpA(cookie, "session=one") ||
            InternetGetCookieA("http://localhost/", 0, cookie, &size) ||
            GetLastError() != ERROR_NO_MORE_ITEMS ||
            !InternetSetCookieW(L"https://example.test/deep/page", L"wide", L"value; path=/deep; secure") ||
            !InternetGetCookieW(L"https://example.test/deep/next", 0, wide, &wide_size) ||
            lstrcmpW(wide, L"wide=value") ||
            InternetGetCookieW(L"http://example.test/deep/next", 0, wide, &wide_size) ||
            GetLastError() != ERROR_NO_MORE_ITEMS) {
            out("wininet cookies failed\n"); ExitProcess(10);
        }
    }
    session = InternetOpenA("mew4g-test", INTERNET_OPEN_TYPE_DIRECT, 0, 0, 0);
    if (!session) { out("wininet open failed\n"); ExitProcess(3); }
    HANDLE duplicate = 0;
    if (CloseHandle(session) || DuplicateHandle(GetCurrentProcess(), session, GetCurrentProcess(),
                                                 &duplicate, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        out("wininet generic handle accepted\n"); ExitProcess(4);
    }
    HANDLE thread = CreateThread(0, 0, request_thread, 0, 0, 0);
    if (!thread) { out("wininet thread failed\n"); ExitProcess(5); }
    fd_set set;
    FD_ZERO(&set); FD_SET(listener, &set);
    struct timeval timeout = {3, 0};
    if (select(0, &set, 0, 0, &timeout) != 1) {
        out("wininet request did not connect\n"); ExitProcess(6);
    }
    SOCKET client = accept(listener, 0, 0);
    if (client == INVALID_SOCKET || !InternetCloseHandle(session)) {
        out("wininet session close failed\n"); ExitProcess(7);
    }
    char request[2048];
    int request_len = recv(client, request, sizeof(request) - 1, 0);
    if (request_len <= 0) { out("wininet request read failed\n"); ExitProcess(11); }
    request[request_len] = 0;
    if (!contains(request, "Cookie: session=one")) {
        out("wininet cookie header failed\n"); ExitProcess(12);
    }
    const char reply[] = "HTTP/1.1 200 OK\r\nSet-Cookie: server=two; Path=/\r\nSet-Cookie: secret=hidden; Path=/; HttpOnly\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
    if (send(client, reply, sizeof(reply) - 1, 0) != sizeof(reply) - 1 ||
        WaitForSingleObject(thread, 3000) != WAIT_OBJECT_0 || !response) {
        out("wininet request after close failed\n"); ExitProcess(8);
    }
    {
        char cookie[128]; DWORD size = sizeof(cookie);
        if (!InternetGetCookieA(url, 0, cookie, &size) ||
            !contains(cookie, "server=two") || !contains(cookie, "session=one") ||
            contains(cookie, "secret=hidden") ||
            InternetSetCookieA(url, "secret", "replacement; path=/")) {
            out("wininet response cookie failed\n"); ExitProcess(13);
        }
    }
    char data[3] = {0};
    DWORD read = 0;
    if (!InternetReadFile(response, data, 2, &read) || read != 2 ||
        data[0] != 'o' || data[1] != 'k' || !InternetCloseHandle(response) ||
        InternetCloseHandle(response)) {
        out("wininet read or close failed\n"); ExitProcess(9);
    }
    CloseHandle(thread);
    closesocket(client);

    // Redirects must continue with a scoped cookie, unless explicitly disabled.
    session = InternetOpenA("mew4g-test", INTERNET_OPEN_TYPE_DIRECT, 0, 0, 0);
    request_flags = 0; response = 0;
    thread = CreateThread(0, 0, request_thread, 0, 0, 0);
    client = accept(listener, 0, 0);
    int received = recv(client, request, sizeof(request) - 1, 0);
    if (received <= 0) { out("wininet redirect initial read failed\n"); ExitProcess(14); }
    request[received] = 0;
    const char redirect[] = "HTTP/1.1 302 Found\r\nLocation: /redirected\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
    if (!contains(request, "session=one") ||
        send(client, redirect, sizeof(redirect) - 1, 0) != sizeof(redirect) - 1) {
        out("wininet redirect first request failed\n"); ExitProcess(15);
    }
    closesocket(client);
    FD_ZERO(&set); FD_SET(listener, &set); timeout.tv_sec = 3; timeout.tv_usec = 0;
    if (select(0, &set, 0, 0, &timeout) != 1) {
        out("wininet redirect was not followed\n"); ExitProcess(16);
    }
    client = accept(listener, 0, 0);
    received = recv(client, request, sizeof(request) - 1, 0);
    if (received <= 0) { out("wininet redirect second read failed\n"); ExitProcess(17); }
    request[received] = 0;
    const char redirected[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok";
    if (!contains(request, "GET /redirected ") || !contains(request, "session=one") ||
        send(client, redirected, sizeof(redirected) - 1, 0) != sizeof(redirected) - 1 ||
        WaitForSingleObject(thread, 3000) != WAIT_OBJECT_0 || !response) {
        out("wininet redirect second request failed\n"); ExitProcess(18);
    }
    InternetCloseHandle(response); CloseHandle(thread); closesocket(client);

    request_flags = INTERNET_FLAG_NO_AUTO_REDIRECT; response = 0;
    thread = CreateThread(0, 0, request_thread, 0, 0, 0);
    client = accept(listener, 0, 0);
    received = recv(client, request, sizeof(request) - 1, 0);
    if (received <= 0 || send(client, redirect, sizeof(redirect) - 1, 0) != sizeof(redirect) - 1) {
        out("wininet no-redirect response failed\n"); ExitProcess(19);
    }
    closesocket(client);
    if (WaitForSingleObject(thread, 3000) != WAIT_OBJECT_0 || !response) {
        out("wininet no-redirect failed\n"); ExitProcess(19);
    }
    InternetCloseHandle(response); CloseHandle(thread);

    // A different port is a different origin, even on the same host.
    SOCKET other = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    struct sockaddr_in other_addr;
    memset(&other_addr, 0, sizeof(other_addr));
    other_addr.sin_family = AF_INET;
    other_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    len = sizeof(other_addr);
    if (other == INVALID_SOCKET || bind(other, (struct sockaddr*)&other_addr, sizeof(other_addr)) ||
        getsockname(other, (struct sockaddr*)&other_addr, &len) || listen(other, 1)) {
        out("wininet other listener failed\n"); ExitProcess(20);
    }
    request_flags = 0; response = 0;
    request_headers = "Authorization: secret\r\nX-Private: token\r\n";
    thread = CreateThread(0, 0, request_thread, 0, 0, 0);
    client = accept(listener, 0, 0);
    received = recv(client, request, sizeof(request) - 1, 0);
    if (received <= 0) { out("wininet header initial read failed\n"); ExitProcess(21); }
    request[received] = 0;
    char cross_redirect[256];
    wsprintfA(cross_redirect, "HTTP/1.1 302 Found\r\nLocation: http://127.0.0.1:%u/other\r\nContent-Length: 0\r\nConnection: close\r\n\r\n", (unsigned)ntohs(other_addr.sin_port));
    if (!contains(request, "Authorization: secret") || !contains(request, "X-Private: token") ||
        send(client, cross_redirect, lstrlenA(cross_redirect), 0) != lstrlenA(cross_redirect)) {
        out("wininet initial headers failed\n"); ExitProcess(22);
    }
    closesocket(client);
    FD_ZERO(&set); FD_SET(other, &set); timeout.tv_sec = 3; timeout.tv_usec = 0;
    if (select(0, &set, 0, 0, &timeout) != 1) {
        out("wininet cross-origin redirect failed\n"); ExitProcess(23);
    }
    client = accept(other, 0, 0);
    received = recv(client, request, sizeof(request) - 1, 0);
    if (received <= 0) { out("wininet other request failed\n"); ExitProcess(24); }
    request[received] = 0;
    if (contains(request, "Authorization:") || contains(request, "X-Private:") ||
        send(client, redirected, sizeof(redirected) - 1, 0) != sizeof(redirected) - 1 ||
        WaitForSingleObject(thread, 3000) != WAIT_OBJECT_0 || !response) {
        out("wininet leaked redirect headers\n"); ExitProcess(25);
    }
    InternetCloseHandle(response); CloseHandle(thread); closesocket(client); closesocket(other);
    InternetCloseHandle(session);
    closesocket(listener);
    WSACleanup();
    out("wininet ok\n");
    ExitProcess(0);
}
