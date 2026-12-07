#include <windows.h>

static void out(const char* s) {
    DWORD written = 0;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), s, (DWORD)lstrlenA(s), &written, 0);
}

static int same(const char* a, const char* b, DWORD n) {
    for (DWORD i = 0; i < n; i++) {
        if ((unsigned char)a[i] != (unsigned char)b[i])
            return 0;
    }
    return 1;
}

static void fail(const char* s, DWORD code) {
    out(s);
    ExitProcess(code);
}

static const char* kPipe = "\\\\.\\pipe\\mew4g_pipe_test";
static const char* kEcho = "\\\\.\\pipe\\mew4g_echo_test";
static const char* kOvl = "\\\\.\\pipe\\mew4g_ovl_test";
static const char* kSlot = "\\\\.\\mailslot\\mew4g_mail_test";

static volatile DWORD g_pipe_completion;
static VOID CALLBACK pipe_completion(DWORD error, DWORD bytes, LPOVERLAPPED ov) {
    (void)ov;
    g_pipe_completion = (!error && bytes == 4) ? 1 : 2;
}

static HANDLE g_server;
static HANDLE g_echo_server;
static HANDLE g_server_done;

static BOOL connected(BOOL ok) {
    return ok || GetLastError() == ERROR_PIPE_CONNECTED;
}

// Server side of the byte-mode pipe: one request/response round, disconnect,
// then a second round on the reconnected instance.
static DWORD WINAPI pipe_server(void* param) {
    (void)param;
    char buf[32];
    DWORD got = 0;
    DWORD wrote = 0;

    if (!connected(ConnectNamedPipe(g_server, 0)))
        fail("pipes: server connect failed\n", 20);
    if (!ReadFile(g_server, buf, sizeof(buf), &got, 0) || got != 4 || !same(buf, "ping", 4))
        fail("pipes: server read failed\n", 21);
    if (!WriteFile(g_server, "pong", 4, &wrote, 0) || wrote != 4)
        fail("pipes: server write failed\n", 22);
    if (!DisconnectNamedPipe(g_server))
        fail("pipes: disconnect failed\n", 23);

    if (!connected(ConnectNamedPipe(g_server, 0)))
        fail("pipes: server reconnect failed\n", 24);
    if (!ReadFile(g_server, buf, sizeof(buf), &got, 0) || got != 5 || !same(buf, "ping2", 5))
        fail("pipes: server second read failed\n", 25);
    if (!WriteFile(g_server, "pong2", 5, &wrote, 0) || wrote != 5)
        fail("pipes: server second write failed\n", 26);
    SetEvent(g_server_done);
    return 0;
}

// Server side of the message-mode pipe: two connect/read/echo rounds, used by
// TransactNamedPipe and CallNamedPipeA.
static DWORD WINAPI echo_server(void* param) {
    (void)param;
    char buf[64];
    for (int round = 0; round < 2; round++) {
        if (!connected(ConnectNamedPipe(g_echo_server, 0)))
            fail("pipes: echo connect failed\n", 30);
        DWORD got = 0;
        if (!ReadFile(g_echo_server, buf, sizeof(buf), &got, 0) || got == 0)
            fail("pipes: echo read failed\n", 31);
        DWORD wrote = 0;
        if (!WriteFile(g_echo_server, buf, got, &wrote, 0) || wrote != got)
            fail("pipes: echo write failed\n", 32);
        if (!DisconnectNamedPipe(g_echo_server))
            fail("pipes: echo disconnect failed\n", 33);
    }
    return 0;
}

static HANDLE open_client(const char* name) {
    HANDLE h = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    if (h == INVALID_HANDLE_VALUE)
        fail("pipes: client open failed\n", 40);
    return h;
}

static void pipe_tests(void) {
    DWORD wrote = 0;

    if (CreateNamedPipeA("\\\\.\\bogus\\name", PIPE_ACCESS_DUPLEX, 0, 1, 0, 0, 0, 0) !=
            INVALID_HANDLE_VALUE ||
        GetLastError() != ERROR_INVALID_NAME)
        fail("pipes: bad name accepted\n", 10);
    if (CreateNamedPipeA("\\\\.\\pipe\\", PIPE_ACCESS_DUPLEX, 0, 1, 0, 0, 0, 0) !=
            INVALID_HANDLE_VALUE ||
        GetLastError() != ERROR_INVALID_NAME)
        fail("pipes: empty name accepted\n", 11);
    if (WaitNamedPipeA(kPipe, 0) || GetLastError() != ERROR_FILE_NOT_FOUND)
        fail("pipes: wait for missing pipe succeeded\n", 12);

    g_server = CreateNamedPipeA(kPipe, PIPE_ACCESS_DUPLEX,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096,
                                4096, 0, 0);
    if (g_server == INVALID_HANDLE_VALUE)
        fail("pipes: CreateNamedPipe failed\n", 13);
    if (GetFileType(g_server) != FILE_TYPE_PIPE)
        fail("pipes: server type wrong\n", 14);
    if (!WaitNamedPipeA(kPipe, 1000))
        fail("pipes: WaitNamedPipe failed\n", 15);

    HANDLE client = open_client(kPipe);
    if (GetFileType(client) != FILE_TYPE_PIPE)
        fail("pipes: client type wrong\n", 16);
    HANDLE busy = CreateFileA(kPipe, GENERIC_READ | GENERIC_WRITE, 0, 0, OPEN_EXISTING, 0, 0);
    if (busy != INVALID_HANDLE_VALUE || GetLastError() != ERROR_PIPE_BUSY)
        fail("pipes: busy instance reopened\n", 19);

    g_server_done = CreateEventA(0, TRUE, FALSE, 0);
    if (!g_server_done)
        fail("pipes: event failed\n", 17);
    HANDLE server_thread = CreateThread(0, 0, pipe_server, 0, 0, 0);
    if (!server_thread)
        fail("pipes: server thread failed\n", 18);

    if (!WriteFile(client, "ping", 4, &wrote, 0) || wrote != 4)
        fail("pipes: client write failed\n", 41);

    // Peek must report the response without consuming it.
    DWORD avail = 0;
    for (int i = 0; i < 300; i++) {
        if (PeekNamedPipe(client, 0, 0, 0, &avail, 0) && avail >= 4)
            break;
        Sleep(10);
    }
    if (avail < 4)
        fail("pipes: no data to peek\n", 42);
    char peek[16];
    DWORD peeked = 0;
    DWORD after = 0;
    if (!PeekNamedPipe(client, peek, sizeof(peek), &peeked, &after, 0) || peeked != 4 ||
        !same(peek, "pong", 4))
        fail("pipes: peek data wrong\n", 43);
    if (after != 4)
        fail("pipes: peek consumed data\n", 44);

    char buf[32];
    DWORD got = 0;
    if (!ReadFile(client, buf, sizeof(buf), &got, 0) || got != 4 || !same(buf, "pong", 4))
        fail("pipes: client read failed\n", 45);
    CloseHandle(client);

    // The server disconnects and immediately waits on the reconnected instance.
    if (!WaitNamedPipeA(kPipe, 3000))
        fail("pipes: reconnect wait failed\n", 46);
    HANDLE client2 = open_client(kPipe);

    DWORD mode = PIPE_READMODE_MESSAGE;
    if (!SetNamedPipeHandleState(client2, &mode, 0, 0))
        fail("pipes: set handle state failed\n", 47);
    DWORD state = 0, instances = 0;
    char user[64];
    if (!GetNamedPipeHandleStateA(client2, &state, &instances, 0, 0, user, sizeof(user)))
        fail("pipes: get handle state failed\n", 48);
    if ((state & PIPE_READMODE_MESSAGE) == 0 || instances != 1)
        fail("pipes: handle state wrong\n", 49);
    if (ConnectNamedPipe(client2, 0) || GetLastError() != ERROR_INVALID_HANDLE)
        fail("pipes: connect accepted a client handle\n", 50);
    if (DisconnectNamedPipe(client2) || GetLastError() != ERROR_INVALID_HANDLE)
        fail("pipes: disconnect accepted a client handle\n", 51);

    if (!WriteFile(client2, "ping2", 5, &wrote, 0) || wrote != 5)
        fail("pipes: second client write failed\n", 52);
    if (!ReadFile(client2, buf, sizeof(buf), &got, 0) || got != 5 ||
        !same(buf, "pong2", 5))
        fail("pipes: second client read failed\n", 53);
    CloseHandle(client2);

    if (WaitForSingleObject(g_server_done, 5000) != WAIT_OBJECT_0)
        fail("pipes: server did not finish\n", 54);
    if (WaitForSingleObject(server_thread, 5000) != WAIT_OBJECT_0)
        fail("pipes: server thread did not exit\n", 55);
    CloseHandle(server_thread);
    CloseHandle(g_server_done);
    if (CreateNamedPipeA(kPipe, PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE, 0, 1, 0,
                         0, 0, 0) != INVALID_HANDLE_VALUE ||
        GetLastError() != ERROR_ACCESS_DENIED)
        fail("pipes: first-instance flag ignored\n", 62);
    CloseHandle(g_server);

    g_echo_server = CreateNamedPipeA(kEcho, PIPE_ACCESS_DUPLEX,
                                     PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_WAIT, 2,
                                     4096, 4096, 0, 0);
    if (g_echo_server == INVALID_HANDLE_VALUE)
        fail("pipes: echo server create failed\n", 56);
    HANDLE echo_thread = CreateThread(0, 0, echo_server, 0, 0, 0);
    if (!echo_thread)
        fail("pipes: echo thread failed\n", 57);

    HANDLE tx = open_client(kEcho);
    char reply[64];
    DWORD reply_len = 0;
    if (!TransactNamedPipe(tx, "trans", 5, reply, sizeof(reply), &reply_len, 0) ||
        reply_len != 5 || !same(reply, "trans", 5))
        fail("pipes: TransactNamedPipe failed\n", 58);
    CloseHandle(tx);

    if (!WaitNamedPipeA(kEcho, 3000))
        fail("pipes: echo reconnect wait failed\n", 59);
    char call_reply[64];
    DWORD call_len = 0;
    if (!CallNamedPipeA(kEcho, "call", 4, call_reply, sizeof(call_reply), &call_len, 0) ||
        call_len != 4 || !same(call_reply, "call", 4))
        fail("pipes: CallNamedPipe failed\n", 60);
    if (WaitForSingleObject(echo_thread, 5000) != WAIT_OBJECT_0)
        fail("pipes: echo thread did not exit\n", 61);
    CloseHandle(echo_thread);
    CloseHandle(g_echo_server);

    // An overlapped ConnectNamedPipe stays pending until a client opens the
    // name, then completes the event and the OVERLAPPED.
    HANDLE ovl_server = CreateNamedPipeA(kOvl, PIPE_ACCESS_DUPLEX, PIPE_TYPE_BYTE, 1, 0, 0, 0, 0);
    if (ovl_server == INVALID_HANDLE_VALUE)
        fail("pipes: overlapped server create failed\n", 63);
    OVERLAPPED ov;
    for (DWORD i = 0; i < sizeof(ov); i++)
        ((unsigned char*)&ov)[i] = 0;
    ov.hEvent = CreateEventA(0, TRUE, FALSE, 0);
    if (!ov.hEvent)
        fail("pipes: overlapped event failed\n", 64);
    if (ConnectNamedPipe(ovl_server, &ov) || GetLastError() != ERROR_IO_PENDING)
        fail("pipes: overlapped connect did not pend\n", 65);
    HANDLE ovl_client = open_client(kOvl);
    if (WaitForSingleObject(ov.hEvent, 2000) != WAIT_OBJECT_0)
        fail("pipes: overlapped connect never completed\n", 66);
    DWORD transferred = 0;
    if (!GetOverlappedResult(ovl_server, &ov, &transferred, TRUE) || ov.Internal != 0)
        fail("pipes: overlapped connect result wrong\n", 67);
    CloseHandle(ovl_client);
    CloseHandle(ov.hEvent);
    CloseHandle(ovl_server);

    HANDLE async_server = CreateNamedPipeA(kOvl, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                           PIPE_TYPE_BYTE, 1, 0, 0, 0, 0);
    HANDLE async_client = open_client(kOvl);
    HANDLE event = CreateEventA(0, TRUE, FALSE, 0);
    char data[8] = {0}; OVERLAPPED read_ov = {0}; read_ov.hEvent = event;
    if (async_server == INVALID_HANDLE_VALUE || !event)
        fail("pipes: pending setup failed\n", 90);
    if (ReadFile(async_server, data, 4, &got, &read_ov) || GetLastError() != ERROR_IO_PENDING)
        fail("pipes: pending read did not pend\n", 94);
    if (WaitForSingleObject(event, 0) != WAIT_TIMEOUT)
        fail("pipes: pending read signalled early\n", 95);
    if (!WriteFile(async_client, "test", 4, &wrote, 0))
        fail("pipes: pending read write failed\n", 96);
    if (WaitForSingleObject(event, 2000) != WAIT_OBJECT_0)
        fail("pipes: pending read never completed\n", 97);
    if (!GetOverlappedResult(async_server, &read_ov, &got, TRUE) || got != 4 ||
        !same(data, "test", 4))
        fail("pipes: pending read failed\n", 90);
    memset(&read_ov, 0, sizeof(read_ov));
    if (!ReadFileEx(async_server, data, 4, &read_ov, pipe_completion) ||
        !WriteFile(async_client, "more", 4, &wrote, 0) ||
        SleepEx(2000, TRUE) != WAIT_IO_COMPLETION || g_pipe_completion != 1 || !same(data, "more", 4))
        fail("pipes: ReadFileEx completion failed\n", 91);
    memset(&read_ov, 0, sizeof(read_ov)); read_ov.hEvent = event;
    if (ReadFile(async_server, data, 4, &got, &read_ov) || GetLastError() != ERROR_IO_PENDING ||
        GetOverlappedResult(async_server, &read_ov, &got, FALSE) || GetLastError() != ERROR_IO_INCOMPLETE ||
        !CancelIoEx(async_server, &read_ov) || WaitForSingleObject(event, 2000) != WAIT_OBJECT_0 ||
        GetOverlappedResult(async_server, &read_ov, &got, FALSE) || GetLastError() != ERROR_OPERATION_ABORTED)
        fail("pipes: pending cancellation failed\n", 92);
    memset(&read_ov, 0, sizeof(read_ov)); g_pipe_completion = 0;
    if (!WriteFileEx(async_server, "sent", 4, &read_ov, pipe_completion) ||
        SleepEx(2000, TRUE) != WAIT_IO_COMPLETION || g_pipe_completion != 1 ||
        !ReadFile(async_client, data, 4, &got, 0) || got != 4 || !same(data, "sent", 4))
        fail("pipes: WriteFileEx completion failed\n", 93);
    CloseHandle(event); CloseHandle(async_client); CloseHandle(async_server);
}

static void mailslot_tests(void) {
    HANDLE slot = CreateMailslotA(kSlot, 1024, 0, 0);
    if (slot == INVALID_HANDLE_VALUE)
        fail("mailslot: create failed\n", 70);
    if (GetFileType(slot) != FILE_TYPE_PIPE)
        fail("mailslot: type wrong\n", 71);

    HANDLE client = CreateFileA(kSlot, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, 0,
                                OPEN_EXISTING, 0, 0);
    HANDLE client2 = CreateFileA(kSlot, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, 0,
                                 OPEN_EXISTING, 0, 0);
    if (client == INVALID_HANDLE_VALUE || client2 == INVALID_HANDLE_VALUE)
        fail("mailslot: client open failed\n", 72);
    if (GetFileType(client) != FILE_TYPE_PIPE)
        fail("mailslot: client type wrong\n", 73);

    DWORD wrote = 0;
    if (!WriteFile(client, "mail1", 5, &wrote, 0) || wrote != 5)
        fail("mailslot: write failed\n", 74);

    DWORD max_size = 0, next_size = 0, count = 0, read_timeout = 0;
    if (!GetMailslotInfo(slot, &max_size, &next_size, &count, &read_timeout))
        fail("mailslot: info failed\n", 75);
    if (max_size != 1024 || next_size != 5 || count != 1 || read_timeout != 0)
        fail("mailslot: info wrong\n", 76);

    char peek[32];
    DWORD peeked = 0, avail = 0;
    if (!PeekNamedPipe(slot, peek, sizeof(peek), &peeked, &avail, 0) || peeked != 5 ||
        avail != 5 || !same(peek, "mail1", 5))
        fail("mailslot: peek wrong\n", 77);

    char buf[64];
    DWORD got = 0;
    if (!ReadFile(slot, buf, sizeof(buf), &got, 0) || got != 5 || !same(buf, "mail1", 5))
        fail("mailslot: read failed\n", 78);

    if (!GetMailslotInfo(slot, 0, &next_size, &count, 0) || next_size != 0xffffffffu ||
        count != 0)
        fail("mailslot: empty info wrong\n", 79);

    // A second client is a separate datagram socket writing to the same slot.
    if (!WriteFile(client2, "mail22", 6, &wrote, 0) || wrote != 6)
        fail("mailslot: second write failed\n", 80);
    if (!ReadFile(slot, buf, sizeof(buf), &got, 0) || got != 6 || !same(buf, "mail22", 6))
        fail("mailslot: second read failed\n", 81);

    if (!SetMailslotInfo(slot, 500))
        fail("mailslot: set info failed\n", 82);
    if (!GetMailslotInfo(slot, 0, 0, 0, &read_timeout) || read_timeout != 500)
        fail("mailslot: timeout not stored\n", 83);
    if (ReadFile(slot, buf, sizeof(buf), &got, 0) || GetLastError() != ERROR_SEM_TIMEOUT)
        fail("mailslot: read timeout ignored\n", 84);
    if (!SetMailslotInfo(slot, 0))
        fail("mailslot: clear timeout failed\n", 85);

    if (GetMailslotInfo(client, 0, 0, 0, 0) || GetLastError() != ERROR_INVALID_HANDLE)
        fail("mailslot: client info accepted\n", 86);
    if (SetMailslotInfo(client, 100) || GetLastError() != ERROR_INVALID_HANDLE)
        fail("mailslot: client set accepted\n", 87);

    CloseHandle(client);
    CloseHandle(client2);
    CloseHandle(slot);

    HANDLE gone = CreateFileA(kSlot, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, 0,
                              OPEN_EXISTING, 0, 0);
    if (gone != INVALID_HANDLE_VALUE || GetLastError() != ERROR_FILE_NOT_FOUND)
        fail("mailslot: closed slot still open\n", 88);
    if (CreateMailslotA("\\\\.\\mailslot\\", 0, 0, 0) != INVALID_HANDLE_VALUE ||
        GetLastError() != ERROR_INVALID_NAME)
        fail("mailslot: empty name accepted\n", 89);
}

void entry(void) {
    pipe_tests();
    mailslot_tests();
    out("pipes mailslot ok\n");
    ExitProcess(0);
}
