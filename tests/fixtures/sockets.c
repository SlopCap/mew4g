#include <winsock2.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int same(const char* a, const char* b, int n) {
    for (int i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

void entry(void) {
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) {
        out("sockets startup failed\n");
        ExitProcess(1);
    }

    SOCKET srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (srv == INVALID_SOCKET) {
        out("sockets server socket failed\n");
        ExitProcess(2);
    }

    if (GetFileType((HANDLE)srv) != FILE_TYPE_PIPE) {
        out("sockets file type failed\n");
        ExitProcess(11);
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = 0;
    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        out("sockets bind failed\n");
        ExitProcess(3);
    }
    int alen = sizeof(addr);
    if (getsockname(srv, (struct sockaddr*)&addr, &alen) != 0) {
        out("sockets getsockname failed\n");
        ExitProcess(4);
    }
    if (listen(srv, 1) != 0) {
        out("sockets listen failed\n");
        ExitProcess(5);
    }

    SOCKET cli = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (cli == INVALID_SOCKET) {
        out("sockets client socket failed\n");
        ExitProcess(6);
    }
    if (connect(cli, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        out("sockets connect failed\n");
        ExitProcess(7);
    }
    SOCKET acc = accept(srv, 0, 0);
    if (acc == INVALID_SOCKET) {
        out("sockets accept failed\n");
        ExitProcess(8);
    }

    const char msg[] = "sock ok";
    char buf[8];
    memset(buf, 0, sizeof(buf));
    if (send(cli, msg, 7, 0) != 7) {
        out("sockets send failed\n");
        ExitProcess(9);
    }
    if (recv(acc, buf, 7, 0) != 7 || !same(buf, msg, 7)) {
        out("sockets recv failed\n");
        ExitProcess(10);
    }

    closesocket(acc);
    closesocket(cli);
    closesocket(srv);
    WSACleanup();
    out("sockets ok\n");
    ExitProcess(0);
}
