#include <winsock2.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static WSAEVENT closing_event;
static DWORD WINAPI wait_for_closed_event(void* unused) {
    (void)unused;
    return WSAWaitForMultipleEvents(1, &closing_event, FALSE, INFINITE, FALSE);
}

void entry(void) {
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) { out("wsaevent startup failed\n"); ExitProcess(1); }
    WSAEVENT ev = WSACreateEvent();
    if (!ev) { out("wsaevent create failed\n"); ExitProcess(2); }
    if (WaitForSingleObject(ev, 0) != WAIT_TIMEOUT ||
        WSAWaitForMultipleEvents(1, &ev, FALSE, 20, FALSE) != WAIT_TIMEOUT) {
        out("wsaevent initial wait failed\n"); ExitProcess(3);
    }
    if (!WSASetEvent(ev) || WaitForSingleObject(ev, 0) != WAIT_OBJECT_0 ||
        WSAWaitForMultipleEvents(1, &ev, FALSE, 100, FALSE) != WAIT_OBJECT_0) {
        out("wsaevent set failed\n"); ExitProcess(4);
    }
    if (!WSAResetEvent(ev) || WSAWaitForMultipleEvents(1, &ev, FALSE, 20, FALSE) != WAIT_TIMEOUT) {
        out("wsaevent reset failed\n"); ExitProcess(5);
    }

    HANDLE ordinary = CreateEventA(0, TRUE, FALSE, 0);
    if (!ordinary || !SetEvent(ordinary) ||
        WSAWaitForMultipleEvents(1, &ordinary, FALSE, 0, FALSE) != WAIT_OBJECT_0 ||
        !WSAResetEvent(ordinary) || WaitForSingleObject(ordinary, 0) != WAIT_TIMEOUT) {
        out("wsaevent ordinary event failed\n"); ExitProcess(17);
    }
    CloseHandle(ordinary);

    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    SOCKET cli = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == INVALID_SOCKET || cli == INVALID_SOCKET) {
        out("wsaevent sockets failed\n"); ExitProcess(6);
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = 0;
    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        out("wsaevent bind failed\n"); ExitProcess(7);
    }
    int alen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &alen) != 0 || listen(srv, 1) != 0) {
        out("wsaevent listen failed\n"); ExitProcess(8);
    }
    if (WSAEventSelect(srv, ev, FD_ACCEPT) != 0) {
        out("wsaevent select failed\n"); ExitProcess(9);
    }
    if (connect(cli, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        out("wsaevent connect failed\n"); ExitProcess(10);
    }
    if (WSAWaitForMultipleEvents(1, &ev, FALSE, 2000, FALSE) != WAIT_OBJECT_0) {
        out("wsaevent wait failed\n"); ExitProcess(11);
    }
    WSANETWORKEVENTS ne;
    if (WSAEnumNetworkEvents(srv, 0, &ne) != 0 || !(ne.lNetworkEvents & FD_ACCEPT)) {
        out("wsaevent enum failed\n"); ExitProcess(12);
    }
    WSAResetEvent(ev);
    SOCKET acc = accept(srv, 0, 0);
    if (acc == INVALID_SOCKET) { out("wsaevent accept failed\n"); ExitProcess(13); }

    if (WSAEventSelect(acc, ev, FD_READ) != 0 || send(cli, "x", 1, 0) != 1 ||
        WSAWaitForMultipleEvents(1, &ev, FALSE, 2000, FALSE) != WAIT_OBJECT_0) {
        out("wsaevent read not recorded\n"); ExitProcess(18);
    }
    char ch;
    if (recv(acc, &ch, 1, 0) != 1 || WSAEnumNetworkEvents(acc, ev, &ne) != 0 ||
        !(ne.lNetworkEvents & FD_READ)) {
        out("wsaevent lost recorded event\n"); ExitProcess(19);
    }
    WSAEventSelect(acc, ev, 0);
    closesocket(acc);
    WSAEventSelect(srv, ev, 0);
    closesocket(cli);
    closesocket(srv);
    SOCKET failed = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (failed == INVALID_SOCKET || WSAEventSelect(failed, ev, FD_CONNECT) ||
        WaitForSingleObject(ev, 30) != WAIT_TIMEOUT) {
        out("wsaevent premature connect event\n"); ExitProcess(20);
    }
    connect(failed, (struct sockaddr*)&addr, sizeof(addr));
    if (WaitForSingleObject(ev, 2000) != WAIT_OBJECT_0 ||
        WSAEnumNetworkEvents(failed, ev, &ne) != 0 ||
        !(ne.lNetworkEvents & FD_CONNECT) || !ne.iErrorCode[FD_CONNECT_BIT]) {
        out("wsaevent connect error missing\n"); ExitProcess(21);
    }
    int socket_error = 0, error_len = sizeof(socket_error);
    if (getsockopt(failed, SOL_SOCKET, SO_ERROR, (char*)&socket_error, &error_len) ||
        socket_error != ne.iErrorCode[FD_CONNECT_BIT]) {
        out("wsaevent socket error lost\n"); ExitProcess(22);
    }
    closesocket(failed);
    WSACloseEvent(ev);
    closing_event = WSACreateEvent();
    HANDLE waiter = CreateThread(0, 0, wait_for_closed_event, 0, 0, 0);
    if (!closing_event || !waiter) { out("wsaevent waiter create failed\n"); ExitProcess(14); }
    Sleep(20);
    if (!WSACloseEvent(closing_event) || WaitForSingleObject(waiter, 2000) != WAIT_OBJECT_0) {
        out("wsaevent concurrent close failed\n"); ExitProcess(15);
    }
    DWORD wait_result = 0;
    if (!GetExitCodeThread(waiter, &wait_result) || wait_result != WSA_WAIT_FAILED) {
        out("wsaevent closed wait result failed\n"); ExitProcess(16);
    }
    CloseHandle(waiter);
    WSACleanup();
    out("wsaevent ok\n");
    ExitProcess(0);
}
