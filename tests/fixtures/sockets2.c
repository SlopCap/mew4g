#include <winsock2.h>
#include <ws2tcpip.h>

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

static volatile DWORD apc_thread, apc_bytes, apc_error, apc_count;
static void CALLBACK io_completion(DWORD error, DWORD bytes, LPWSAOVERLAPPED ov, DWORD flags) {
    (void)ov; (void)flags;
    apc_thread = GetCurrentThreadId(); apc_bytes = bytes; apc_error = error; ++apc_count;
}

static SOCKET blocked_socket;
static HANDLE receiver_started;
static DWORD WINAPI blocked_receiver(void* unused) {
    char byte;
    (void)unused;
    SetEvent(receiver_started);
    recv(blocked_socket, &byte, 1, 0);
    return 0;
}

void entry(void) {
    WSADATA wd;
    if (WSAStartup(MAKEWORD(2, 2), &wd) != 0) {
        out("sockets2 startup failed\n");
        ExitProcess(1);
    }

    struct in_addr ia;
    char text[64];
    if (InetPtonA(AF_INET, "127.0.0.1", &ia) != 1 ||
        !InetNtopA(AF_INET, &ia, text, sizeof(text)) || lstrcmpA(text, "127.0.0.1") != 0) {
        out("sockets2 inet failed\n"); ExitProcess(2);
    }
    {
        WCHAR wtext[4];
        SetLastError(0);
        if (InetPtonA(99, "127.0.0.1", &ia) != -1 ||
            WSAGetLastError() != WSAEAFNOSUPPORT) {
            out("sockets2 inet family failed\n"); ExitProcess(3);
        }
        SetLastError(0);
        if (InetNtopW(AF_INET, &ia, wtext, 3) || WSAGetLastError() != WSAEINVAL) {
            out("sockets2 inet truncation failed\n"); ExitProcess(4);
        }
    }

    struct sockaddr_in sa;
    memset(&sa, 0x5a, sizeof(sa));
    int short_len = 1;
    if (WSAStringToAddressA("127.0.0.1:1234", AF_INET, 0, (struct sockaddr*)&sa, &short_len) != SOCKET_ERROR ||
        ((unsigned char*)&sa)[1] != 0x5a) {
        out("sockets2 address buffer validation failed\n"); ExitProcess(15);
    }
    int salen = sizeof(sa);
    if (WSAStringToAddressA("127.0.0.1:1234", AF_INET, 0, (struct sockaddr*)&sa, &salen) != 0 ||
        ntohs(sa.sin_port) != 1234) {
        out("sockets2 string to address failed\n"); ExitProcess(3);
    }
    /* IPv6 literals: bracketed form carries a port, a bare literal does not. */
    {
        struct sockaddr_in6 sa6;
        int len6 = sizeof(sa6);
        memset(&sa6, 0, sizeof(sa6));
        if (WSAStringToAddressA("[::1]:8080", AF_INET6, 0, (struct sockaddr*)&sa6,
                                &len6) != 0 ||
            len6 != (int)sizeof(sa6) || sa6.sin6_family != AF_INET6 ||
            ntohs(sa6.sin6_port) != 8080 ||
            ((unsigned char*)&sa6.sin6_addr)[15] != 1) {
            out("sockets2 ipv6 string to address failed\n"); ExitProcess(16);
        }
        for (int i = 0; i < 15; i++)
            if (((unsigned char*)&sa6.sin6_addr)[i]) {
                out("sockets2 ipv6 address parse failed\n"); ExitProcess(17);
            }
        len6 = sizeof(sa6);
        memset(&sa6, 0, sizeof(sa6));
        if (WSAStringToAddressA("::1", AF_INET6, 0, (struct sockaddr*)&sa6, &len6) != 0 ||
            sa6.sin6_port != 0 ||
            ((unsigned char*)&sa6.sin6_addr)[15] != 1) {
            out("sockets2 bare ipv6 failed\n"); ExitProcess(18);
        }
        len6 = sizeof(sa6);
        memset(&sa6, 0, sizeof(sa6));
        if (WSAStringToAddressA("[::1]:80", AF_UNSPEC, 0, (struct sockaddr*)&sa6,
                                &len6) != 0 ||
            sa6.sin6_family != AF_INET6 || ntohs(sa6.sin6_port) != 80) {
            out("sockets2 ipv6 unspec failed\n"); ExitProcess(19);
        }
        len6 = sizeof(sa6);
        WSASetLastError(0);
        if (WSAStringToAddressA("[::1]:99999", AF_INET6, 0, (struct sockaddr*)&sa6,
                                &len6) != SOCKET_ERROR ||
            WSAGetLastError() != WSAEINVAL) {
            out("sockets2 ipv6 bad port failed\n"); ExitProcess(20);
        }
        WSASetLastError(0);
        if (WSAStringToAddressA("::1", AF_INET, 0, (struct sockaddr*)&sa, &salen) !=
                SOCKET_ERROR ||
            WSAGetLastError() != WSAEINVAL) {
            out("sockets2 family mismatch failed\n"); ExitProcess(21);
        }
    }

    char addr_text[64];
    DWORD addr_text_len = sizeof(addr_text);
    if (WSAAddressToStringA((struct sockaddr*)&sa, sizeof(sa), 0, addr_text,
                            &addr_text_len) != 0 ||
        lstrcmpA(addr_text, "127.0.0.1:1234") != 0) {
        out("sockets2 address to string failed\n"); ExitProcess(4);
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* ai = 0;
    if (getaddrinfo("127.0.0.1", "80", &hints, &ai) != 0 || !ai || !ai->ai_addr) {
        out("sockets2 getaddrinfo failed\n"); ExitProcess(5);
    }
    freeaddrinfo(ai);

    HOSTENT* he = gethostbyname("127.0.0.1");
    if (!he || !he->h_addr_list || !he->h_addr_list[0]) {
        out("sockets2 gethostbyname failed\n"); ExitProcess(6);
    }

    SOCKET srv = WSASocketA(AF_INET, SOCK_STREAM, IPPROTO_TCP, 0, 0, 0);
    if (srv == INVALID_SOCKET) { out("sockets2 server socket failed\n"); ExitProcess(7); }
    {
        int enabled = 0, length = sizeof(enabled);
        if (getsockopt(srv, SOL_SOCKET, SO_ACCEPTCONN, (char*)&enabled, &length) || enabled ||
            getsockopt(srv, SOL_SOCKET, 0x6fff, (char*)&enabled, &length) != SOCKET_ERROR ||
            WSAGetLastError() != WSAENOPROTOOPT) {
            out("sockets2 option mapping failed\n"); ExitProcess(31);
        }
        SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        int packet_info = 1, ttl = 37, readback = 0;
        length = sizeof(readback);
        if (udp == INVALID_SOCKET ||
            setsockopt(udp, IPPROTO_IP, IP_TTL, (char*)&ttl, sizeof(ttl)) ||
            setsockopt(udp, IPPROTO_IP, IP_PKTINFO, (char*)&packet_info, sizeof(packet_info)) ||
            getsockopt(udp, IPPROTO_IP, IP_TTL, (char*)&readback, &length) || readback != ttl ||
            closesocket(udp)) {
            out("sockets2 ip option mapping failed\n"); ExitProcess(32);
        }
    }
    struct sockaddr_in bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    bind_addr.sin_family = AF_INET;
    bind_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    bind_addr.sin_port = 0;
    if (bind(srv, (struct sockaddr*)&bind_addr, sizeof(bind_addr)) != 0) {
        out("sockets2 bind failed\n"); ExitProcess(8);
    }
    int blen = sizeof(bind_addr);
    if (getsockname(srv, (struct sockaddr*)&bind_addr, &blen) != 0 || listen(srv, 1) != 0) {
        out("sockets2 listen failed\n"); ExitProcess(9);
    }

    {
        int accepting = 0, len = sizeof(accepting);
        if (getsockopt(srv, SOL_SOCKET, SO_ACCEPTCONN, (char*)&accepting, &len) || !accepting) {
            out("sockets2 acceptconn mapping failed\n"); ExitProcess(33);
        }
    }
    SOCKET cli = WSASocketA(AF_INET, SOCK_STREAM, IPPROTO_TCP, 0, 0, 0);
    if (cli == INVALID_SOCKET) { out("sockets2 client socket failed\n"); ExitProcess(10); }
    if (WSAConnect(cli, (struct sockaddr*)&bind_addr, sizeof(bind_addr), 0, 0, 0, 0) != 0) {
        out("sockets2 connect failed\n"); ExitProcess(11);
    }
    SOCKET acc = WSAAccept(srv, 0, 0, 0, 0);
    if (acc == INVALID_SOCKET) { out("sockets2 accept failed\n"); ExitProcess(12); }

    // Exercise both timeout and malformed fd-set handling before sending data.
    fd_set read_set;
    FD_ZERO(&read_set);
    FD_SET(acc, &read_set);
    struct timeval select_timeout = {0, 20000};
    if (select(0, &read_set, 0, 0, &select_timeout) != 0 || read_set.fd_count != 0 ||
        select_timeout.tv_sec != 0 || select_timeout.tv_usec != 20000) {
        out("sockets2 select timeout failed\n"); ExitProcess(24);
    }
    FD_ZERO(&read_set);
    read_set.fd_count = FD_SETSIZE + 1;
    select_timeout.tv_sec = 0;
    select_timeout.tv_usec = 0;
    if (select(0, &read_set, 0, 0, &select_timeout) != SOCKET_ERROR ||
        WSAGetLastError() != WSAEINVAL) {
        out("sockets2 oversized select set accepted\n"); ExitProcess(25);
    }

    // Signed guest lengths must never become huge host buffer capacities.
    unsigned char guarded[32];
    memset(guarded, 0x5a, sizeof(guarded));
    int bad_len = -1;
    if (getsockname(cli, (struct sockaddr*)guarded, &bad_len) != SOCKET_ERROR ||
        WSAGetLastError() != WSAEFAULT || guarded[0] != 0x5a || bad_len != -1) {
        out("sockets2 negative getsockname length accepted\n"); ExitProcess(20);
    }
    bad_len = -1;
    if (getpeername(cli, (struct sockaddr*)guarded, &bad_len) != SOCKET_ERROR ||
        WSAGetLastError() != WSAEFAULT || guarded[0] != 0x5a || bad_len != -1) {
        out("sockets2 negative getpeername length accepted\n"); ExitProcess(21);
    }
    bad_len = -1;
    if (getsockopt(cli, SOL_SOCKET, SO_TYPE, (char*)guarded, &bad_len) != SOCKET_ERROR ||
        WSAGetLastError() != WSAEFAULT || guarded[0] != 0x5a || bad_len != -1) {
        out("sockets2 negative getsockopt length accepted\n"); ExitProcess(22);
    }
    bad_len = 1;
    if (getsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, (char*)guarded, &bad_len) != SOCKET_ERROR ||
        WSAGetLastError() != WSAEFAULT || guarded[0] != 0x5a ||
        setsockopt(cli, SOL_SOCKET, SO_RCVTIMEO, (char*)guarded, 1) != SOCKET_ERROR ||
        WSAGetLastError() != WSAEFAULT) {
        out("sockets2 short socket option accepted\n"); ExitProcess(23);
    }

    WSABUF wbuf;
    wbuf.len = 7;
    wbuf.buf = (char*)"wsa ok!";
    DWORD sent = 0;
    if (WSASend(cli, &wbuf, 1, &sent, 0, 0, 0) != 0 || sent != 7) {
        out("sockets2 send failed\n"); ExitProcess(13);
    }
    char recv_buf[16];
    memset(recv_buf, 0, sizeof(recv_buf));
    WSABUF rbuf;
    rbuf.len = 7;
    rbuf.buf = recv_buf;
    DWORD received = 0;
    DWORD flags = 0;
    if (WSARecv(acc, &rbuf, 1, &received, &flags, 0, 0) != 0 || received != 7 ||
        !same(recv_buf, "wsa ok!", 7)) {
        out("sockets2 recv failed\n"); ExitProcess(14);
    }

    {
        WSABUF parts[2]; char a[2] = {0}, b[8] = {0};
        parts[0].buf = "hi"; parts[0].len = 2;
        parts[1].buf = "!"; parts[1].len = 1;
        if (WSASend(cli, parts, 2, &sent, 0, 0, 0) || sent != 3) {
            out("sockets2 scatter send failed\n"); ExitProcess(26);
        }
        parts[0].buf = a; parts[0].len = 2;
        parts[1].buf = b; parts[1].len = sizeof(b);
        if (WSARecv(acc, parts, 2, &received, &flags, 0, 0) || received != 3 ||
            !same(a, "hi", 2) || b[0] != '!') {
            out("sockets2 scatter receive failed\n"); ExitProcess(27);
        }
    }
    if (send(cli, "x", -1, 0) != SOCKET_ERROR || WSAGetLastError() != WSAEINVAL) {
        out("sockets2 negative length accepted\n"); ExitProcess(16);
    }
    blocked_socket = acc;
    receiver_started = CreateEventA(0, TRUE, FALSE, 0);
    HANDLE receiver = CreateThread(0, 0, blocked_receiver, 0, 0, 0);
    if (!receiver_started || !receiver || WaitForSingleObject(receiver_started, 2000) != WAIT_OBJECT_0) {
        out("sockets2 receiver start failed\n"); ExitProcess(17);
    }
    Sleep(20);
    if (closesocket(acc) != 0 || closesocket(acc) != SOCKET_ERROR ||
        WaitForSingleObject(receiver, 2000) != WAIT_OBJECT_0) {
        out("sockets2 concurrent close failed\n"); ExitProcess(18);
    }
    CloseHandle(receiver);
    CloseHandle(receiver_started);
    closesocket(cli);
    closesocket(srv);
    SOCKET udp = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    WSAEVENT event = WSACreateEvent();
    WSAOVERLAPPED ov;
    WSABUF pending;
    char pending_data[8];
    DWORD pending_flags = 0, pending_bytes = 0;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = event;
    pending.buf = pending_data;
    pending.len = sizeof(pending_data);
    if (udp == INVALID_SOCKET || !event ||
        WSARecvFrom(udp, &pending, 1, &pending_bytes, &pending_flags, 0, 0, &ov, 0) != SOCKET_ERROR ||
        WSAGetLastError() != WSA_IO_PENDING || closesocket(udp) != 0 ||
        WSAWaitForMultipleEvents(1, &event, FALSE, 2000, FALSE) != WSA_WAIT_EVENT_0 ||
        ov.Internal != WSA_OPERATION_ABORTED) {
        out("sockets2 overlapped cancellation failed\n"); ExitProcess(19);
    }
    WSACloseEvent(event);

    // A pending receive must complete correctly as well as cancel correctly.
    SOCKET udp_receiver = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    SOCKET udp_sender = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    event = WSACreateEvent();
    struct sockaddr_in receiver_addr, sender_addr, from_addr;
    memset(&receiver_addr, 0, sizeof(receiver_addr));
    receiver_addr.sin_family = AF_INET;
    receiver_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    memset(&sender_addr, 0, sizeof(sender_addr));
    sender_addr.sin_family = AF_INET;
    sender_addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    int receiver_len = sizeof(receiver_addr), sender_len = sizeof(sender_addr);
    if (udp_receiver == INVALID_SOCKET || udp_sender == INVALID_SOCKET || !event ||
        bind(udp_receiver, (struct sockaddr*)&receiver_addr, sizeof(receiver_addr)) != 0 ||
        bind(udp_sender, (struct sockaddr*)&sender_addr, sizeof(sender_addr)) != 0 ||
        getsockname(udp_receiver, (struct sockaddr*)&receiver_addr, &receiver_len) != 0 ||
        getsockname(udp_sender, (struct sockaddr*)&sender_addr, &sender_len) != 0) {
        out("sockets2 udp setup failed\n"); ExitProcess(26);
    }
    char part1[2] = {0}, part2[4] = {0};
    WSABUF parts[2] = {{sizeof(part1), part1}, {sizeof(part2), part2}};
    WSABUF outgoing[2] = {{2, "ab"}, {4, "cdef"}};
    DWORD datagram_sent = 0, datagram_received = 0, datagram_flags = 0;
    if (WSASendTo(udp_sender, outgoing, 2, &datagram_sent, 0,
                  (struct sockaddr*)&receiver_addr, sizeof(receiver_addr), 0, 0) ||
        datagram_sent != 6 ||
        WSARecvFrom(udp_receiver, parts, 2, &datagram_received, &datagram_flags,
                    0, 0, 0, 0) || datagram_received != 6 ||
        !same(part1, "ab", 2) || !same(part2, "cdef", 4)) {
        out("sockets2 datagram scatter failed\n"); ExitProcess(30);
    }
    memset(part1, 0, sizeof(part1));
    memset(part2, 0, sizeof(part2));
    memset(&ov, 0, sizeof(ov));
    memset(&from_addr, 0, sizeof(from_addr));
    ov.hEvent = event;
    int from_len = sizeof(from_addr);
    pending_flags = 0;
    pending_bytes = 99;
    if (WSARecvFrom(udp_receiver, parts, 2, &pending_bytes, &pending_flags,
                    (struct sockaddr*)&from_addr, &from_len, &ov, 0) != SOCKET_ERROR ||
        WSAGetLastError() != WSA_IO_PENDING) {
        out("sockets2 udp pending failed\n"); ExitProcess(27);
    }
    DWORD result_bytes = 0, result_flags = 0;
    if (WSAGetOverlappedResult(udp_receiver, &ov, &result_bytes, FALSE, &result_flags) ||
        WSAGetLastError() != WSA_IO_INCOMPLETE) {
        out("sockets2 udp incomplete status failed\n"); ExitProcess(28);
    }
    if (sendto(udp_sender, "abcdef", 6, 0, (struct sockaddr*)&receiver_addr,
               sizeof(receiver_addr)) != 6 ||
        WSAWaitForMultipleEvents(1, &event, FALSE, 2000, FALSE) != WSA_WAIT_EVENT_0 ||
        !WSAGetOverlappedResult(udp_receiver, &ov, &result_bytes, FALSE, &result_flags) ||
        result_bytes != 6 || result_flags != 0 ||
        !same(part1, "ab", 2) || !same(part2, "cdef", 4) ||
        from_len != sizeof(from_addr) || from_addr.sin_family != AF_INET ||
        from_addr.sin_addr.s_addr != sender_addr.sin_addr.s_addr ||
        from_addr.sin_port != sender_addr.sin_port) {
        out("sockets2 udp completion failed\n"); ExitProcess(29);
    }
    memset(&ov, 0, sizeof(ov));
    pending.buf = pending_data; pending.len = sizeof(pending_data); pending_flags = 0;
    if (WSARecvFrom(udp_receiver, &pending, 1, 0, &pending_flags, 0, 0, &ov,
                    io_completion) != SOCKET_ERROR || WSAGetLastError() != WSA_IO_PENDING ||
        sendto(udp_sender, "xyz", 3, 0, (struct sockaddr*)&receiver_addr, sizeof(receiver_addr)) != 3 ||
        SleepEx(2000, TRUE) != WAIT_IO_COMPLETION || apc_count != 1 || apc_error ||
        apc_bytes != 3 || apc_thread != GetCurrentThreadId() || !same(pending_data, "xyz", 3)) {
        out("sockets2 receive apc failed\n"); ExitProcess(31);
    }
    memset(&ov, 0, sizeof(ov));
    apc_count = 0;
    if (WSASendTo(udp_sender, outgoing, 2, 0, 0, (struct sockaddr*)&receiver_addr,
                  sizeof(receiver_addr), &ov, io_completion) != SOCKET_ERROR ||
        WSAGetLastError() != WSA_IO_PENDING || SleepEx(2000, TRUE) != WAIT_IO_COMPLETION ||
        apc_count != 1 || apc_error || apc_bytes != 6 || apc_thread != GetCurrentThreadId()) {
        out("sockets2 send apc failed\n"); ExitProcess(32);
    }
    // The send APC above queued a datagram; drain it so the loop starts with
    // an empty receive queue.
    {
        u_long avail = 0;
        while (ioctlsocket(udp_receiver, FIONREAD, &avail) == 0 && avail) {
            char drain[64];
            if (recv(udp_receiver, drain, sizeof(drain), 0) <= 0)
                break;
        }
    }
    // Every overlapped operation runs on a host thread that attaches to the
    // runtime's mixed libc TLS. More operations than the attachment pool has
    // entries must reuse released slots instead of failing to attach.
    for (int i = 0; i < 1100; i++) {
        memset(&ov, 0, sizeof(ov));
        ov.hEvent = event;
        pending.buf = pending_data;
        pending.len = sizeof(pending_data);
        pending_flags = 0;
        pending_bytes = 0;
        WSAResetEvent(event);
        if (WSARecvFrom(udp_receiver, &pending, 1, &pending_bytes, &pending_flags,
                        0, 0, &ov, 0) != SOCKET_ERROR ||
            WSAGetLastError() != WSA_IO_PENDING ||
            sendto(udp_sender, "z", 1, 0, (struct sockaddr*)&receiver_addr,
                   sizeof(receiver_addr)) != 1 ||
            WSAWaitForMultipleEvents(1, &event, FALSE, 2000, FALSE) != WSA_WAIT_EVENT_0 ||
            !WSAGetOverlappedResult(udp_receiver, &ov, &result_bytes, FALSE, &result_flags) ||
            result_bytes != 1 || pending_data[0] != 'z') {
            out("sockets2 host thread reuse failed\n"); ExitProcess(33);
        }
    }
    closesocket(udp_receiver);
    closesocket(udp_sender);
    WSACloseEvent(event);
    WSACleanup();
    out("sockets2 ok\n");
    ExitProcess(0);
}
