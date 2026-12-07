#include "win32/sockets.h"
#include "win32/kernel32.h"
#include "win32/win32.h"
#include "core/handles.h"
#include "core/guest_thread.h"
#include "core/log.h"
#include "core/teb.h"
#include "core/strings.h"
#include "core/time.h"
#include "core/sdl_thread.h"
#include "module/module.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/time.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <ctype.h>
#include <stdlib.h>
#include <netdb.h>
#include <pthread.h>
#include <sys/eventfd.h>
#include <poll.h>
#include <sys/mman.h>
#include "core/sync.h"

constexpr u32 INVALID_SOCKET = 0xffffffffu;
constexpr i32 SOCKET_ERROR = -1;
constexpr u32 WSAEWOULDBLOCK = 10035;
constexpr u32 WSA_IO_PENDING = 997;
constexpr u32 WSA_IO_INCOMPLETE = 996;
constexpr u32 WSA_OPERATION_ABORTED = 995;
constexpr u32 STATUS_PENDING_ = 0x103;
constexpr u32 WSAEINPROGRESS = 10036;
constexpr u32 WSAENOTSOCK = 10038;
constexpr u32 WSAEADDRINUSE = 10048;
constexpr u32 WSAEADDRNOTAVAIL = 10049;
constexpr u32 WSAECONNRESET = 10054;
constexpr u32 WSAENOTCONN = 10057;
constexpr u32 WSAETIMEDOUT = 10060;
constexpr u32 WSAECONNREFUSED = 10061;
constexpr u32 WSAECONNABORTED = 10053;
constexpr u32 WSAHOST_NOT_FOUND = 11001;
constexpr u32 WSATRY_AGAIN = 11002;
constexpr u32 WSAVERNOTSUPPORTED = 10092;

constexpr u32 WIN_FIONBIO = 0x8004667eu;
constexpr u32 WIN_FIONREAD = 0x4004667fu;
constexpr u32 WIN_SIO_UDP_CONNRESET = 0x9800000cu;

constexpr u32 SOL_SOCKET_WIN = 0xffff;
constexpr u32 SO_DEBUG_WIN = 1;
constexpr u32 SO_REUSEADDR_WIN = 4;
constexpr u32 SO_ERROR_WIN = 0x1007;
constexpr u32 SO_TYPE_WIN = 0x1008;
constexpr u32 SO_RCVBUF_WIN = 0x1002;
constexpr u32 SO_SNDBUF_WIN = 0x1001;
constexpr u32 SO_KEEPALIVE_WIN = 8;
constexpr u32 SO_BROADCAST_WIN = 0x0020;
constexpr u32 SO_DONTROUTE_WIN = 0x0010;
constexpr u32 SO_OOBINLINE_WIN = 0x0100;
constexpr u32 SO_LINGER_WIN = 0x0080;
constexpr u32 SO_DONTLINGER_WIN = (u32)~0x0080u; // ~SO_LINGER
constexpr u32 SO_SNDTIMEO_WIN = 0x1005;
constexpr u32 SO_RCVTIMEO_WIN = 0x1006;
constexpr u32 SO_EXCLUSIVEADDRUSE_WIN = 0xfffffffb;
constexpr u32 TCP_NODELAY_WIN = 1;

// Win32 IPPROTO_IP (0) option numbers (ws2ipdef.h)
constexpr i32 WIN_IP_TOS = 3;
constexpr i32 WIN_IP_TTL = 4;
constexpr i32 WIN_IP_MULTICAST_IF = 9;
constexpr i32 WIN_IP_MULTICAST_TTL = 10;
constexpr i32 WIN_IP_MULTICAST_LOOP = 11;
constexpr i32 WIN_IP_ADD_MEMBERSHIP = 12;
constexpr i32 WIN_IP_DROP_MEMBERSHIP = 13;
constexpr i32 WIN_IP_DONTFRAGMENT = 14;

// Win32 IPPROTO_IPV6 (41) option numbers (ws2ipdef.h)
constexpr i32 WIN_IPV6_UNICAST_HOPS = 4;
constexpr i32 WIN_IPV6_MULTICAST_IF = 9;
constexpr i32 WIN_IPV6_MULTICAST_HOPS = 10;
constexpr i32 WIN_IPV6_MULTICAST_LOOP = 11;
constexpr i32 WIN_IPV6_ADD_MEMBERSHIP = 12;
constexpr i32 WIN_IPV6_DROP_MEMBERSHIP = 13;
constexpr i32 WIN_IPV6_V6ONLY = 27;

struct WSADATA {
    u16 wVersion;
    u16 wHighVersion;
    char szDescription[257];
    char szSystemStatus[129];
    u16 iMaxSockets;
    u16 iMaxUdpDg;
    char* lpVendorInfo;
};

struct PendingRecv;

struct SocketObj {
    int fd;
    int family;
    int type;
    bool nonblocking;
    bool listening;
    bool connect_started;
    i32 connect_error; // Preserved if event polling consumes host SO_ERROR.
    // Windows option values differ from the host's for these two, and a guest
    // that sets a receive timeout expects recv to fail with WSAETIMEDOUT once
    // it expires rather than wait for the peer forever.
    u32 rcv_timeout_ms;
    u32 snd_timeout_ms;
    PendingRecv* pending;
    u32 refs; // Protected by g_socket_lock; includes the open handle.
};

struct WinFdSet {
    u32 fd_count;
    u32 fd_array[64];
};

struct ADDRINFOA {
    i32 ai_flags;
    i32 ai_family;
    i32 ai_socktype;
    i32 ai_protocol;
    u32 ai_addrlen;
    char* ai_canonname;
    struct sockaddr* ai_addr;
    struct ADDRINFOA* ai_next;
};

struct HOSTENT {
    char* h_name;
    char** h_aliases;
    i16 h_addrtype;
    i16 h_length;
    char** h_addr_list;
};

struct WSABUF {
    u32 len;
    char* buf;
};

struct WSAOVERLAPPED {
    u32 Internal;
    u32 InternalHigh;
    u32 Offset;
    u32 OffsetHigh;
    u32 hEvent;
};

extern "C" BOOL MEW4GAPI SetEvent(u32 handle);
extern "C" u32 MEW4GAPI WaitForSingleObject(u32 handle, u32 ms);
extern "C" BOOL MEW4GAPI sock_WSASetEvent(u32 event);
extern "C" BOOL MEW4GAPI ResetEvent(u32 handle);
extern "C" BOOL MEW4GAPI CloseHandle(u32 handle);
extern "C" u32 MEW4GAPI CreateEventA(void*, BOOL, BOOL, const char*);
extern "C" u32 MEW4GAPI WaitForMultipleObjectsEx(u32, const u32*, BOOL, u32, BOOL);
extern "C" u32 apc_deliver(void);
// WSAAsyncSelect reports readiness through the guest window message queue.
extern "C" BOOL MEW4GAPI PostMessageA(u32 hwnd, u32 msg, u32 wp, u32 lp);

// Publish completion before signaling the caller's event. `socket_handle` is
// the handle owning the operation; when it is associated with a completion
// port the packet is queued there as well, otherwise a thread waiting in
// GetQueuedCompletionStatus would never wake.
static void overlapped_complete(u32 socket_handle, void* overlapped, u32 transferred,
                                i32 error) {
    if (!overlapped)
        return;
    WSAOVERLAPPED* ov = (WSAOVERLAPPED*)overlapped;
    u32 event = ov->hEvent;
    ov->InternalHigh = transferred;
    __atomic_store_n(&ov->Internal, (u32)error, __ATOMIC_RELEASE);
    bool skip_iocp = (event & 1u) != 0 &&
                     !handle_get(event, HANDLE_EVENT) &&
                     !handle_get(event, HANDLE_WSAEVENT);
    if (!skip_iocp)
        iocp_complete(socket_handle, overlapped, transferred, (u32)error);
    if (event) {
        // Runtime handles can themselves be odd; only strip the low-bit flag
        // when the unmodified handle is not an event.
        if (!handle_get(event, HANDLE_EVENT) && !handle_get(event, HANDLE_WSAEVENT))
            event &= ~1u;
        if (handle_get(event, HANDLE_WSAEVENT)) sock_WSASetEvent(event);
        else SetEvent(event);
    }
}

struct WSANETWORKEVENTS {
    i32 lNetworkEvents;
    i32 iErrorCode[10];
};

static inline void wsa_set_last_error(i32 err) {
    teb_set_last_error((u32)err);
}
static inline i32 wsa_get_last_error(void) {
    return (i32)teb_get_last_error();
}
// Closing the game must not stall in a blocking connect() that is waiting for
// a long-dead server. Every close/quit request bumps this generation; connects
// that started before it abort instead of holding the engine's shutdown
// thread for the whole kernel SYN timeout.
static u32 g_abort_generation = 0;
// Lookup and removal must share this lock: handle_get alone does not retain
// the object. A reference also keeps its host descriptor from being reused.
static mew4g_mutex_t g_socket_lock = MEW4G_MUTEX_INITIALIZER;
struct SocketRef {
    SocketObj* obj = nullptr;
    SocketRef() = default;
    explicit SocketRef(u32 handle) { acquire(handle); }
    SocketRef(const SocketRef&) = delete;
    SocketRef& operator=(const SocketRef&) = delete;
    ~SocketRef() { release(); }
    void acquire(u32 handle) {
        release();
        mew4g_mutex_lock(&g_socket_lock);
        obj = (SocketObj*)handle_get(handle, HANDLE_SOCKET);
        if (obj) ++obj->refs;
        mew4g_mutex_unlock(&g_socket_lock);
    }
    void release() {
        if (!obj) return;
        mew4g_mutex_lock(&g_socket_lock);
        bool last = --obj->refs == 0;
        mew4g_mutex_unlock(&g_socket_lock);
        if (last) { close(obj->fd); free(obj); }
        obj = nullptr;
    }
    SocketObj* operator->() const { return obj; }
    operator SocketObj*() const { return obj; }
};
static bool socket_alive(u32 handle) { return SocketRef(handle).obj != nullptr; }
static int ioctl_nonblock(int fd, bool enable);
constexpr u32 WSAENOBUFS = 10055;

struct WsaAssoc {
    bool used;
    u32 socket;
    u32 event;
    i32 mask;
    u32 pending;
    u32 disabled;
    i32 errors[10];
};

static WsaAssoc g_wsa_assocs[64];
static mew4g_mutex_t g_wsa_event_lock = MEW4G_MUTEX_INITIALIZER;

constexpr u32 FD_READ_E = 0x0001;
constexpr u32 FD_WRITE_E = 0x0002;
constexpr u32 FD_OOB_E = 0x0004;
constexpr u32 FD_ACCEPT_E = 0x0008;
constexpr u32 FD_CONNECT_E = 0x0010;
constexpr u32 FD_CLOSE_E = 0x0020;

static u32 map_errno(int e);

static u32 socket_ready_mask(SocketObj* s, i32 interested) {
    if (!s)
        return 0;
    bool connecting = __atomic_load_n(&s->connect_started, __ATOMIC_ACQUIRE);
    if (!connecting)
        interested &= ~FD_CONNECT_E;
    struct pollfd pfd;
    pfd.fd = s->fd;
    pfd.events = 0;
    if (interested & (FD_READ_E | FD_ACCEPT_E))
        pfd.events |= POLLIN;
    if (interested & FD_OOB_E)
        pfd.events |= POLLPRI;
    if ((interested & FD_WRITE_E) || ((interested & FD_CONNECT_E) && connecting))
        pfd.events |= POLLOUT;
#ifdef POLLRDHUP
    if (interested & FD_CLOSE_E)
        pfd.events |= POLLRDHUP;
#endif
    pfd.revents = 0;
    int rc = poll(&pfd, 1, 0);
    if (rc <= 0)
        return 0;
    u32 mask = 0;
    if (pfd.revents & POLLIN)
        mask |= __atomic_load_n(&s->listening, __ATOMIC_ACQUIRE) ? FD_ACCEPT_E : FD_READ_E;
    if (pfd.revents & POLLPRI)
        mask |= FD_OOB_E;
    if (pfd.revents & (POLLOUT | POLLERR)) {
        if ((interested & FD_CONNECT_E) && connecting)
            mask |= FD_CONNECT_E;
        if (pfd.revents & POLLOUT) mask |= FD_WRITE_E;
    }
    short close_bits = POLLHUP | POLLERR;
#ifdef POLLRDHUP
    close_bits |= POLLRDHUP;
#endif
    if (pfd.revents & close_bits)
        mask |= FD_CLOSE_E;
    return mask & (u32)interested;
}

static void wsa_poll_all(void) {
    mew4g_mutex_lock(&g_wsa_event_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_wsa_assocs); i++) {
        WsaAssoc* a = &g_wsa_assocs[i];
        if (!a->used)
            continue;
        SocketRef s(a->socket);
        if (!s || !handle_get(a->event, HANDLE_EVENT)) {
            a->used = false;
            continue;
        }
        u32 ready = socket_ready_mask(s, a->mask) & ~a->disabled;
        if (ready) {
            if (ready & FD_CONNECT_E) {
                int err = 0; socklen_t len = sizeof(err);
                if (getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err) {
                    a->errors[4] = (i32)map_errno(err);
                    __atomic_store_n(&s->connect_error, a->errors[4], __ATOMIC_RELEASE);
                } else {
                    __atomic_store_n(&s->connect_error, 0, __ATOMIC_RELEASE);
                }
                // FD_CONNECT is reported once; leaving this set made every
                // later poll treat the socket as still connecting.
                __atomic_store_n(&s->connect_started, false, __ATOMIC_RELEASE);
            }
            if ((ready & FD_CLOSE_E) && !a->errors[5]) {
                i32 err = __atomic_load_n(&s->connect_error, __ATOMIC_ACQUIRE);
                if (!err) {
                    int host_err = 0; socklen_t len = sizeof(host_err);
                    if (getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &host_err, &len) == 0 && host_err)
                        err = (i32)map_errno(host_err);
                }
                a->errors[5] = err; // FD_CLOSE_BIT
            }
            a->pending |= ready;
            a->disabled |= ready;
            SetEvent(a->event);
        }
    }
    mew4g_mutex_unlock(&g_wsa_event_lock);
}

static void* wsa_event_worker(void*) {
    for (;;) { wsa_poll_all(); time_sleep_ms(5); }
    return nullptr;
}
static bool g_wsa_event_worker_started;
static void wsa_event_ensure_worker(void) {
    bool expected = false;
    if (__atomic_compare_exchange_n(&g_wsa_event_worker_started, &expected, true, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE) &&
        !mew4g_thread_create("mew4g-wsaevent", wsa_event_worker, nullptr, 0, 1))
        __atomic_store_n(&g_wsa_event_worker_started, false, __ATOMIC_RELEASE);
}

// WSAAsyncSelect delivers readiness as a window message: the guest registers
// an HWND/wMsg pair and then pumps messages until FD_READ/FD_ACCEPT arrives.
// Lobby creation, joining and LAN server discovery all wait on that message, so
// a registration that never posts one hangs the transition to the next screen.
// A helper thread polls the registered sockets and posts the notification with
// Windows' wParam=socket, LOWORD(lParam)=event, HIWORD(lParam)=error layout.
struct WsaAsyncSel {
    bool used;
    u32 socket;
    u32 hwnd;
    u32 msg;
    i32 mask;
    u32 posted; // event bits already reported and not yet consumed
};

static WsaAsyncSel g_async_sels[64];
static mew4g_mutex_t g_async_sel_lock = MEW4G_MUTEX_INITIALIZER;
static bool g_async_sel_started = false;

static void async_sel_consume(u32 socket, u32 events) {
    // WSAEventSelect associations re-arm only in WSAEnumNetworkEvents. Doing it
    // here let a helper-thread poll re-signal FD_ACCEPT between accept() and the
    // guest's next wait, which woke a wait aimed at another socket's FD_READ.
    if (!__atomic_load_n(&g_async_sel_started, __ATOMIC_ACQUIRE))
        return;
    mew4g_mutex_lock(&g_async_sel_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_async_sels); i++) {
        if (g_async_sels[i].used && g_async_sels[i].socket == socket)
            g_async_sels[i].posted &= ~events;
    }
    mew4g_mutex_unlock(&g_async_sel_lock);
}

static void async_sel_forget(u32 socket) {
    if (!__atomic_load_n(&g_async_sel_started, __ATOMIC_ACQUIRE))
        return;
    mew4g_mutex_lock(&g_async_sel_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_async_sels); i++) {
        if (g_async_sels[i].used && g_async_sels[i].socket == socket)
            g_async_sels[i].used = false;
    }
    mew4g_mutex_unlock(&g_async_sel_lock);
}

static void* async_select_worker(void*) {
    for (;;) {
        mew4g_mutex_lock(&g_async_sel_lock);
        for (u32 i = 0; i < ARRAY_SIZE(g_async_sels); i++) {
            WsaAsyncSel* a = &g_async_sels[i];
            if (!a->used)
                continue;
            SocketRef s(a->socket);
            if (!s) {
                a->used = false;
                continue;
            }
            u32 ready = socket_ready_mask(s, a->mask);
            u32 fresh = ready & ~a->posted;
            // Bits that are no longer ready re-arm, matching Windows: FD_READ
            // is reported again once the guest drains and more data arrives.
            a->posted = ready;
            for (u32 bit = 1; fresh && bit <= FD_CLOSE_E; bit <<= 1) {
                if (!(fresh & bit))
                    continue;
                fresh &= ~bit;
                u32 wsa_err = 0;
                if (bit == FD_CONNECT_E) {
                    int so_err = 0;
                    socklen_t sl = sizeof(so_err);
                    if (getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) == 0 && so_err)
                        wsa_err = map_errno(so_err);
                    __atomic_store_n(&s->connect_error, (i32)wsa_err, __ATOMIC_RELEASE);
                    __atomic_store_n(&s->connect_started, false, __ATOMIC_RELEASE);
                } else if (bit == FD_CLOSE_E) {
                    i32 prev_err = __atomic_load_n(&s->connect_error, __ATOMIC_ACQUIRE);
                    if (prev_err) {
                        wsa_err = (u32)prev_err;
                    } else {
                        int so_err = 0;
                        socklen_t sl = sizeof(so_err);
                        if (getsockopt(s->fd, SOL_SOCKET, SO_ERROR, &so_err, &sl) == 0 && so_err)
                            wsa_err = map_errno(so_err);
                    }
                }
                PostMessageA(a->hwnd, a->msg, a->socket, (wsa_err << 16) | bit);
            }
        }
        mew4g_mutex_unlock(&g_async_sel_lock);
        time_sleep_ms(5);
    }
    return nullptr;
}

static void async_sel_ensure_worker(void) {
    bool expected = false;
    if (!__atomic_compare_exchange_n(&g_async_sel_started, &expected, true, false,
                                     __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return;
    if (!mew4g_thread_create("mew4g-wsaasync", async_select_worker, nullptr, 0, 1))
        __atomic_store_n(&g_async_sel_started, false, __ATOMIC_RELEASE);
}

u32 MEW4GAPI sock_WSACreateEvent(void) {
    return CreateEventA(nullptr, TRUE_, FALSE_, nullptr);
}

BOOL MEW4GAPI sock_WSACloseEvent(u32 event) {
    mew4g_mutex_lock(&g_wsa_event_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_wsa_assocs); i++)
        if (g_wsa_assocs[i].used && g_wsa_assocs[i].event == event)
            g_wsa_assocs[i].used = false;
    BOOL ok = CloseHandle(event);
    mew4g_mutex_unlock(&g_wsa_event_lock);
    return ok;
}

BOOL MEW4GAPI sock_WSASetEvent(u32 event) { return SetEvent(event); }
BOOL MEW4GAPI sock_WSAResetEvent(u32 event) { return ResetEvent(event); }

i32 MEW4GAPI sock_WSAEventSelect(u32 s, u32 event, i32 mask) {
    SocketRef sock(s);
    if (!sock) {
        wsa_set_last_error(WSAENOTSOCK);
        return SOCKET_ERROR;
    }
    mew4g_mutex_lock(&g_wsa_event_lock);
    if (!socket_alive(s)) {
        mew4g_mutex_unlock(&g_wsa_event_lock);
        wsa_set_last_error(WSAENOTSOCK);
        return SOCKET_ERROR;
    }
    if (mask) {
        if (!handle_get(event, HANDLE_EVENT)) {
            mew4g_mutex_unlock(&g_wsa_event_lock);
            wsa_set_last_error(WSAENOTSOCK);
            return SOCKET_ERROR;
        }
        ioctl_nonblock(sock->fd, true);
        __atomic_store_n(&sock->nonblocking, true, __ATOMIC_RELEASE);
    }
    WsaAssoc* slot = nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(g_wsa_assocs); i++) {
        if (g_wsa_assocs[i].used && g_wsa_assocs[i].socket == s) {
            slot = &g_wsa_assocs[i];
            break;
        }
    }
    if (mask == 0) {
        if (slot)
            slot->used = false;
    } else {
        if (!slot) {
            for (u32 i = 0; i < ARRAY_SIZE(g_wsa_assocs); i++) {
                if (!g_wsa_assocs[i].used) {
                    slot = &g_wsa_assocs[i];
                    break;
                }
            }
        }
        if (!slot) {
            mew4g_mutex_unlock(&g_wsa_event_lock);
            wsa_set_last_error(WSAENOBUFS);
            return SOCKET_ERROR;
        }
        memset(slot, 0, sizeof(*slot));
        slot->used = true;
        slot->socket = s;
        slot->event = event;
        slot->mask = mask;
    }
    mew4g_mutex_unlock(&g_wsa_event_lock);
    if (mask) wsa_event_ensure_worker();
    return 0;
}

i32 MEW4GAPI sock_WSAEnumNetworkEvents(u32 s, u32 event, WSANETWORKEVENTS* out) {
    SocketRef sock(s);
    if (!sock) {
        wsa_set_last_error(WSAENOTSOCK);
        return SOCKET_ERROR;
    }
    if (!out || (event && !handle_get(event, HANDLE_EVENT))) {
        wsa_set_last_error(10014); return SOCKET_ERROR;
    }
    wsa_poll_all();
    mew4g_mutex_lock(&g_wsa_event_lock);
    memset(out, 0, sizeof(*out));
    for (u32 i = 0; i < ARRAY_SIZE(g_wsa_assocs); i++) {
        WsaAssoc* a = &g_wsa_assocs[i];
        if (a->used && a->socket == s) {
            out->lNetworkEvents = (i32)a->pending;
            memcpy(out->iErrorCode, a->errors, sizeof(a->errors));
            // The events just returned can be reported again when the socket
            // becomes ready after the caller has consumed them. FD_ACCEPT is
            // re-armed after accept(), not here: re-arming while the accepted
            // connection is still queued re-signals the shared event before
            // the guest can wait for the accepted socket's FD_READ.
            a->disabled &= ~(a->pending & ~FD_ACCEPT_E);
            a->pending = 0;
            memset(a->errors, 0, sizeof(a->errors));
            break;
        }
    }
    if (event) ResetEvent(event);
    mew4g_mutex_unlock(&g_wsa_event_lock);
    return 0;
}

u32 MEW4GAPI sock_WSAWaitForMultipleEvents(u32 count, const u32* events, BOOL wait_all,
                                         u32 timeout, BOOL alertable) {
    if (!events || count == 0 || count > 64) {
        wsa_set_last_error(10022);
        return 0xffffffffu;
    }
    u64 start = time_monotonic_ns() / 1000000ull;
    for (;;) {
        // Poll in short slices so a concurrent WSACloseEvent cannot leave a
        // waiter holding a pointer to the closed event object.
        if (alertable && apc_deliver()) return 192;
        mew4g_mutex_lock(&g_wsa_event_lock);
        u32 result = WaitForMultipleObjectsEx(count, events, wait_all, 0, FALSE_);
        mew4g_mutex_unlock(&g_wsa_event_lock);
        if (result != 258) {
            if (result == 0xffffffffu) wsa_set_last_error(6);
            return result;
        }
        u64 elapsed = time_monotonic_ns() / 1000000ull - start;
        if (timeout != INFINITE && elapsed >= timeout) return 258;
        time_sleep_ms(timeout != INFINITE && timeout - elapsed < 10 ? (u32)(timeout - elapsed) : 10);
    }
}

static u32 map_errno(int e) {
    switch (e) {
    case EINTR: return 10004;           // WSAEINTR
    case EACCES: return 10013;          // WSAEACCES
    case EFAULT: return 10014;          // WSAEFAULT
    case EINVAL: return 10022;          // WSAEINVAL
    case EMFILE: return 10024;          // WSAEMFILE
    case EAGAIN: return WSAEWOULDBLOCK;
    case EINPROGRESS: return WSAEINPROGRESS;
    case EALREADY: return 10037;        // WSAEALREADY
    case ENOTSOCK: return WSAENOTSOCK;
    case EBADF: return WSAENOTSOCK;
    case EDESTADDRREQ: return 10039;    // WSAEDESTADDRREQ
    case EMSGSIZE: return 10040;        // WSAEMSGSIZE
    case EPROTOTYPE: return 10041;      // WSAEPROTOTYPE
    case ENOPROTOOPT: return 10042;     // WSAENOPROTOOPT
    case EPROTONOSUPPORT: return 10043; // WSAEPROTONOSUPPORT
    case ESOCKTNOSUPPORT: return 10044; // WSAESOCKTNOSUPPORT
    case EOPNOTSUPP: return 10045;      // WSAEOPNOTSUPP
    case EAFNOSUPPORT: return 10047;    // WSAEAFNOSUPPORT
    case EADDRINUSE: return WSAEADDRINUSE;
    case EADDRNOTAVAIL: return WSAEADDRNOTAVAIL;
    case ENETUNREACH: return 10051;     // WSAENETUNREACH
    case ENETRESET: return 10052;       // WSAENETRESET
    case ECONNABORTED: return WSAECONNABORTED;
    case ECANCELED: return WSAECONNABORTED;
    case ECONNRESET: return WSAECONNRESET;
    case EPIPE: return WSAECONNRESET;
    case ENOBUFS:
    case ENOMEM: return WSAENOBUFS;
    case EISCONN: return 10056;         // WSAEISCONN
    case ENOTCONN: return WSAENOTCONN;
    case ESHUTDOWN: return 10058;       // WSAESHUTDOWN
    case ETIMEDOUT: return WSAETIMEDOUT;
    case ECONNREFUSED: return WSAECONNREFUSED;
    case EHOSTDOWN: return 10064;       // WSAEHOSTDOWN
    case EHOSTUNREACH: return 10065;    // WSAEHOSTUNREACH
    default: return 10050;              // WSAENETDOWN fallback
    }
}

static void set_wsa_error(int err) {
    wsa_set_last_error((i32)map_errno(err));
}

static int win_to_host_af(int af) {
    if (af == 0) return AF_UNSPEC;
    if (af == 2) return AF_INET;
    if (af == 23) return AF_INET6;
    return af;
}

static int host_to_win_af(int af) {
    if (af == AF_UNSPEC) return 0;
    if (af == AF_INET) return 2;
    if (af == AF_INET6) return 23;
    return af;
}

static bool sockaddr_win_to_host(const void* src, i32 len,
                                 struct sockaddr_storage* dst, socklen_t* out_len) {
    if (!src || len < (i32)sizeof(u16) || (usize)len > sizeof(*dst))
        return false;
    memset(dst, 0, sizeof(*dst));
    memcpy(dst, src, (usize)len);
    dst->ss_family = (sa_family_t)win_to_host_af(dst->ss_family);
    *out_len = (socklen_t)len;
    return true;
}

static void sockaddr_host_to_win(void* dst, usize len) {
    if (!dst || len < sizeof(u16))
        return;
    u16 af = 0;
    memcpy(&af, dst, sizeof(af));
    af = (u16)host_to_win_af(af);
    memcpy(dst, &af, sizeof(af));
}

// Win32 MSG_* values differ from Linux: MSG_WAITALL is 0x8 on Windows but
// 0x100 here, while 0x8 is MSG_CTRUNC, and MSG_PARTIAL (0x8000) is Linux
// MSG_MORE. Translate instead of passing the guest's bits through.
static int host_msg_flags(i32 flags) {
    int out = 0;
    if (flags & 0x1) out |= MSG_OOB;
    if (flags & 0x2) out |= MSG_PEEK;
    if (flags & 0x4) out |= MSG_DONTROUTE;
    if (flags & 0x8) out |= MSG_WAITALL;
    // MSG_INTERRUPT (0x10) and MSG_PARTIAL (0x8000) have no Linux analogue.
    return out;
}

static int host_family(int af) {
    if (af == 2) return AF_INET;
    if (af == 23) return AF_INET6;
    return af;
}

static int host_type(int type) {
    if (type == 1) return SOCK_STREAM;
    if (type == 2) return SOCK_DGRAM;
    if (type == 3) return SOCK_RAW;
#ifdef SOCK_RDM
    if (type == 4) return SOCK_RDM;
#endif
    if (type == 5) return SOCK_SEQPACKET;
    return -1;
}

static int host_proto(int proto) {
    return proto == 0 ? 0 : proto;
}

static u32 win_socket(int fd, int family, int type) {
    SocketObj* s = (SocketObj*)calloc(1, sizeof(SocketObj));
    if (!s) {
        close(fd);
        wsa_set_last_error(WSAENOBUFS);
        return INVALID_SOCKET;
    }
    s->fd = fd;
    s->family = family;
    s->type = type;
    s->nonblocking = false;
    s->refs = 1;
    u32 h = handle_alloc(HANDLE_SOCKET, s);
    if (!h) {
        close(fd);
        free(s);
        wsa_set_last_error(WSAENOBUFS);
        return INVALID_SOCKET;
    }
    return h;
}

// Serialize submission and close so the socket and pending list cannot be
// freed while another guest thread is adding a receive.
static mew4g_mutex_t g_pending_recv_lock = MEW4G_MUTEX_INITIALIZER;
struct PendingRecvGuard {
    PendingRecvGuard() { mew4g_mutex_lock(&g_pending_recv_lock); }
    ~PendingRecvGuard() { mew4g_mutex_unlock(&g_pending_recv_lock); }
};

// Each pending datagram receive owns a duplicate descriptor, so closing a
// socket can cancel and join its workers before the guest releases buffers.
struct PendingRecv {
    PendingRecv* next;
    Mew4gThread* thread;
    u32 socket;
    int fd;
    WSABUF* bufs;
    u32 count;
    u32 flags;
    void* from;
    i32* fromlen;
    WSAOVERLAPPED* ov;
    u32 cancelled;
    u32 done;
    bool sending;
    sockaddr_storage to;
    socklen_t tolen;
    u32 completion;
    u32 initiating_thread;
};

static void* pending_recv_worker(void* arg) {
    PendingRecv* p = (PendingRecv*)arg;
    i32 error = 0;
    u32 bytes = 0;
    for (;;) {
        if (__atomic_load_n(&p->cancelled, __ATOMIC_ACQUIRE)) {
            error = WSA_OPERATION_ABORTED;
            break;
        }
        struct pollfd fd = {p->fd, (short)(p->sending ? POLLOUT : POLLIN), 0};
        int ready = poll(&fd, 1, 100);
        if (ready < 0) {
            if (errno == EINTR) continue;
            error = (i32)map_errno(errno);
            break;
        }
        if (!ready) continue;
        if (__atomic_load_n(&p->cancelled, __ATOMIC_ACQUIRE)) {
            error = WSA_OPERATION_ABORTED;
            break;
        }
        struct iovec iov[64];
        for (u32 i = 0; i < p->count; ++i) {
            iov[i].iov_base = p->bufs[i].buf;
            iov[i].iov_len = p->bufs[i].len;
        }
        struct sockaddr_storage addr = {};
        struct msghdr msg = {};
        msg.msg_iov = iov;
        msg.msg_iovlen = p->count;
        if (p->sending && p->tolen) {
            msg.msg_name = &p->to;
            msg.msg_namelen = p->tolen;
        } else if (p->from && p->fromlen) {
            msg.msg_name = &addr;
            msg.msg_namelen = sizeof(addr);
        }
        ssize_t n = p->sending ? sendmsg(p->fd, &msg, host_msg_flags((i32)p->flags) | MSG_DONTWAIT | MSG_NOSIGNAL)
                               : recvmsg(p->fd, &msg, host_msg_flags((i32)p->flags) | MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR) continue;
            error = (i32)map_errno(errno);
            break;
        }
        bytes = (u32)n;
        if (p->from && p->fromlen) {
            i32 capacity = *p->fromlen;
            if (capacity > 0) {
                usize ncopy = (usize)capacity < msg.msg_namelen ? (usize)capacity : msg.msg_namelen;
                memcpy(p->from, &addr, ncopy);
                sockaddr_host_to_win(p->from, ncopy);
            }
            *p->fromlen = (i32)msg.msg_namelen;
        }
        break;
    }
    if (p->completion) {
        p->ov->InternalHigh = bytes;
        __atomic_store_n(&p->ov->Internal, (u32)error, __ATOMIC_RELEASE);
        kernel32_queue_socket_apc(p->initiating_thread, p->completion, (u32)error, bytes,
                                  (u32)(uptr)p->ov, 0);
    } else {
        overlapped_complete(p->socket, p->ov, bytes, error);
    }
    close(p->fd);
    __atomic_store_n(&p->done, 1u, __ATOMIC_RELEASE);
    return nullptr;
}

static void reap_pending(SocketObj* obj, bool cancel) {
    PendingRecv** link = &obj->pending;
    while (*link) {
        PendingRecv* p = *link;
        if (cancel) __atomic_store_n(&p->cancelled, 1u, __ATOMIC_RELEASE);
        if (cancel || __atomic_load_n(&p->done, __ATOMIC_ACQUIRE)) {
            *link = p->next;
            mew4g_thread_join(p->thread, nullptr);
            free(p->bufs);
            free(p);
        } else {
            link = &p->next;
        }
    }
}

static i32 submit_socket_io(u32 s, WSABUF* bufs, u32 count, u32 flags, bool sending,
                            const void* to, i32 tolen, void* from, i32* fromlen,
                            void* overlapped, void* completion) {
    if (!bufs || !count || count > 64 || !overlapped ||
        (to && (tolen < 0 || (usize)tolen > sizeof(sockaddr_storage))) ||
        (from && (!fromlen || *fromlen < 0))) {
        wsa_set_last_error(10014); return SOCKET_ERROR;
    }
    PendingRecvGuard guard;
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    reap_pending(obj, false);
    PendingRecv* p = (PendingRecv*)calloc(1, sizeof(*p));
    if (!p) { wsa_set_last_error(WSAENOBUFS); return SOCKET_ERROR; }
    p->bufs = (WSABUF*)malloc(count * sizeof(*p->bufs));
    p->fd = dup(obj->fd);
    if (!p->bufs || p->fd < 0) {
        if (p->fd >= 0) close(p->fd);
        free(p->bufs); free(p); wsa_set_last_error(WSAENOBUFS); return SOCKET_ERROR;
    }
    memcpy(p->bufs, bufs, count * sizeof(*bufs));
    p->count = count; p->socket = s; p->flags = flags; p->sending = sending;
    p->from = from; p->fromlen = fromlen;
    if (to) {
        if (!sockaddr_win_to_host(to, tolen, &p->to, &p->tolen)) {
            close(p->fd); free(p->bufs); free(p); wsa_set_last_error(10014); return SOCKET_ERROR;
        }
    }
    p->completion = (u32)(uptr)completion;
    p->initiating_thread = guest_thread_current_id();
    p->ov = (WSAOVERLAPPED*)overlapped;
    if (p->ov->hEvent) {
        u32 ev = p->ov->hEvent;
        if (!handle_get(ev, HANDLE_EVENT) && !handle_get(ev, HANDLE_WSAEVENT))
            ev &= ~1u;
        ResetEvent(ev);
    }
    p->ov->InternalHigh = 0;
    __atomic_store_n(&p->ov->Internal, STATUS_PENDING_, __ATOMIC_RELEASE);
    p->thread = mew4g_thread_create("mew4g-wsaio", pending_recv_worker, p, 0, 0);
    if (!p->thread) {
        __atomic_store_n(&p->ov->Internal, WSAENOBUFS, __ATOMIC_RELEASE);
        close(p->fd); free(p->bufs); free(p); wsa_set_last_error(WSAENOBUFS); return SOCKET_ERROR;
    }
    p->next = obj->pending;
    obj->pending = p;
    wsa_set_last_error(WSA_IO_PENDING);
    return SOCKET_ERROR;
}

static int ioctl_nonblock(int fd, bool enable) {
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return -1;
    if (enable)
        flags |= O_NONBLOCK;
    else
        flags &= ~O_NONBLOCK;
    return fcntl(fd, F_SETFL, flags);
}

extern "C" {

static u32 g_wsa_startup_refs = 0;

i32 MEW4GAPI sock_WSAStartup(u16 version, WSADATA* data) {
    if (!data)
        return 10022; // WSAEINVAL
    u8 major = (u8)(version & 0xff);
    u8 minor = (u8)((version >> 8) & 0xff);
    if (major < 1) {
        wsa_set_last_error(WSAVERNOTSUPPORTED);
        return WSAVERNOTSUPPORTED;
    }
    u16 negotiated;
    if (major == 1)
        negotiated = (minor == 0) ? 0x0001 : 0x0101;
    else if (major == 2)
        negotiated = (minor <= 2) ? version : 0x0202;
    else
        negotiated = 0x0202;
    memset(data, 0, sizeof(*data));
    data->wVersion = negotiated;
    data->wHighVersion = 0x0202;
    strncpy(data->szDescription, "mew4g winsock", sizeof(data->szDescription) - 1);
    strncpy(data->szSystemStatus, "running", sizeof(data->szSystemStatus) - 1);
    data->iMaxSockets = 0;
    data->iMaxUdpDg = 1472;
    data->lpVendorInfo = nullptr;
    __atomic_add_fetch(&g_wsa_startup_refs, 1, __ATOMIC_RELAXED);
    LOG_DEBUG("ws2_32: WSAStartup(0x%04x) -> 0x%04x", version, negotiated);
    return 0;
}

i32 MEW4GAPI sock_WSACleanup(void) {
    // Each WSAStartup must be balanced; cleanup after the last reference (or
    // without one) is WSANOTINITIALISED.
    for (;;) {
        u32 refs = __atomic_load_n(&g_wsa_startup_refs, __ATOMIC_RELAXED);
        if (!refs) {
            wsa_set_last_error(10093); // WSANOTINITIALISED
            return -1;
        }
        if (__atomic_compare_exchange_n(&g_wsa_startup_refs, &refs, refs - 1, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
            return 0;
    }
}

// Called when the guest asks to close/quit. Blocks started before this point
// abort at their next poll instead of delaying shutdown in a kernel connect().
void ws2_32_abort_pending(void) {
    __atomic_add_fetch(&g_abort_generation, 1, __ATOMIC_ACQ_REL);
}

i32 MEW4GAPI sock_WSAGetLastError(void) {
    return wsa_get_last_error();
}

void MEW4GAPI sock_WSASetLastError(i32 err) {
    wsa_set_last_error(err);
}

u32 MEW4GAPI sock_socket(i32 af, i32 type, i32 protocol) {
    int family = host_family(af);
    int htype = host_type(type);
    if (family < 0 || htype < 0) {
        wsa_set_last_error(10047); // WSAEAFNOSUPPORT / WSAESOCKTNOSUPPORT
        return INVALID_SOCKET;
    }
    int fd = ::socket(family, htype, host_proto(protocol));
    if (fd < 0) {
        set_wsa_error(errno);
        return INVALID_SOCKET;
    }
    return win_socket(fd, family, htype);
}

i32 MEW4GAPI sock_closesocket(u32 s) {
    PendingRecvGuard guard;
    mew4g_mutex_lock(&g_socket_lock);
    SocketObj* obj = (SocketObj*)handle_get(s, HANDLE_SOCKET);
    if (!obj || !handle_close(s, nullptr, nullptr, HANDLE_NONE, true)) {
        mew4g_mutex_unlock(&g_socket_lock);
        wsa_set_last_error(WSAENOTSOCK);
        return SOCKET_ERROR;
    }
    mew4g_mutex_unlock(&g_socket_lock);
    async_sel_forget(s);
    for (PendingRecv* p = obj->pending; p; p = p->next)
        __atomic_store_n(&p->cancelled, 1u, __ATOMIC_RELEASE);
    // Wake blocking operations before waiting for overlapped receives.
    ::shutdown(obj->fd, SHUT_RDWR);
    reap_pending(obj, true);
    mew4g_mutex_lock(&g_wsa_event_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_wsa_assocs); ++i)
        if (g_wsa_assocs[i].used && g_wsa_assocs[i].socket == s)
            g_wsa_assocs[i].used = false;
    mew4g_mutex_unlock(&g_wsa_event_lock);
    iocp_forget_handle(s);
    mew4g_mutex_lock(&g_socket_lock);
    bool last = --obj->refs == 0;
    mew4g_mutex_unlock(&g_socket_lock);
    if (last) { close(obj->fd); free(obj); }
    return 0;
}

i32 MEW4GAPI sock_bind(u32 s, const void* name, i32 namelen) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    if (!sockaddr_win_to_host(name, namelen, &ss, &sl)) { wsa_set_last_error(10014); return SOCKET_ERROR; }
    if (::bind(obj->fd, (const struct sockaddr*)&ss, sl) != 0) {
        set_wsa_error(errno);
        return SOCKET_ERROR;
    }
    return 0;
}

// Winsock's default connect timeout is about 21 seconds. Linux leaves a
// blocking connect() to a blackholed address for the full SYN retry schedule
// (over two minutes), which makes the game look frozen when its shutdown path
// waits for a network worker thread.
constexpr u32 WIN_CONNECT_TIMEOUT_MS = 21000;

static int connect_abort_generation(void) {
    return (int)__atomic_load_n(&g_abort_generation, __ATOMIC_ACQUIRE);
}

// Poll a connect() that was started non-blocking, in short slices so a close
// request can abort it immediately.
static int wait_connect_result(int fd, u32 generation, u32 handle) {
    u64 start = time_monotonic_ns();
    const u64 timeout_ns = (u64)WIN_CONNECT_TIMEOUT_MS * 1000000ull;
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLOUT;
    for (;;) {
        if ((u32)connect_abort_generation() != generation || !socket_alive(handle)) {
            errno = ECANCELED;
            return -1;
        }
        u64 elapsed = time_monotonic_ns() - start;
        if (elapsed >= timeout_ns) {
            errno = ETIMEDOUT;
            return -1;
        }
        u32 remain_ms = (u32)((timeout_ns - elapsed) / 1000000ull);
        int slice = remain_ms > 50 ? 50 : (int)remain_ms;
        if (slice <= 0)
            slice = 1;
        pfd.revents = 0;
        int rc = poll(&pfd, 1, slice);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (rc == 0)
            continue;
        int so_error = 0;
        socklen_t len = sizeof(so_error);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_error, &len) != 0)
            return -1;
        if (so_error) {
            errno = so_error;
            return -1;
        }
        return 0;
    }
}

i32 MEW4GAPI sock_connect(u32 s, const void* name, i32 namelen) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    if (!sockaddr_win_to_host(name, namelen, &ss, &sl)) { wsa_set_last_error(10014); return SOCKET_ERROR; }

    int flags = fcntl(obj->fd, F_GETFL, 0);
    bool nonblocking = __atomic_load_n(&obj->nonblocking, __ATOMIC_ACQUIRE) || (flags >= 0 && (flags & O_NONBLOCK));
    if (nonblocking) {
        int rc = ::connect(obj->fd, (const struct sockaddr*)&ss, sl);
        int error = errno;
        if (rc != 0) {
            errno = error;
            // Windows reports an in-progress non-blocking connect as
            // WSAEWOULDBLOCK, not WSAEINPROGRESS. Only mark connect_started
            // when the connection is actually in progress.
            if (errno == EINPROGRESS || errno == EALREADY) {
                __atomic_store_n(&obj->connect_started, true, __ATOMIC_RELEASE);
                wsa_set_last_error(WSAEWOULDBLOCK);
            } else {
                set_wsa_error(errno);
            }
            return SOCKET_ERROR;
        }
        return 0;
    }

    // Blocking socket: start the connect non-blocking and poll it so the
    // Winsock timeout applies and a quit request can cancel it. Restore the
    // socket's blocking mode before returning either way.
    u32 generation = (u32)connect_abort_generation();
    if (flags < 0 || fcntl(obj->fd, F_SETFL, flags | O_NONBLOCK) != 0) {
        if (::connect(obj->fd, (const struct sockaddr*)&ss, sl) != 0) {
            set_wsa_error(errno);
            return SOCKET_ERROR;
        }
        return 0;
    }

    int rc = ::connect(obj->fd, (const struct sockaddr*)&ss, sl);
    int err = errno;
    if (rc != 0 && err != EINPROGRESS && err != EALREADY)
        rc = -1;
    else if (rc != 0)
        rc = wait_connect_result(obj->fd, generation, s);

    int result_errno = rc == 0 ? 0 : (rc < 0 && (err != EINPROGRESS && err != EALREADY) ? err : errno);
    if (!__atomic_load_n(&obj->nonblocking, __ATOMIC_ACQUIRE)) {
        if (fcntl(obj->fd, F_SETFL, flags) != 0) {
            // Best effort: the connect result is still what the guest should see.
        }
    }
    if (rc != 0) {
        set_wsa_error(result_errno);
        return SOCKET_ERROR;
    }
    return 0;
}

i32 MEW4GAPI sock_listen(u32 s, i32 backlog) {
    SocketRef obj(s);
    if (!obj) {
        wsa_set_last_error(WSAENOTSOCK);
        return SOCKET_ERROR;
    }
    if (::listen(obj->fd, backlog) != 0) {
        set_wsa_error(errno);
        return SOCKET_ERROR;
    }
    __atomic_store_n(&obj->listening, true, __ATOMIC_RELEASE);
    return 0;
}

static void wsa_event_rearm_accept(u32 socket) {
    mew4g_mutex_lock(&g_wsa_event_lock);
    for (u32 i = 0; i < ARRAY_SIZE(g_wsa_assocs); ++i)
        if (g_wsa_assocs[i].used && g_wsa_assocs[i].socket == socket)
            g_wsa_assocs[i].disabled &= ~FD_ACCEPT_E;
    mew4g_mutex_unlock(&g_wsa_event_lock);
}

u32 MEW4GAPI sock_accept(u32 s, void* name, i32* namelen) {
    SocketRef obj(s);
    if (!obj) {
        wsa_set_last_error(WSAENOTSOCK);
        return INVALID_SOCKET;
    }
    if ((name && !namelen) || (name && *namelen < 0)) {
        wsa_set_last_error(10014); // WSAEFAULT
        return INVALID_SOCKET;
    }
    // Copy what the accepted socket needs so the guest can close this listener
    // from another thread while this one is parked here.
    int listen_fd = obj->fd;
    int family = obj->family;
    int type = obj->type;
    bool blocking = !__atomic_load_n(&obj->nonblocking, __ATOMIC_ACQUIRE);
    int abort_gen = connect_abort_generation();
    struct sockaddr_storage ss;
    socklen_t len = sizeof(ss);
    int fd;
    async_sel_consume(s, FD_ACCEPT_E);
    for (;;) {
        if (blocking) {
            // Windows closesocket() aborts an accept() another thread is waiting
            // in. Neither close() nor shutdown() wakes a listening socket on the
            // host, so poll in slices before calling accept() and give up once
            // the guest closes it or asks to quit.
            struct pollfd pfd = {listen_fd, POLLIN, 0};
            int rc = poll(&pfd, 1, 50);
            if (rc < 0) {
                if (errno == EINTR)
                    continue;
                set_wsa_error(errno);
                return INVALID_SOCKET;
            }
            if (!socket_alive(s) || connect_abort_generation() != abort_gen ||
                (pfd.revents & POLLNVAL)) {
                wsa_set_last_error(WSAENOTSOCK);
                return INVALID_SOCKET;
            }
            if (rc == 0)
                continue;
        }
        len = sizeof(ss);
        fd = ::accept(listen_fd, (struct sockaddr*)&ss, &len);
        if (fd >= 0) {
            wsa_event_rearm_accept(s);
            break;
        }
        if (errno == EINTR)
            continue;
        if (!blocking || (errno != EAGAIN && errno != EWOULDBLOCK)) {
            set_wsa_error(errno);
            return INVALID_SOCKET;
        }
    }
    if (name && namelen) {
        i32 copy = *namelen < (i32)len ? *namelen : (i32)len;
        memcpy(name, &ss, (usize)copy);
        sockaddr_host_to_win(name, (usize)copy);
        *namelen = (i32)len;
    }
    return win_socket(fd, family, type);
}

i32 MEW4GAPI sock_send(u32 s, const char* buf, i32 len, i32 flags) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    if (len < 0) { wsa_set_last_error(10022); return SOCKET_ERROR; }
    ssize_t n = ::send(obj->fd, buf, (usize)len,
                       host_msg_flags(flags) | MSG_NOSIGNAL);
    if (n < 0) {
        int error = errno;
        if (error == EAGAIN || error == EWOULDBLOCK) {
            if (!__atomic_load_n(&obj->nonblocking, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&obj->snd_timeout_ms, __ATOMIC_ACQUIRE)) {
                wsa_set_last_error(WSAETIMEDOUT);
                return SOCKET_ERROR;
            }
            async_sel_consume(s, FD_WRITE_E);
        }
        set_wsa_error(error); return SOCKET_ERROR;
    }
    return (i32)n;
}

// A receive that hits the guest's SO_RCVTIMEO fails with WSAETIMEDOUT on
// Windows. The host reports it as EAGAIN, so translate it for blocking sockets
// instead of leaving the engine to retry a receive that will never complete.
static void set_recv_error(SocketObj* obj) {
    if (errno == EAGAIN && !__atomic_load_n(&obj->nonblocking, __ATOMIC_ACQUIRE) && __atomic_load_n(&obj->rcv_timeout_ms, __ATOMIC_ACQUIRE))
        wsa_set_last_error(WSAETIMEDOUT);
    else
        set_wsa_error(errno);
}

i32 MEW4GAPI sock_recv(u32 s, char* buf, i32 len, i32 flags) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    if (len < 0) { wsa_set_last_error(10022); return SOCKET_ERROR; }
    ssize_t n = ::recv(obj->fd, buf, (usize)len, host_msg_flags(flags));
    int error = errno;
    async_sel_consume(s, FD_READ_E);
    if (n < 0) { errno = error; set_recv_error(obj); return SOCKET_ERROR; }
    return (i32)n;
}

i32 MEW4GAPI sock_sendto(u32 s, const char* buf, i32 len, i32 flags, const void* to,
                       i32 tolen) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    if (len < 0 || tolen < 0) { wsa_set_last_error(10022); return SOCKET_ERROR; }
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    const struct sockaddr* dst = nullptr;
    if (to && tolen > 0) {
        if (!sockaddr_win_to_host(to, tolen, &ss, &sl)) { wsa_set_last_error(10014); return SOCKET_ERROR; }
        dst = (const struct sockaddr*)&ss;
    }
    ssize_t n = ::sendto(obj->fd, buf, (usize)len,
                         host_msg_flags(flags) | MSG_NOSIGNAL,
                         dst, sl);
    if (n < 0) {
        int error = errno;
        if ((error == EAGAIN || error == EWOULDBLOCK) &&
            !__atomic_load_n(&obj->nonblocking, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&obj->snd_timeout_ms, __ATOMIC_ACQUIRE)) {
            wsa_set_last_error(WSAETIMEDOUT);
            return SOCKET_ERROR;
        }
        set_wsa_error(error);
        return SOCKET_ERROR;
    }
    return (i32)n;
}

i32 MEW4GAPI sock_recvfrom(u32 s, char* buf, i32 len, i32 flags, void* from,
                         i32* fromlen) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    if (len < 0) { wsa_set_last_error(10022); return SOCKET_ERROR; }
    if (from && (!fromlen || *fromlen < 0)) { wsa_set_last_error(10014); return SOCKET_ERROR; }
    struct sockaddr_storage ss;
    socklen_t sl = sizeof(ss);
    ssize_t n = ::recvfrom(obj->fd, buf, (usize)len, host_msg_flags(flags),
                           (struct sockaddr*)&ss, &sl);
    int error = errno;
    async_sel_consume(s, FD_READ_E);
    if (n < 0) { errno = error; set_recv_error(obj); return SOCKET_ERROR; }
    if (from && fromlen) {
        i32 copy = *fromlen < (i32)sl ? *fromlen : (i32)sl;
        memcpy(from, &ss, (usize)copy);
        sockaddr_host_to_win(from, (usize)copy);
        *fromlen = (i32)sl;
    }
    return (i32)n;
}

i32 MEW4GAPI sock_shutdown(u32 s, i32 how) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    if (::shutdown(obj->fd, how) != 0) { set_wsa_error(errno); return SOCKET_ERROR; }
    return 0;
}

i32 MEW4GAPI sock_getsockname(u32 s, void* name, i32* namelen) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    if (!name || !namelen || *namelen < 0) { wsa_set_last_error(10014); return SOCKET_ERROR; }
    socklen_t len = (socklen_t)*namelen;
    if (::getsockname(obj->fd, (struct sockaddr*)name, &len) != 0) {
        set_wsa_error(errno);
        return SOCKET_ERROR;
    }
    sockaddr_host_to_win(name, (usize)(*namelen < (i32)len ? *namelen : (i32)len));
    *namelen = (i32)len;
    return 0;
}

i32 MEW4GAPI sock_getpeername(u32 s, void* name, i32* namelen) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    if (!name || !namelen || *namelen < 0) { wsa_set_last_error(10014); return SOCKET_ERROR; }
    socklen_t len = (socklen_t)*namelen;
    if (::getpeername(obj->fd, (struct sockaddr*)name, &len) != 0) {
        set_wsa_error(errno);
        return SOCKET_ERROR;
    }
    sockaddr_host_to_win(name, (usize)(*namelen < (i32)len ? *namelen : (i32)len));
    *namelen = (i32)len;
    return 0;
}

static int host_level(int level) {
    if (level == SOL_SOCKET_WIN)
        return SOL_SOCKET;
    return level;
}

static int host_optname(int level, int opt) {
    if (level == (int)SOL_SOCKET_WIN) {
        switch (opt) {
        case SO_DEBUG_WIN: return SO_DEBUG;
        case 0x0002: return SO_ACCEPTCONN;
        case SO_REUSEADDR_WIN: return SO_REUSEADDR;
        case SO_ERROR_WIN: return SO_ERROR;
        case SO_TYPE_WIN: return SO_TYPE;
        case SO_RCVBUF_WIN: return SO_RCVBUF;
        case SO_SNDBUF_WIN: return SO_SNDBUF;
        case SO_KEEPALIVE_WIN: return SO_KEEPALIVE;
        case SO_BROADCAST_WIN: return SO_BROADCAST;
        case SO_DONTROUTE_WIN: return SO_DONTROUTE;
        case SO_OOBINLINE_WIN: return SO_OOBINLINE;
        // SO_LINGER needs a struct conversion, handled by the callers.
        default: return -1;
        }
    }
    if (level == IPPROTO_IP) {
        switch (opt) {
        case 1: return IP_OPTIONS;
        case 2: return IP_HDRINCL;
        case 19: return IP_PKTINFO;
        case WIN_IP_TOS: return IP_TOS;
        case WIN_IP_TTL: return IP_TTL;
        case WIN_IP_MULTICAST_IF: return IP_MULTICAST_IF;
        case WIN_IP_MULTICAST_TTL: return IP_MULTICAST_TTL;
        case WIN_IP_MULTICAST_LOOP: return IP_MULTICAST_LOOP;
        case WIN_IP_ADD_MEMBERSHIP: return IP_ADD_MEMBERSHIP;
        case WIN_IP_DROP_MEMBERSHIP: return IP_DROP_MEMBERSHIP;
        default: return -1;
        }
    }
    if (level == IPPROTO_IPV6) {
        switch (opt) {
        case WIN_IPV6_UNICAST_HOPS: return IPV6_UNICAST_HOPS;
        case WIN_IPV6_MULTICAST_IF: return IPV6_MULTICAST_IF;
        case WIN_IPV6_MULTICAST_HOPS: return IPV6_MULTICAST_HOPS;
        case WIN_IPV6_MULTICAST_LOOP: return IPV6_MULTICAST_LOOP;
        case WIN_IPV6_ADD_MEMBERSHIP: return IPV6_ADD_MEMBERSHIP;
        case WIN_IPV6_DROP_MEMBERSHIP: return IPV6_DROP_MEMBERSHIP;
        case WIN_IPV6_V6ONLY: return IPV6_V6ONLY;
        case 19: return IPV6_RECVPKTINFO;
        case 21: return IPV6_RECVHOPLIMIT;
        case 39: return IPV6_TCLASS;
        default: return -1;
        }
    }
    if (level == IPPROTO_TCP && opt == (int)TCP_NODELAY_WIN)
        return TCP_NODELAY;
    return -1;
}

// Windows passes timeouts as a DWORD of milliseconds; the host wants a
// timeval. Without this conversion a guest's receive timeout is rejected and
// the engine blocks in recv() waiting for a peer that never answers.
static bool set_socket_timeout(SocketObj* obj, int win_opt, const char* value, i32 len) {
    u32 ms = (value && len >= (i32)sizeof(u32)) ? *(const u32*)value : 0;
    struct timeval tv;
    tv.tv_sec = (time_t)(ms / 1000);
    tv.tv_usec = (suseconds_t)((ms % 1000) * 1000);
    int host_opt = win_opt == (int)SO_RCVTIMEO_WIN ? SO_RCVTIMEO : SO_SNDTIMEO;
    if (::setsockopt(obj->fd, SOL_SOCKET, host_opt, &tv, sizeof(tv)) != 0)
        return false;
    if (win_opt == (int)SO_RCVTIMEO_WIN)
        __atomic_store_n(&obj->rcv_timeout_ms, ms, __ATOMIC_RELEASE);
    else
        __atomic_store_n(&obj->snd_timeout_ms, ms, __ATOMIC_RELEASE);
    return true;
}

static bool get_socket_timeout(SocketObj* obj, int win_opt, char* value, i32* len) {
    struct timeval tv = {};
    socklen_t sl = sizeof(tv);
    int host_opt = win_opt == (int)SO_RCVTIMEO_WIN ? SO_RCVTIMEO : SO_SNDTIMEO;
    if (::getsockopt(obj->fd, SOL_SOCKET, host_opt, &tv, &sl) != 0)
        return false;
    if (value && len && *len >= (i32)sizeof(u32)) {
        u32 ms = (u32)(tv.tv_sec * 1000 + tv.tv_usec / 1000);
        memcpy(value, &ms, sizeof(ms));
        *len = (i32)sizeof(ms);
    }
    return true;
}

i32 MEW4GAPI sock_setsockopt(u32 s, i32 level, i32 opt, const char* value, i32 len) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    if (!value || len < 0) { wsa_set_last_error(10014); return SOCKET_ERROR; }
    if (level == (i32)SOL_SOCKET_WIN) {
        if (opt == (i32)SO_RCVTIMEO_WIN || opt == (i32)SO_SNDTIMEO_WIN) {
            if (len < (i32)sizeof(u32)) { wsa_set_last_error(10014); return SOCKET_ERROR; }
            if (!set_socket_timeout(obj, opt, value, len)) {
                set_wsa_error(errno);
                return SOCKET_ERROR;
            }
            return 0;
        }
        if (opt == (i32)SO_LINGER_WIN) {
            if (len < 4) { wsa_set_last_error(10014); return SOCKET_ERROR; }
            u16 onoff = 0, secs = 0;
            memcpy(&onoff, value, sizeof(onoff));
            memcpy(&secs, value + sizeof(onoff), sizeof(secs));
            struct linger host_linger = {onoff != 0 ? 1 : 0, (int)secs};
            if (::setsockopt(obj->fd, SOL_SOCKET, SO_LINGER, &host_linger,
                             sizeof(host_linger)) != 0) {
                set_wsa_error(errno);
                return SOCKET_ERROR;
            }
            return 0;
        }
        if (opt == (i32)SO_DONTLINGER_WIN) {
            if (len < 4) { wsa_set_last_error(10014); return SOCKET_ERROR; }
            u32 dont_linger = 0;
            memcpy(&dont_linger, value, sizeof(dont_linger));
            struct linger host_linger = {dont_linger ? 0 : 1, 0};
            if (::setsockopt(obj->fd, SOL_SOCKET, SO_LINGER, &host_linger,
                             sizeof(host_linger)) != 0) {
                set_wsa_error(errno);
                return SOCKET_ERROR;
            }
            return 0;
        }
        if (opt == (i32)SO_EXCLUSIVEADDRUSE_WIN) {
            // Exclusivity is the opposite of SO_REUSEADDR; the runtime serves
            // one guest per process, so there is no bind to reject.
            return 0;
        }
    }
    if (level == IPPROTO_IP && opt == WIN_IP_DONTFRAGMENT) {
        if (len < 4) { wsa_set_last_error(10014); return SOCKET_ERROR; }
        u32 df = 0;
        memcpy(&df, value, sizeof(df));
        int pmtu = df ? IP_PMTUDISC_DO : IP_PMTUDISC_DONT;
        if (::setsockopt(obj->fd, IPPROTO_IP, IP_MTU_DISCOVER, &pmtu, sizeof(pmtu)) != 0) {
            set_wsa_error(errno);
            return SOCKET_ERROR;
        }
        return 0;
    }
    int l = host_level(level);
    int o = host_optname(level, opt);
    if (o < 0) { wsa_set_last_error(10042); return SOCKET_ERROR; } // WSAENOPROTOOPT
    if (::setsockopt(obj->fd, l, o, value, (socklen_t)len) != 0) {
        set_wsa_error(errno);
        return SOCKET_ERROR;
    }
    return 0;
}

i32 MEW4GAPI sock_getsockopt(u32 s, i32 level, i32 opt, char* value, i32* len) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    if (!value || !len || *len < 0) { wsa_set_last_error(10014); return SOCKET_ERROR; }
    if (level == (i32)SOL_SOCKET_WIN) {
        if (opt == (i32)SO_ERROR_WIN) {
            if (*len < (i32)sizeof(i32)) { wsa_set_last_error(10014); return SOCKET_ERROR; }
            mew4g_mutex_lock(&g_wsa_event_lock);
            i32 error = __atomic_exchange_n(&obj->connect_error, 0, __ATOMIC_ACQ_REL);
            if (!error) {
                int host_error = 0; socklen_t size = sizeof(host_error);
                if (::getsockopt(obj->fd, SOL_SOCKET, SO_ERROR, &host_error, &size) != 0) {
                    int e = errno; mew4g_mutex_unlock(&g_wsa_event_lock);
                    set_wsa_error(e); return SOCKET_ERROR;
                }
                if (host_error) error = (i32)map_errno(host_error);
            }
            mew4g_mutex_unlock(&g_wsa_event_lock);
            memcpy(value, &error, sizeof(error)); *len = sizeof(error);
            return 0;
        }
        if (opt == (i32)SO_RCVTIMEO_WIN || opt == (i32)SO_SNDTIMEO_WIN) {
            if (*len < (i32)sizeof(u32)) { wsa_set_last_error(10014); return SOCKET_ERROR; }
            if (!get_socket_timeout(obj, opt, value, len)) {
                set_wsa_error(errno);
                return SOCKET_ERROR;
            }
            return 0;
        }
        if (opt == (i32)SO_LINGER_WIN) {
            if (*len < 4) { wsa_set_last_error(10014); return SOCKET_ERROR; }
            struct linger host_linger = {};
            socklen_t host_len = sizeof(host_linger);
            if (::getsockopt(obj->fd, SOL_SOCKET, SO_LINGER, &host_linger,
                             &host_len) != 0) {
                set_wsa_error(errno);
                return SOCKET_ERROR;
            }
            u16 onoff = host_linger.l_onoff ? 1 : 0;
            u16 secs = (u16)host_linger.l_linger;
            memcpy(value, &onoff, sizeof(onoff));
            memcpy(value + sizeof(onoff), &secs, sizeof(secs));
            *len = 4;
            return 0;
        }
        if (opt == (i32)SO_DONTLINGER_WIN) {
            if (*len < 4) { wsa_set_last_error(10014); return SOCKET_ERROR; }
            struct linger host_linger = {};
            socklen_t host_len = sizeof(host_linger);
            if (::getsockopt(obj->fd, SOL_SOCKET, SO_LINGER, &host_linger,
                             &host_len) != 0) {
                set_wsa_error(errno);
                return SOCKET_ERROR;
            }
            u32 dont_linger = host_linger.l_onoff ? 0 : 1;
            memcpy(value, &dont_linger, sizeof(dont_linger));
            *len = 4;
            return 0;
        }
    }
    if (level == IPPROTO_IP && opt == WIN_IP_DONTFRAGMENT) {
        if (*len < 4) { wsa_set_last_error(10014); return SOCKET_ERROR; }
        int pmtu = 0;
        socklen_t pmtu_len = sizeof(pmtu);
        if (::getsockopt(obj->fd, IPPROTO_IP, IP_MTU_DISCOVER, &pmtu, &pmtu_len) != 0) {
            set_wsa_error(errno);
            return SOCKET_ERROR;
        }
        u32 df = (pmtu == IP_PMTUDISC_DO || pmtu == IP_PMTUDISC_PROBE) ? 1 : 0;
        memcpy(value, &df, sizeof(df));
        *len = 4;
        return 0;
    }
    socklen_t sl = (socklen_t)*len;
    int l = host_level(level);
    int o = host_optname(level, opt);
    if (o < 0) { wsa_set_last_error(10042); return SOCKET_ERROR; } // WSAENOPROTOOPT
    if (::getsockopt(obj->fd, l, o, value, &sl) != 0) {
        set_wsa_error(errno);
        return SOCKET_ERROR;
    }
    *len = (i32)sl;
    return 0;
}

i32 MEW4GAPI sock_ioctlsocket(u32 s, u32 cmd, u32* arg) {
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    if (!arg) { wsa_set_last_error(10014); return SOCKET_ERROR; } // WSAEFAULT
    if (cmd == WIN_FIONBIO) {
        bool enable = *arg != 0;
        if (ioctl_nonblock(obj->fd, enable) != 0) {
            set_wsa_error(errno);
            return SOCKET_ERROR;
        }
        __atomic_store_n(&obj->nonblocking, enable, __ATOMIC_RELEASE);
        return 0;
    }
    if (cmd == WIN_FIONREAD) {
        int n = 0;
        if (::ioctl(obj->fd, FIONREAD, &n) != 0) {
            set_wsa_error(errno);
            return SOCKET_ERROR;
        }
        *arg = (u32)n;
        return 0;
    }
    // Windows fails unknown ioctl commands instead of pretending success.
    wsa_set_last_error(10022); // WSAEINVAL
    return SOCKET_ERROR;
}

i32 MEW4GAPI sock_select(i32 nfds, WinFdSet* rd, WinFdSet* wr, WinFdSet* ex,
                       struct timeval* timeout) {
    (void)nfds;
    u32 rd_cnt = rd ? rd->fd_count : 0;
    u32 wr_cnt = wr ? wr->fd_count : 0;
    u32 ex_cnt = ex ? ex->fd_count : 0;
    if (rd_cnt == 0 && wr_cnt == 0 && ex_cnt == 0) {
        wsa_set_last_error(10022); // WSAEINVAL
        return SOCKET_ERROR;
    }
    if (rd_cnt > 64 || wr_cnt > 64 || ex_cnt > 64) {
        wsa_set_last_error(10022); // WSAEINVAL
        return SOCKET_ERROR;
    }

    // The guest is 32-bit: its timeval is two i32 fields. Validate non-negative
    // and normalize tv_usec >= 1000000.
    bool has_timeout = (timeout != nullptr);
    u64 deadline_ns = 0;
    if (has_timeout) {
        i32 guest_sec = 0, guest_usec = 0;
        memcpy(&guest_sec, timeout, sizeof(guest_sec));
        memcpy(&guest_usec, (const char*)timeout + sizeof(guest_sec), sizeof(guest_usec));
        if (guest_sec < 0 || guest_usec < 0) {
            wsa_set_last_error(10022); // WSAEINVAL
            return SOCKET_ERROR;
        }
        u64 total_us = (u64)guest_sec * 1000000ull + (u64)guest_usec;
        deadline_ns = time_monotonic_ns() + total_us * 1000ull;
    }

    struct SelEntry {
        u32 handle;
        SocketObj* obj;
        short events;
        bool in_rd;
        bool in_wr;
        bool in_ex;
    };

    u32 max_entries = rd_cnt + wr_cnt + ex_cnt;
    SelEntry* entries = (SelEntry*)calloc(max_entries, sizeof(SelEntry));
    struct pollfd* pfds = (struct pollfd*)calloc(max_entries, sizeof(struct pollfd));
    if (!entries || !pfds) {
        free(entries);
        free(pfds);
        wsa_set_last_error(WSAENOBUFS);
        return SOCKET_ERROR;
    }

    auto release_entries = [&](u32 n) {
        for (u32 i = 0; i < n; i++) {
            if (!entries[i].obj) continue;
            mew4g_mutex_lock(&g_socket_lock);
            bool last = --entries[i].obj->refs == 0;
            mew4g_mutex_unlock(&g_socket_lock);
            if (last) { close(entries[i].obj->fd); free(entries[i].obj); }
        }
        free(entries);
        free(pfds);
    };

    u32 count = 0;
    auto add_handle = [&](u32 h, bool is_rd, bool is_wr, bool is_ex) -> bool {
        for (u32 i = 0; i < count; i++) {
            if (entries[i].handle == h) {
                if (is_rd) { entries[i].in_rd = true; entries[i].events |= POLLIN; }
                if (is_wr) { entries[i].in_wr = true; entries[i].events |= POLLOUT; }
                if (is_ex) {
                    entries[i].in_ex = true;
                    entries[i].events |= POLLPRI;
                    if (__atomic_load_n(&entries[i].obj->connect_started, __ATOMIC_ACQUIRE))
                        entries[i].events |= POLLOUT;
                }
                return true;
            }
        }
        mew4g_mutex_lock(&g_socket_lock);
        SocketObj* o = (SocketObj*)handle_get(h, HANDLE_SOCKET);
        if (o) ++o->refs;
        mew4g_mutex_unlock(&g_socket_lock);
        if (!o || o->fd < 0) {
            if (o) {
                mew4g_mutex_lock(&g_socket_lock);
                bool last = --o->refs == 0;
                mew4g_mutex_unlock(&g_socket_lock);
                if (last) { close(o->fd); free(o); }
            }
            return false;
        }
        SelEntry* e = &entries[count++];
        e->handle = h;
        e->obj = o;
        e->in_rd = is_rd;
        e->in_wr = is_wr;
        e->in_ex = is_ex;
        e->events = 0;
        if (is_rd) e->events |= POLLIN;
        if (is_wr) e->events |= POLLOUT;
        if (is_ex) {
            e->events |= POLLPRI;
            if (__atomic_load_n(&o->connect_started, __ATOMIC_ACQUIRE))
                e->events |= POLLOUT;
        }
        return true;
    };

    bool valid = true;
    for (u32 i = 0; i < rd_cnt && valid; i++)
        valid = add_handle(rd->fd_array[i], true, false, false);
    for (u32 i = 0; i < wr_cnt && valid; i++)
        valid = add_handle(wr->fd_array[i], false, true, false);
    for (u32 i = 0; i < ex_cnt && valid; i++)
        valid = add_handle(ex->fd_array[i], false, false, true);
    if (!valid) {
        release_entries(count);
        wsa_set_last_error(WSAENOTSOCK);
        return SOCKET_ERROR;
    }

    int abort_gen = connect_abort_generation();
    int rc = 0;
    for (;;) {
        for (u32 i = 0; i < count; i++) {
            pfds[i].fd = entries[i].obj->fd;
            pfds[i].events = entries[i].events;
            pfds[i].revents = 0;
        }
        int poll_ms = 200;
        if (has_timeout) {
            u64 now = time_monotonic_ns();
            if (now >= deadline_ns) {
                poll_ms = 0;
            } else {
                u64 rem_ms = (deadline_ns - now + 999999ull) / 1000000ull;
                poll_ms = rem_ms > 200 ? 200 : (int)rem_ms;
            }
        }
        rc = poll(pfds, count, poll_ms);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            int e = errno;
            release_entries(count);
            set_wsa_error(e);
            return SOCKET_ERROR;
        }
        bool socket_closed = false;
        for (u32 i = 0; i < count && !socket_closed; i++)
            socket_closed = !socket_alive(entries[i].handle);
        if (socket_closed || connect_abort_generation() != abort_gen) {
            release_entries(count);
            wsa_set_last_error(WSAENOTSOCK);
            return SOCKET_ERROR;
        }
        if (rc > 0)
            break;
        if (has_timeout && time_monotonic_ns() >= deadline_ns)
            break;
    }

    if (rd) rd->fd_count = 0;
    if (wr) wr->fd_count = 0;
    if (ex) ex->fd_count = 0;
    i32 total_ready = 0;
    if (rc > 0) {
        for (u32 i = 0; i < count; i++) {
            short rev = pfds[i].revents;
            if (!rev)
                continue;
            SocketObj* o = entries[i].obj;
            bool connecting = __atomic_load_n(&o->connect_started, __ATOMIC_ACQUIRE);
            bool connect_failed = false;
            if (connecting && (rev & (POLLOUT | POLLERR | POLLHUP))) {
                i32 err = __atomic_load_n(&o->connect_error, __ATOMIC_ACQUIRE);
                if (!err) {
                    int host_err = 0;
                    socklen_t elen = sizeof(host_err);
                    if (::getsockopt(o->fd, SOL_SOCKET, SO_ERROR, &host_err, &elen) == 0 && host_err) {
                        err = (i32)map_errno(host_err);
                        __atomic_store_n(&o->connect_error, err, __ATOMIC_RELEASE);
                    }
                }
                if (err) {
                    connect_failed = true;
                }
                __atomic_store_n(&o->connect_started, false, __ATOMIC_RELEASE);
            }
            if (entries[i].in_rd && (rev & (POLLIN | POLLHUP | POLLERR))) {
                rd->fd_array[rd->fd_count++] = entries[i].handle;
                total_ready++;
            }
            if (entries[i].in_wr && !connect_failed && (rev & (POLLOUT | POLLERR | POLLHUP))) {
                wr->fd_array[wr->fd_count++] = entries[i].handle;
                total_ready++;
            }
            if (entries[i].in_ex && (connect_failed || (rev & POLLPRI))) {
                ex->fd_array[ex->fd_count++] = entries[i].handle;
                total_ready++;
            }
        }
    }
    release_entries(count);
    return total_ready;
}

u32 MEW4GAPI sock_htonl(u32 v) { return htonl(v); }
u16 MEW4GAPI sock_htons(u16 v) { return htons(v); }
u32 MEW4GAPI sock_ntohl(u32 v) { return ntohl(v); }
u16 MEW4GAPI sock_ntohs(u16 v) { return ntohs(v); }

u32 MEW4GAPI sock_inet_addr(const char* s) {
    if (!s)
        return 0xffffffffu;
    struct in_addr a;
    if (inet_pton(AF_INET, s, &a) == 1)
        return a.s_addr;
    // Windows also accepts the historical shorthand forms "a.b.c", "a.b"
    // and "a", where the final part fills the remaining bytes.
    unsigned long parts[4] = {0, 0, 0, 0};
    int count = 0;
    const char* p = s;
    for (;;) {
        if (count >= 4 || !isdigit((u8)*p))
            return 0xffffffffu;
        char* end = nullptr;
        parts[count++] = strtoul(p, &end, 0);
        if (end == p)
            return 0xffffffffu;
        p = end;
        if (!*p)
            break;
        if (*p != '.')
            return 0xffffffffu;
        p++;
    }
    u32 addr = 0;
    switch (count) {
    case 1:
        if (parts[0] > 0xfffffffful) return 0xffffffffu;
        addr = (u32)parts[0];
        break;
    case 2:
        if (parts[0] > 0xff || parts[1] > 0xffffff) return 0xffffffffu;
        addr = ((u32)parts[0] << 24) | (u32)parts[1];
        break;
    case 3:
        if (parts[0] > 0xff || parts[1] > 0xff || parts[2] > 0xffff)
            return 0xffffffffu;
        addr = ((u32)parts[0] << 24) | ((u32)parts[1] << 16) | (u32)parts[2];
        break;
    case 4:
        for (int i = 0; i < 4; i++)
            if (parts[i] > 0xff) return 0xffffffffu;
        addr = ((u32)parts[0] << 24) | ((u32)parts[1] << 16) |
               ((u32)parts[2] << 8) | (u32)parts[3];
        break;
    default:
        return 0xffffffffu;
    }
    return htonl(addr);
}

char* MEW4GAPI sock_inet_ntoa(u32 addr) {
    static __thread char buf[32];
    struct in_addr a;
    a.s_addr = addr;
    if (!inet_ntop(AF_INET, &a, buf, sizeof(buf)))
        return nullptr;
    return buf;
}

i32 MEW4GAPI sock_gethostname(char* name, i32 len) {
    if (!name || len <= 0) {
        wsa_set_last_error(10014); // WSAEFAULT
        return SOCKET_ERROR;
    }
    char host[256];
    if (::gethostname(host, sizeof(host)) != 0) {
        set_wsa_error(errno);
        return SOCKET_ERROR;
    }
    host[sizeof(host) - 1] = 0;
    usize need = strlen(host) + 1;
    if (need > (usize)len) {
        // Windows reports a too-small buffer instead of truncating.
        wsa_set_last_error(10014); // WSAEFAULT
        return SOCKET_ERROR;
    }
    memcpy(name, host, need);
    return 0;
}

i32 MEW4GAPI sock___WSAFDIsSet(u32 s, WinFdSet* set) {
    if (!set || !is_guest_range(set, sizeof(u32)))
        return 0;
    unsigned char vec = 0;
    if (mincore((void*)((uptr)set & ~0xfffu), 4096, &vec) != 0) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            LOG_DEBUG("ws2_32: __WSAFDIsSet(%u) with unmapped set=%p caller=%p", s,
                      (void*)set, __builtin_return_address(0));
        }
        return 0;
    }
    if (set->fd_count > 65536)
        return 0;
    for (u32 i = 0; i < set->fd_count; i++) {
        if (set->fd_array[i] == s)
            return 1;
    }
    return 0;
}

static ADDRINFOA* copy_addrinfo(const struct addrinfo* ai) {
    if (!ai)
        return nullptr;
    ADDRINFOA* out = (ADDRINFOA*)calloc(1, sizeof(ADDRINFOA));
    if (!out)
        return nullptr;
    out->ai_flags = ai->ai_flags;
    out->ai_family = host_to_win_af(ai->ai_family);
    out->ai_socktype = ai->ai_socktype;
    out->ai_protocol = ai->ai_protocol;
    out->ai_addrlen = (u32)ai->ai_addrlen;
    if (ai->ai_addr && ai->ai_addrlen) {
        out->ai_addr = (struct sockaddr*)malloc(ai->ai_addrlen);
        if (out->ai_addr) {
            memcpy(out->ai_addr, ai->ai_addr, ai->ai_addrlen);
            sockaddr_host_to_win(out->ai_addr, ai->ai_addrlen);
        }
    }
    if (ai->ai_canonname)
        out->ai_canonname = strdup(ai->ai_canonname);
    out->ai_next = copy_addrinfo(ai->ai_next);
    return out;
}

HOSTENT* MEW4GAPI sock_gethostbyaddr(const void* addr, i32 len, i32 type) {
    (void)addr;
    (void)len;
    (void)type;
    wsa_set_last_error(11001); // WSAHOST_NOT_FOUND
    return nullptr;
}

static mew4g_mutex_t g_hostent_lock = MEW4G_MUTEX_INITIALIZER;

HOSTENT* MEW4GAPI sock_gethostbyname(const char* name) {
    LOG_DEBUG("ws2_32: gethostbyname(%s)", name ? name : "(null)");
    static __thread HOSTENT host;
    static __thread char host_name[256];
    static __thread char* aliases[2];
    static __thread char* addr_list[17];
    static __thread u32 addrs[16];
    char local_name[256];
    if (!name || !*name) {
        if (::gethostname(local_name, sizeof(local_name)) != 0) {
            wsa_set_last_error(WSAHOST_NOT_FOUND);
            return nullptr;
        }
        local_name[sizeof(local_name) - 1] = 0;
        name = local_name;
    }
    LOG_DEBUG("wsock: gethostbyname('%s')", name);
    mew4g_mutex_lock(&g_hostent_lock);
    struct hostent* h = ::gethostbyname(name);
    if (!h) {
        mew4g_mutex_unlock(&g_hostent_lock);
        LOG_DEBUG("wsock: gethostbyname('%s') -> not found", name);
        wsa_set_last_error(WSAHOST_NOT_FOUND);
        return nullptr;
    }
    LOG_DEBUG("wsock: gethostbyname('%s') -> %u address(es)", name,
              (unsigned)(h->h_addr_list ? 1 : 0));
    memset(&host, 0, sizeof(host));
    strncpy(host_name, h->h_name ? h->h_name : "", sizeof(host_name) - 1);
    host_name[sizeof(host_name) - 1] = 0;
    aliases[0] = nullptr;
    host.h_name = host_name;
    host.h_aliases = aliases;
    host.h_addrtype = AF_INET;
    host.h_length = 4;
    u32 n = 0;
    if (h->h_addr_list) {
        while (n < 16 && h->h_addr_list[n]) {
            memcpy(&addrs[n], h->h_addr_list[n], 4);
            addr_list[n] = (char*)&addrs[n];
            n++;
        }
    }
    mew4g_mutex_unlock(&g_hostent_lock);
    addr_list[n] = nullptr;
    host.h_addr_list = addr_list;
    return &host;
}

static int win_to_host_ai_flags(i32 flags) {
    int out = 0;
    if (flags & 0x0001) out |= AI_PASSIVE;
    if (flags & 0x0002) out |= AI_CANONNAME;
    if (flags & 0x0004) out |= AI_NUMERICHOST;
    if (flags & 0x0008) out |= AI_NUMERICSERV;
    if (flags & 0x0100) out |= AI_ALL;
    if (flags & 0x0400) out |= AI_ADDRCONFIG;
    if (flags & 0x0800) out |= AI_V4MAPPED;
    return out;
}

i32 MEW4GAPI sock_getaddrinfo(const char* node, const char* service, const ADDRINFOA* hints,
                            ADDRINFOA** result) {
    LOG_DEBUG("ws2_32: getaddrinfo(%s, %s)", node ? node : "(null)",
              service ? service : "(null)");
    if (!result) {
        wsa_set_last_error(WSAHOST_NOT_FOUND);
        return WSAHOST_NOT_FOUND;
    }
    *result = nullptr;
    struct addrinfo hh = {};
    if (hints) {
        hh.ai_flags = win_to_host_ai_flags(hints->ai_flags);
        hh.ai_family = win_to_host_af(hints->ai_family);
        hh.ai_socktype = hints->ai_socktype;
        hh.ai_protocol = hints->ai_protocol;
    }
    struct addrinfo* res = nullptr;
    int rc = ::getaddrinfo(node, service, hints ? &hh : nullptr, &res);
    if (rc != 0) {
        i32 err = (rc == EAI_AGAIN) ? (i32)WSATRY_AGAIN : (i32)WSAHOST_NOT_FOUND;
        wsa_set_last_error(err);
        return err;
    }
    *result = copy_addrinfo(res);
    ::freeaddrinfo(res);
    if (!*result) {
        wsa_set_last_error(WSAENOBUFS);
        return (i32)WSAENOBUFS;
    }
    return 0;
}

i32 MEW4GAPI sock_getnameinfo(const void* addr, i32 addr_len, char* host,
                             u32 host_len, char* service, u32 service_len,
                             i32 flags) {
    struct sockaddr_storage ss;
    socklen_t sl = 0;
    if (!addr || addr_len < (i32)sizeof(struct sockaddr) ||
        !sockaddr_win_to_host(addr, addr_len, &ss, &sl) ||
        (!host && host_len) || (!service && service_len)) {
        wsa_set_last_error(10014); // WSAEFAULT
        return 10014;
    }
    // Windows NI_* values differ from the host's (ws2tcpip.h: NI_NOFQDN 1,
    // NI_NUMERICHOST 2, NI_NAMEREQD 4, NI_NUMERICSERV 8, NI_DGRAM 0x10).
    int host_flags = 0;
    if (flags & 0x01) host_flags |= NI_NOFQDN;
    if (flags & 0x02) host_flags |= NI_NUMERICHOST;
    if (flags & 0x04) host_flags |= NI_NAMEREQD;
    if (flags & 0x08) host_flags |= NI_NUMERICSERV;
    if (flags & 0x10) host_flags |= NI_DGRAM;
    int rc = ::getnameinfo((const struct sockaddr*)&ss, sl,
                           host, (socklen_t)host_len,
                           service, (socklen_t)service_len, host_flags);
    if (rc == 0)
        return 0;
    u32 err;
    switch (rc) {
    case EAI_AGAIN: err = WSATRY_AGAIN; break;
    case EAI_BADFLAGS: err = 10022; break;       // WSAEINVAL
    case EAI_FAMILY: err = 10047; break;         // WSAEAFNOSUPPORT
    case EAI_MEMORY: err = 8; break;             // ERROR_NOT_ENOUGH_MEMORY
    case EAI_FAIL: err = 11003; break;           // WSANO_RECOVERY
    case EAI_SERVICE: err = 10109; break;        // WSATYPE_NOT_FOUND
#ifdef EAI_NODATA
    case EAI_NODATA: err = 11004; break;         // WSANO_DATA
#endif
    default: err = WSAHOST_NOT_FOUND; break;
    }
    LOG_DEBUG("ws2_32: getnameinfo failed host=%s serv=%s rc=%d -> %u",
              host ? host : "(null)", service ? service : "(null)", rc, err);
    wsa_set_last_error((i32)err);
    return (i32)err;
}

void MEW4GAPI sock_freeaddrinfo(ADDRINFOA* ai) {
    while (ai) {
        ADDRINFOA* next = ai->ai_next;
        free(ai->ai_addr);
        free(ai->ai_canonname);
        free(ai);
        ai = next;
    }
}

i32 MEW4GAPI sock_inet_pton(i32 af, const char* src, void* dst) {
    if (!src || !dst) {
        teb_set_last_error(10014); // WSAEFAULT
        return -1;
    }
    int host_af = win_to_host_af(af);
    if (host_af != AF_INET && host_af != AF_INET6) {
        teb_set_last_error(10047); // WSAEAFNOSUPPORT
        return -1;
    }
    return ::inet_pton(host_af, src, dst) == 1 ? 1 : 0;
}

const char* MEW4GAPI sock_inet_ntop(i32 af, const void* src, char* dst, u32 size) {
    if (!src || !dst) {
        teb_set_last_error(10014); // WSAEFAULT
        return nullptr;
    }
    int host_af = win_to_host_af(af);
    if (host_af != AF_INET && host_af != AF_INET6) {
        teb_set_last_error(10047); // WSAEAFNOSUPPORT
        return nullptr;
    }
    const char* result = ::inet_ntop(host_af, src, dst, size);
    if (!result)
        teb_set_last_error(errno == ENOSPC ? 10022 : 10047); // WSAEINVAL / WSAEAFNOSUPPORT
    return result;
}

i32 MEW4GAPI sock_InetPtonA(i32 af, const char* src, void* dst) {
    return sock_inet_pton(af, src, dst);
}

i32 MEW4GAPI sock_InetPtonW(i32 af, const u16* src, void* dst) {
    if (!src || !dst) {
        teb_set_last_error(10014); // WSAEFAULT
        return -1;
    }
    char tmp[256];
    utf16_to_utf8(src, -1, tmp, sizeof(tmp));
    return sock_inet_pton(af, tmp, dst);
}

const char* MEW4GAPI sock_InetNtopA(i32 af, const void* src, char* dst, u32 size) {
    return sock_inet_ntop(af, src, dst, size);
}

const u16* MEW4GAPI sock_InetNtopW(i32 af, const void* src, u16* dst, u32 size) {
    char tmp[256];
    const char* r = sock_inet_ntop(af, src, tmp, sizeof(tmp));
    if (!r)
        return nullptr;
    i32 need = utf8_to_utf16(r, -1, nullptr, 0);
    if (need < 0 || !dst || (u32)(need + 1) > size) {
        teb_set_last_error(10022); // WSAEINVAL
        return nullptr;
    }
    utf8_to_utf16(r, -1, dst, (i32)size);
    return dst;
}

// Parse "a.b.c.d[:port]", "[v6addr][:port]" or a bare IPv6 literal. Windows
// rejects a bare IPv6 address with AMBIGUOUS port syntax, so an unbracketed
// IPv6 string is an address only, and the port must follow a closing bracket.
static bool parse_sockaddr_text(const char* str, i32 family, bool* ipv6_out,
                                char* host, usize host_cap, u16* port_out) {
    bool ipv6 = family == 23; // AF_INET6
    const char* start = str;
    const char* end = nullptr;
    const char* port_text = nullptr;

    if (str[0] == '[') {
        const char* close = strchr(str + 1, ']');
        if (!close)
            return false;
        ipv6 = true;
        start = str + 1;
        end = close;
        if (close[1] == ':')
            port_text = close + 2;
        else if (close[1] != 0)
            return false;
    } else if (family == 0) {
        // AF_UNSPEC: more than one colon can only be IPv6.
        const char* first = strchr(str, ':');
        ipv6 = first && strchr(first + 1, ':');
    }

    if (!ipv6) {
        if (!end) {
            const char* colon = strrchr(str, ':');
            if (colon) {
                end = colon;
                port_text = colon + 1;
            } else {
                end = str + strlen(str);
            }
        }
    } else if (!end) {
        end = str + strlen(str);
    }

    usize n = (usize)(end - start);
    if (n == 0 || n >= host_cap)
        return false;
    memcpy(host, start, n);
    host[n] = 0;

    u16 port = 0;
    if (port_text) {
        if (!*port_text)
            return false;
        u32 value = 0;
        for (const char* p = port_text; *p; p++) {
            if (*p < '0' || *p > '9')
                return false;
            value = value * 10 + (u32)(*p - '0');
            if (value > 65535)
                return false;
        }
        port = (u16)value;
    }
    *ipv6_out = ipv6;
    *port_out = port;
    return true;
}

i32 MEW4GAPI sock_WSAStringToAddressA(const char* str, i32 family,
                                    void* protocol_info, void* addr, i32* addr_len) {
    (void)protocol_info;
    if (!str || !addr || !addr_len) {
        wsa_set_last_error(10014); // WSAEFAULT
        return SOCKET_ERROR;
    }
    char host[128];
    bool ipv6 = false;
    u16 port = 0;
    if (!parse_sockaddr_text(str, family, &ipv6, host, sizeof(host), &port)) {
        wsa_set_last_error(10022); // WSAEINVAL
        return SOCKET_ERROR;
    }
    if (ipv6) {
        if (*addr_len < (i32)sizeof(struct sockaddr_in6)) {
            *addr_len = sizeof(struct sockaddr_in6);
            wsa_set_last_error(10014);
            return SOCKET_ERROR;
        }
        // Validate into a temporary first: a failed conversion must not
        // modify the caller's sockaddr.
        struct in6_addr parsed;
        if (::inet_pton(AF_INET6, host, &parsed) != 1) {
            wsa_set_last_error(10022);
            return SOCKET_ERROR;
        }
        struct sockaddr_in6* sin6 = (struct sockaddr_in6*)addr;
        memset(sin6, 0, sizeof(*sin6));
        sin6->sin6_family = 23; // WinSock AF_INET6 (host AF_INET6 is 10)
        sin6->sin6_port = htons(port);
        sin6->sin6_addr = parsed;
        *addr_len = sizeof(*sin6);
        return 0;
    }
    if (*addr_len < (i32)sizeof(struct sockaddr_in)) {
        *addr_len = sizeof(struct sockaddr_in);
        wsa_set_last_error(10014); // WSAEFAULT
        return SOCKET_ERROR;
    }
    struct in_addr parsed;
    if (::inet_pton(AF_INET, host, &parsed) != 1) {
        wsa_set_last_error(10022);
        return SOCKET_ERROR;
    }
    struct sockaddr_in* sin = (struct sockaddr_in*)addr;
    memset(sin, 0, sizeof(*sin));
    sin->sin_family = AF_INET;
    sin->sin_port = htons(port);
    sin->sin_addr = parsed;
    *addr_len = sizeof(*sin);
    return 0;
}

i32 MEW4GAPI sock_WSAStringToAddressW(const u16* str, i32 family,
                                    void* protocol_info, void* addr, i32* addr_len) {
    char tmp[256];
    utf16_to_utf8(str, -1, tmp, sizeof(tmp));
    return sock_WSAStringToAddressA(tmp, family, protocol_info, addr, addr_len);
}

i32 MEW4GAPI sock_WSAAddressToStringA(const void* addr, u32 addr_len,
                                    void* protocol_info, char* str, u32* str_len) {
    (void)protocol_info;
    if (!addr || addr_len < sizeof(u16) || !str_len) {
        wsa_set_last_error(10022); // WSAEINVAL
        return SOCKET_ERROR;
    }
    u16 af = 0;
    memcpy(&af, addr, sizeof(af));
    int host_af = win_to_host_af(af);
    char ip[64];
    char full[128];
    int n = -1;
    if (host_af == AF_INET6 && addr_len >= sizeof(struct sockaddr_in6)) {
        const struct sockaddr_in6* sin6 = (const struct sockaddr_in6*)addr;
        if (!::inet_ntop(AF_INET6, &sin6->sin6_addr, ip, sizeof(ip))) {
            wsa_set_last_error(10022);
            return SOCKET_ERROR;
        }
        if (sin6->sin6_port)
            n = snprintf(full, sizeof(full), "[%s]:%u", ip, ntohs(sin6->sin6_port));
        else
            n = snprintf(full, sizeof(full), "%s", ip);
    } else if (host_af == AF_INET && addr_len >= sizeof(struct sockaddr_in)) {
        const struct sockaddr_in* sin = (const struct sockaddr_in*)addr;
        if (!::inet_ntop(AF_INET, &sin->sin_addr, ip, sizeof(ip))) {
            wsa_set_last_error(10022);
            return SOCKET_ERROR;
        }
        if (sin->sin_port)
            n = snprintf(full, sizeof(full), "%s:%u", ip, ntohs(sin->sin_port));
        else
            n = snprintf(full, sizeof(full), "%s", ip);
    }
    if (n < 0) {
        wsa_set_last_error(10022);
        return SOCKET_ERROR;
    }
    if (!str || *str_len < (u32)n + 1) {
        *str_len = (u32)n + 1;
        wsa_set_last_error(10014); // WSAEFAULT
        return SOCKET_ERROR;
    }
    memcpy(str, full, (usize)n + 1);
    *str_len = (u32)n + 1;
    return 0;
}

i32 MEW4GAPI sock_WSAAddressToStringW(const void* addr, u32 addr_len,
                                    void* protocol_info, u16* str, u32* str_len) {
    if (!str_len) {
        wsa_set_last_error(10022);
        return SOCKET_ERROR;
    }
    char tmp[128];
    u32 cap = sizeof(tmp);
    if (sock_WSAAddressToStringA(addr, addr_len, protocol_info, tmp, &cap) != 0)
        return SOCKET_ERROR;
    i32 need = utf8_to_utf16(tmp, -1, nullptr, 0) + 1;
    if (!str || *str_len < (u32)need) {
        *str_len = (u32)need;
        wsa_set_last_error(10014);
        return SOCKET_ERROR;
    }
    utf8_to_utf16(tmp, -1, str, (i32)*str_len);
    *str_len = (u32)need;
    return 0;
}

u32 MEW4GAPI sock_WSASocketA(i32 af, i32 type, i32 protocol, void* info, u32 group,
                           u32 flags) {
    (void)info; (void)group; (void)flags;
    return sock_socket(af, type, protocol);
}

u32 MEW4GAPI sock_WSASocketW(i32 af, i32 type, i32 protocol, void* info, u32 group,
                           u32 flags) {
    return sock_WSASocketA(af, type, protocol, info, group, flags);
}

i32 MEW4GAPI sock_WSAConnect(u32 s, const void* name, i32 namelen, void* caller,
                           u32 callerlen, void* sqos, void* gqos) {
    (void)caller; (void)callerlen; (void)sqos; (void)gqos;
    return sock_connect(s, name, namelen);
}

u32 MEW4GAPI sock_WSAAccept(u32 s, void* addr, i32* addrlen, void* cond, u32 context) {
    (void)cond; (void)context;
    return sock_accept(s, addr, addrlen);
}

i32 MEW4GAPI sock_WSARecvFrom(u32 s, WSABUF* bufs, u32 count, u32* received, u32* flags,
                            void* from, i32* fromlen, void* overlapped, void* completion);

static i32 socket_vector_io(u32 s, WSABUF* bufs, u32 count, u32 flags, bool sending,
                            const void* to, i32 tolen, void* from, i32* fromlen) {
    if (!bufs || !count || count > 64 || (to && tolen < 0) ||
        (from && (!fromlen || *fromlen < 0))) {
        wsa_set_last_error(10014); return SOCKET_ERROR;
    }
    SocketRef obj(s);
    if (!obj) { wsa_set_last_error(WSAENOTSOCK); return SOCKET_ERROR; }
    struct iovec iov[64];
    for (u32 i = 0; i < count; ++i) {
        iov[i].iov_base = bufs[i].buf;
        iov[i].iov_len = bufs[i].len;
    }
    struct sockaddr_storage addr = {};
    struct sockaddr_storage dst_addr = {};
    socklen_t dst_len = 0;
    struct msghdr msg = {};
    msg.msg_iov = iov;
    msg.msg_iovlen = count;
    if (to && tolen > 0) {
        if (!sockaddr_win_to_host(to, tolen, &dst_addr, &dst_len)) {
            wsa_set_last_error(10014); return SOCKET_ERROR;
        }
        msg.msg_name = &dst_addr;
        msg.msg_namelen = dst_len;
    }
    if (from) { msg.msg_name = &addr; msg.msg_namelen = sizeof(addr); }
    int hflags = host_msg_flags((i32)flags);
    ssize_t n = sending ? sendmsg(obj->fd, &msg, hflags | MSG_NOSIGNAL)
                        : recvmsg(obj->fd, &msg, hflags);
    if (n < 0) {
        int err = errno;
        if (sending) {
            if (err == EAGAIN || err == EWOULDBLOCK) {
                async_sel_consume(s, FD_WRITE_E);
                if (!__atomic_load_n(&obj->nonblocking, __ATOMIC_ACQUIRE) &&
                    __atomic_load_n(&obj->snd_timeout_ms, __ATOMIC_ACQUIRE))
                    wsa_set_last_error(10060); // WSAETIMEDOUT
                else
                    set_wsa_error(err);
            } else {
                set_wsa_error(err);
            }
        } else {
            async_sel_consume(s, FD_READ_E);
            errno = err;
            set_recv_error(obj);
        }
        return SOCKET_ERROR;
    }
    if (from) {
        usize size = (usize)*fromlen < msg.msg_namelen ? (usize)*fromlen : msg.msg_namelen;
        memcpy(from, &addr, size);
        sockaddr_host_to_win(from, size);
        *fromlen = (i32)msg.msg_namelen;
    }
    if (!sending) async_sel_consume(s, FD_READ_E);
    return (i32)n;
}

i32 MEW4GAPI sock_WSASend(u32 s, WSABUF* bufs, u32 count, u32* sent, u32 flags,
                        void* overlapped, void* completion) {
    if (!sent && !overlapped) { wsa_set_last_error(10014); return SOCKET_ERROR; }
    if (overlapped)
        return submit_socket_io(s, bufs, count, flags, true, nullptr, 0, nullptr, nullptr,
                                overlapped, completion);
    i32 n = socket_vector_io(s, bufs, count, flags, true, nullptr, 0, nullptr, nullptr);
    if (n < 0) return SOCKET_ERROR;
    if (sent) *sent = (u32)n;
    overlapped_complete(s, overlapped, (u32)n, 0);
    return 0;
}

i32 MEW4GAPI sock_WSARecv(u32 s, WSABUF* bufs, u32 count, u32* received, u32* flags,
                        void* overlapped, void* completion) {
    return sock_WSARecvFrom(s, bufs, count, received, flags, nullptr, nullptr,
                            overlapped, completion);
}

i32 MEW4GAPI sock_WSASendTo(u32 s, WSABUF* bufs, u32 count, u32* sent, u32 flags,
                          const void* to, i32 tolen, void* overlapped, void* completion) {
    if (!sent && !overlapped) { wsa_set_last_error(10014); return SOCKET_ERROR; }
    if (overlapped)
        return submit_socket_io(s, bufs, count, flags, true, to, tolen, nullptr, nullptr,
                                overlapped, completion);
    i32 n = socket_vector_io(s, bufs, count, flags, true, to, tolen, nullptr, nullptr);
    if (n < 0) return SOCKET_ERROR;
    if (sent) *sent = (u32)n;
    overlapped_complete(s, overlapped, (u32)n, 0);
    return 0;
}

i32 MEW4GAPI sock_WSARecvFrom(u32 s, WSABUF* bufs, u32 count, u32* received, u32* flags,
                            void* from, i32* fromlen, void* overlapped, void* completion) {
    if (!bufs || count == 0 || count > 64 || (!received && !overlapped) ||
        (from && (!fromlen || *fromlen < 0))) {
        wsa_set_last_error(10014); // WSAEFAULT
        return SOCKET_ERROR;
    }
    if (!overlapped) {
        i32 n = socket_vector_io(s, bufs, count, flags ? *flags : 0, false,
                                 nullptr, 0, from, fromlen);
        if (n < 0) return SOCKET_ERROR;
        *received = (u32)n;
        return 0;
    }
    if (received) *received = 0;
    return submit_socket_io(s, bufs, count, flags ? *flags : 0, false, nullptr, 0,
                            from, fromlen, overlapped, completion);
}

i32 MEW4GAPI sock_WSAIoctl(u32 s, u32 code, void* in, u32 in_size, void* out,
                         u32 out_size, u32* returned, void* overlapped,
                         void* completion) {
    (void)completion;
    if (returned)
        *returned = 0;
    if (code == WIN_FIONBIO) {
        if (!in || in_size < sizeof(u32)) {
            wsa_set_last_error(10014); // WSAEFAULT
            return SOCKET_ERROR;
        }
        i32 rc = sock_ioctlsocket(s, code, (u32*)in);
        if (rc == 0)
            overlapped_complete(s, overlapped, 0, 0);
        return rc;
    }
    if (code == WIN_FIONREAD) {
        if (!out || out_size < sizeof(u32)) {
            wsa_set_last_error(10014); // WSAEFAULT
            return SOCKET_ERROR;
        }
        i32 rc = sock_ioctlsocket(s, code, (u32*)out);
        if (rc == 0) {
            if (returned)
                *returned = sizeof(u32);
            overlapped_complete(s, overlapped, sizeof(u32), 0);
        }
        return rc;
    }
    if (code == WIN_SIO_UDP_CONNRESET) {
        SocketRef obj(s);
        if (!obj) {
            wsa_set_last_error(WSAENOTSOCK);
            return SOCKET_ERROR;
        }
        overlapped_complete(s, overlapped, 0, 0);
        return 0;
    }
    wsa_set_last_error(10045); // WSAEOPNOTSUPP
    return SOCKET_ERROR;
}

BOOL MEW4GAPI sock_WSAGetOverlappedResult(u32 s, void* overlapped, u32* transferred,
                                          BOOL wait, u32* flags) {
    SocketRef sock(s);
    if (!sock) {
        wsa_set_last_error(WSAENOTSOCK);
        return FALSE_;
    }
    if (!overlapped || !transferred) {
        wsa_set_last_error(10014); // WSAEFAULT
        return FALSE_;
    }
    WSAOVERLAPPED* ov = (WSAOVERLAPPED*)overlapped;
    while (__atomic_load_n(&ov->Internal, __ATOMIC_ACQUIRE) == STATUS_PENDING_) {
        if (!wait) { wsa_set_last_error(WSA_IO_INCOMPLETE); return FALSE_; }
        time_sleep_ms(1);
    }
    if (flags)
        *flags = 0;
    *transferred = ov->InternalHigh;
    if (ov->Internal != 0) {
        wsa_set_last_error((i32)ov->Internal);
        return FALSE_;
    }
    return TRUE_;
}

u32 MEW4GAPI sock_WSACancelAsyncRequest(u32 handle) {
    (void)handle;
    return 0;
}

// WSAAsyncGetHostByName/ByAddr post their result as a message with
// wParam = task handle and HIWORD(lParam) = error; the caller expects a hostent
// laid out in `buf`. Resolving inline keeps ordering simple, and the completion
// message is always posted so a guest waiting on it cannot stop indefinitely.
static u32 g_async_task_seq = 0x100;

static u32 async_host_post(u32 hwnd, u32 msg, char* buf, i32 buflen, const char* name,
                           const u8* addr4, i32 error) {
    u32 task = __atomic_add_fetch(&g_async_task_seq, 1, __ATOMIC_RELAXED);
    if (!error) {
        i32 name_len = (name ? (i32)strlen(name) : 0) + 1;
        i32 name_space = (name_len + 3) & ~3;
        i32 need = (i32)sizeof(HOSTENT) + name_space + 4 + 4 + 8;
        if (!buf || !addr4 || buflen < need) {
            error = 11004; // WSANO_DATA
        } else {
            u8* base = (u8*)buf;
            memset(base, 0, (usize)buflen);
            HOSTENT* h = (HOSTENT*)base;
            char* name_dst = (char*)(base + sizeof(HOSTENT));
            if (name)
                memcpy(name_dst, name, (usize)name_len);
            else
                name_dst[0] = 0;
            u8* addr_dst = (u8*)name_dst + name_space;
            memcpy(addr_dst, addr4, 4);
            char** aliases = (char**)(addr_dst + 4);
            aliases[0] = nullptr;
            char** addr_list = aliases + 1;
            addr_list[0] = (char*)addr_dst;
            addr_list[1] = nullptr;
            h->h_name = name_dst;
            h->h_aliases = aliases;
            h->h_addrtype = 2; // AF_INET
            h->h_length = 4;
            h->h_addr_list = addr_list;
        }
    }
    if (hwnd)
        PostMessageA(hwnd, msg, task, (u32)error << 16);
    else
        wsa_set_last_error(error);
    return task;
}

u32 MEW4GAPI sock_WSAAsyncGetHostByName(u32 hwnd, u32 msg, const char* name,
                                        char* buf, i32 buflen) {
    if (!hwnd || !msg) {
        wsa_set_last_error(10022); // WSAEINVAL
        return 0;
    }
    char hname[256] = {};
    u8 addr4[4] = {};
    bool found = false;
    mew4g_mutex_lock(&g_hostent_lock);
    struct hostent* h = (name && *name) ? ::gethostbyname(name) : nullptr;
    if (h && h->h_addr_list && h->h_addr_list[0] && h->h_length >= 4) {
        snprintf(hname, sizeof(hname), "%s", h->h_name ? h->h_name : name);
        memcpy(addr4, h->h_addr_list[0], 4);
        found = true;
    }
    mew4g_mutex_unlock(&g_hostent_lock);
    if (!found)
        return async_host_post(hwnd, msg, buf, buflen, name, nullptr, 11001);
    return async_host_post(hwnd, msg, buf, buflen, hname, addr4, 0);
}

u32 MEW4GAPI sock_WSAAsyncGetHostByAddr(u32 hwnd, u32 msg, const char* addr,
                                        i32 len, i32 type, char* buf, i32 buflen) {
    if (!hwnd || !msg || !addr) {
        wsa_set_last_error(10022);
        return 0;
    }
    int host_af = win_to_host_af(type);
    if (host_af < 0) {
        wsa_set_last_error(10047); // WSAEAFNOSUPPORT
        return 0;
    }
    char hname[256] = {};
    u8 a[4] = {0, 0, 0, 0};
    bool found = false;
    mew4g_mutex_lock(&g_hostent_lock);
    struct hostent* h = ::gethostbyaddr(addr, (socklen_t)len, host_af);
    if (h && h->h_name) {
        snprintf(hname, sizeof(hname), "%s", h->h_name);
        if (h->h_addr_list && h->h_addr_list[0] && h->h_length > 0) {
            usize copy = (usize)h->h_length < sizeof(a) ? (usize)h->h_length : sizeof(a);
            memcpy(a, h->h_addr_list[0], copy);
        }
        found = true;
    }
    mew4g_mutex_unlock(&g_hostent_lock);
    if (!found)
        return async_host_post(hwnd, msg, buf, buflen, nullptr, nullptr, 11001);
    return async_host_post(hwnd, msg, buf, buflen, hname, a, 0);
}

u32 MEW4GAPI sock_WSAAsyncGetProtoByName(u32 hwnd, u32 msg, const char* name,
                                         char* buf, i32 buflen) {
    (void)hwnd; (void)msg; (void)name; (void)buf; (void)buflen;
    wsa_set_last_error(10091);
    return 0;
}

u32 MEW4GAPI sock_WSAAsyncGetProtoByNumber(u32 hwnd, u32 msg, i32 number,
                                           char* buf, i32 buflen) {
    (void)hwnd; (void)msg; (void)number; (void)buf; (void)buflen;
    wsa_set_last_error(10091);
    return 0;
}

u32 MEW4GAPI sock_WSAAsyncGetServByName(u32 hwnd, u32 msg, const char* name,
                                        const char* proto, char* buf, i32 buflen) {
    (void)hwnd; (void)msg; (void)name; (void)proto; (void)buf; (void)buflen;
    wsa_set_last_error(10091);
    return 0;
}

u32 MEW4GAPI sock_WSAAsyncGetServByPort(u32 hwnd, u32 msg, i32 port,
                                        const char* proto, char* buf, i32 buflen) {
    (void)hwnd; (void)msg; (void)port; (void)proto; (void)buf; (void)buflen;
    wsa_set_last_error(10091);
    return 0;
}

u32 MEW4GAPI sock_WSASetBlockingHook(u32 proc) {
    (void)proc;
    return 0;
}

i32 MEW4GAPI sock_WSAUnhookBlockingHook(void) {
    return 0;
}

BOOL MEW4GAPI sock_WSAIsBlocking(void) {
    return FALSE_;
}

i32 MEW4GAPI sock_WSACancelBlockingCall(void) {
    return 0;
}

} // extern "C"

i32 MEW4GAPI sock_WSAAsyncSelect(u32 s, u32 hwnd, u32 msg, i32 mask);
void* MEW4GAPI sock_getprotobyname(const char* name);
void* MEW4GAPI sock_getprotobynumber(i32 proto);
void* MEW4GAPI sock_getservbyname(const char* name, const char* proto);
void* MEW4GAPI sock_getservbyport(i32 port, const char* proto);

struct NamedExport {
    const char* name;
    void* fn;
};

static const NamedExport g_exports[] = {
    {"WSAStartup", (void*)(uptr)&sock_WSAStartup},
    {"WSACleanup", (void*)(uptr)&sock_WSACleanup},
    {"WSAGetLastError", (void*)(uptr)&sock_WSAGetLastError},
    {"WSASetLastError", (void*)(uptr)&sock_WSASetLastError},
    {"socket", (void*)(uptr)&sock_socket},
    {"closesocket", (void*)(uptr)&sock_closesocket},
    {"bind", (void*)(uptr)&sock_bind},
    {"connect", (void*)(uptr)&sock_connect},
    {"listen", (void*)(uptr)&sock_listen},
    {"accept", (void*)(uptr)&sock_accept},
    {"send", (void*)(uptr)&sock_send},
    {"recv", (void*)(uptr)&sock_recv},
    {"sendto", (void*)(uptr)&sock_sendto},
    {"recvfrom", (void*)(uptr)&sock_recvfrom},
    {"shutdown", (void*)(uptr)&sock_shutdown},
    {"getsockname", (void*)(uptr)&sock_getsockname},
    {"getpeername", (void*)(uptr)&sock_getpeername},
    {"setsockopt", (void*)(uptr)&sock_setsockopt},
    {"getsockopt", (void*)(uptr)&sock_getsockopt},
    {"ioctlsocket", (void*)(uptr)&sock_ioctlsocket},
    {"select", (void*)(uptr)&sock_select},
    {"htonl", (void*)(uptr)&sock_htonl},
    {"htons", (void*)(uptr)&sock_htons},
    {"ntohl", (void*)(uptr)&sock_ntohl},
    {"ntohs", (void*)(uptr)&sock_ntohs},
    {"inet_addr", (void*)(uptr)&sock_inet_addr},
    {"inet_ntoa", (void*)(uptr)&sock_inet_ntoa},
    {"gethostname", (void*)(uptr)&sock_gethostname},
    {"__WSAFDIsSet", (void*)(uptr)&sock___WSAFDIsSet},
    {"gethostbyaddr", (void*)(uptr)&sock_gethostbyaddr},
    {"gethostbyname", (void*)(uptr)&sock_gethostbyname},
    {"getaddrinfo", (void*)(uptr)&sock_getaddrinfo},
    {"freeaddrinfo", (void*)(uptr)&sock_freeaddrinfo},
    {"getnameinfo", (void*)(uptr)&sock_getnameinfo},
    {"inet_pton", (void*)(uptr)&sock_inet_pton},
    {"inet_ntop", (void*)(uptr)&sock_inet_ntop},
    {"InetPtonA", (void*)(uptr)&sock_InetPtonA},
    {"InetPtonW", (void*)(uptr)&sock_InetPtonW},
    {"InetNtopA", (void*)(uptr)&sock_InetNtopA},
    {"InetNtopW", (void*)(uptr)&sock_InetNtopW},
    {"WSAStringToAddressA", (void*)(uptr)&sock_WSAStringToAddressA},
    {"WSAStringToAddressW", (void*)(uptr)&sock_WSAStringToAddressW},
    {"WSAAddressToStringA", (void*)(uptr)&sock_WSAAddressToStringA},
    {"WSAAddressToStringW", (void*)(uptr)&sock_WSAAddressToStringW},
    {"WSASocketA", (void*)(uptr)&sock_WSASocketA},
    {"WSASocketW", (void*)(uptr)&sock_WSASocketW},
    {"WSAConnect", (void*)(uptr)&sock_WSAConnect},
    {"WSAAccept", (void*)(uptr)&sock_WSAAccept},
    {"WSASend", (void*)(uptr)&sock_WSASend},
    {"WSAGetOverlappedResult", (void*)(uptr)&sock_WSAGetOverlappedResult},
    {"WSARecv", (void*)(uptr)&sock_WSARecv},
    {"WSASendTo", (void*)(uptr)&sock_WSASendTo},
    {"WSARecvFrom", (void*)(uptr)&sock_WSARecvFrom},
    {"WSAIoctl", (void*)(uptr)&sock_WSAIoctl},
    {"WSACancelAsyncRequest", (void*)(uptr)&sock_WSACancelAsyncRequest},
    {"WSAAsyncGetHostByName", (void*)(uptr)&sock_WSAAsyncGetHostByName},
    {"WSAAsyncGetHostByAddr", (void*)(uptr)&sock_WSAAsyncGetHostByAddr},
    {"WSAAsyncGetProtoByName", (void*)(uptr)&sock_WSAAsyncGetProtoByName},
    {"WSAAsyncGetProtoByNumber", (void*)(uptr)&sock_WSAAsyncGetProtoByNumber},
    {"WSAAsyncGetServByName", (void*)(uptr)&sock_WSAAsyncGetServByName},
    {"WSAAsyncGetServByPort", (void*)(uptr)&sock_WSAAsyncGetServByPort},
    {"WSASetBlockingHook", (void*)(uptr)&sock_WSASetBlockingHook},
    {"WSAUnhookBlockingHook", (void*)(uptr)&sock_WSAUnhookBlockingHook},
    {"WSAIsBlocking", (void*)(uptr)&sock_WSAIsBlocking},
    {"WSACancelBlockingCall", (void*)(uptr)&sock_WSACancelBlockingCall},
    {"WSACreateEvent", (void*)(uptr)&sock_WSACreateEvent},
    {"WSACloseEvent", (void*)(uptr)&sock_WSACloseEvent},
    {"WSASetEvent", (void*)(uptr)&sock_WSASetEvent},
    {"WSAResetEvent", (void*)(uptr)&sock_WSAResetEvent},
    {"WSAEventSelect", (void*)(uptr)&sock_WSAEventSelect},
    {"WSAEnumNetworkEvents", (void*)(uptr)&sock_WSAEnumNetworkEvents},
    {"WSAWaitForMultipleEvents", (void*)(uptr)&sock_WSAWaitForMultipleEvents},
    {"WSAAsyncSelect", (void*)(uptr)&sock_WSAAsyncSelect},
    {"getprotobyname", (void*)(uptr)&sock_getprotobyname},
    {"getprotobynumber", (void*)(uptr)&sock_getprotobynumber},
    {"getservbyname", (void*)(uptr)&sock_getservbyname},
    {"getservbyport", (void*)(uptr)&sock_getservbyport},
};

i32 MEW4GAPI sock_WSAAsyncSelect(u32 s, u32 hwnd, u32 msg, i32 mask) {
    SocketRef sock(s);
    if (!sock) {
        wsa_set_last_error(WSAENOTSOCK);
        return SOCKET_ERROR;
    }
    LOG_DEBUG("ws2_32: WSAAsyncSelect(s=%u hwnd=%08x msg=%04x mask=%08x)",
              s, hwnd, msg, (u32)mask);
    // lEvent = 0 disables async notification; Windows accepts it with any hwnd.
    if (mask == 0) {
        async_sel_forget(s);
        return 0;
    }
    if (!hwnd) {
        wsa_set_last_error(10022); // WSAEINVAL
        return SOCKET_ERROR;
    }
    // Windows makes the socket non-blocking when async notification is enabled.
    ioctl_nonblock(sock->fd, true);
    __atomic_store_n(&sock->nonblocking, true, __ATOMIC_RELEASE);
    async_sel_ensure_worker();

    mew4g_mutex_lock(&g_async_sel_lock);
    if (!socket_alive(s)) {
        mew4g_mutex_unlock(&g_async_sel_lock);
        wsa_set_last_error(WSAENOTSOCK);
        return SOCKET_ERROR;
    }
    WsaAsyncSel* slot = nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(g_async_sels); i++) {
        if (g_async_sels[i].used && g_async_sels[i].socket == s) {
            slot = &g_async_sels[i];
            break;
        }
    }
    if (!slot) {
        for (u32 i = 0; i < ARRAY_SIZE(g_async_sels); i++) {
            if (!g_async_sels[i].used) {
                slot = &g_async_sels[i];
                break;
            }
        }
    }
    if (!slot) {
        mew4g_mutex_unlock(&g_async_sel_lock);
        wsa_set_last_error(WSAENOBUFS);
        return SOCKET_ERROR;
    }
    slot->used = true;
    slot->socket = s;
    slot->hwnd = hwnd;
    slot->msg = msg;
    slot->mask = mask;
    slot->posted = 0;
    mew4g_mutex_unlock(&g_async_sel_lock);
    return 0;
}

struct ServEnt_ {
    char* s_name;
    char** s_aliases;
    i16 s_port;
    char* s_proto;
};

void* MEW4GAPI sock_getservbyname(const char* name, const char* proto) {
    if (!name)
        return nullptr;
    struct Entry {
        const char* name;
        u16 port;
        const char* proto;
    };
    static const Entry entries[] = {
        {"ftp", 21, "tcp"},   {"ssh", 22, "tcp"},    {"smtp", 25, "tcp"},
        {"domain", 53, "udp"}, {"http", 80, "tcp"},   {"pop3", 110, "tcp"},
        {"ntp", 123, "udp"},  {"imap", 143, "tcp"},  {"https", 443, "tcp"},
    };
    static __thread char name_buf[16];
    static __thread char proto_buf[8];
    static __thread char* aliases[1] = {nullptr};
    static __thread ServEnt_ out;
    for (u32 i = 0; i < ARRAY_SIZE(entries); i++) {
        if (!strcmp(name, entries[i].name) &&
            (!proto || !strcasecmp(proto, entries[i].proto))) {
            strncpy(name_buf, entries[i].name, sizeof(name_buf) - 1);
            name_buf[sizeof(name_buf) - 1] = 0;
            strncpy(proto_buf, entries[i].proto, sizeof(proto_buf) - 1);
            proto_buf[sizeof(proto_buf) - 1] = 0;
            out.s_name = name_buf;
            out.s_aliases = aliases;
            out.s_port = (i16)__builtin_bswap16(entries[i].port);
            out.s_proto = proto_buf;
            return &out;
        }
    }
    return nullptr;
}

struct ProtoEnt_ {
    char* p_name;
    char** p_aliases;
    i16 p_proto;
};

void* MEW4GAPI sock_getprotobyname(const char* name) {
    struct Entry {
        const char* name;
        i16 proto;
    };
    static const Entry entries[] = {{"ip", 0},    {"icmp", 1},  {"igmp", 2},
                                    {"ggp", 3},   {"tcp", 6},   {"egp", 8},
                                    {"pup", 12},  {"udp", 17},  {"hmp", 20},
                                    {"xns-idp", 22}, {"rdp", 27}, {"ipv6", 41},
                                    {"ipv6-route", 43}, {"ipv6-frag", 44},
                                    {"gre", 47},  {"esp", 50}, {"ah", 51},
                                    {"ipv6-icmp", 58}, {"ipv6-nonxt", 59},
                                    {"ipv6-opts", 60}, {"ospf", 89}};
    static __thread char name_buf[24];
    static __thread char* aliases[1] = {nullptr};
    static __thread ProtoEnt_ out;
    if (!name)
        return nullptr;
    for (u32 i = 0; i < ARRAY_SIZE(entries); i++) {
        if (!strcasecmp(name, entries[i].name)) {
            strncpy(name_buf, entries[i].name, sizeof(name_buf) - 1);
            name_buf[sizeof(name_buf) - 1] = 0;
            out.p_name = name_buf;
            out.p_aliases = aliases;
            out.p_proto = entries[i].proto;
            return &out;
        }
    }
    return nullptr;
}

void* MEW4GAPI sock_getprotobynumber(i32 proto) {
    static const char* names[] = {"ip",    "icmp",  "igmp", "ggp",  "tcp",
                                  "egp",   "pup",   "udp",  "hmp",  "xns-idp",
                                  "rdp",   "ipv6",  "gre",  "esp",  "ah",
                                  "ospf"};
    static const i16 numbers[] = {0, 1, 2, 3, 6, 8, 12, 17, 20, 22, 27, 41, 47, 50, 51, 89};
    for (u32 i = 0; i < ARRAY_SIZE(numbers); i++)
        if (numbers[i] == proto)
            return sock_getprotobyname(names[i]);
    return nullptr;
}

void* MEW4GAPI sock_getservbyport(i32 port, const char* proto) {
    struct Entry {
        u16 port;
        const char* name;
        const char* proto;
    };
    static const Entry entries[] = {{21, "ftp", "tcp"},   {22, "ssh", "tcp"},
                                    {25, "smtp", "tcp"},  {53, "domain", "udp"},
                                    {80, "http", "tcp"},  {110, "pop3", "tcp"},
                                    {123, "ntp", "udp"},  {143, "imap", "tcp"},
                                    {443, "https", "tcp"}};
    u16 host_port = __builtin_bswap16((u16)port);
    for (u32 i = 0; i < ARRAY_SIZE(entries); i++) {
        if (entries[i].port == host_port &&
            (!proto || !strcasecmp(proto, entries[i].proto)))
            return sock_getservbyname(entries[i].name, entries[i].proto);
    }
    return nullptr;
}

// Real ws2_32.dll export ordinals (Wine ws2_32.spec, which mirrors the
// Windows export table). ws2_32 numbers ioctlsocket/inet_addr/inet_ntoa at
// 10/11/12, unlike wsock32 which uses 12/10/11.
static const ModuleOrdinal g_ws2_ordinals[] = {
    {1, "accept"},
    {2, "bind"},
    {3, "closesocket"},
    {4, "connect"},
    {5, "getpeername"},
    {6, "getsockname"},
    {7, "getsockopt"},
    {8, "htonl"},
    {9, "htons"},
    {10, "ioctlsocket"},
    {11, "inet_addr"},
    {12, "inet_ntoa"},
    {13, "listen"},
    {14, "ntohl"},
    {15, "ntohs"},
    {16, "recv"},
    {17, "recvfrom"},
    {18, "select"},
    {19, "send"},
    {20, "sendto"},
    {21, "setsockopt"},
    {22, "shutdown"},
    {23, "socket"},
    {51, "gethostbyaddr"},
    {52, "gethostbyname"},
    {53, "getprotobyname"},
    {54, "getprotobynumber"},
    {55, "getservbyname"},
    {56, "getservbyport"},
    {57, "gethostname"},
    {101, "WSAAsyncSelect"},
    {102, "WSAAsyncGetHostByAddr"},
    {103, "WSAAsyncGetHostByName"},
    {104, "WSAAsyncGetProtoByNumber"},
    {105, "WSAAsyncGetProtoByName"},
    {106, "WSAAsyncGetServByPort"},
    {107, "WSAAsyncGetServByName"},
    {108, "WSACancelAsyncRequest"},
    {109, "WSASetBlockingHook"},
    {110, "WSAUnhookBlockingHook"},
    {111, "WSAGetLastError"},
    {112, "WSASetLastError"},
    {113, "WSACancelBlockingCall"},
    {114, "WSAIsBlocking"},
    {115, "WSAStartup"},
    {116, "WSACleanup"},
    {151, "__WSAFDIsSet"},
};

// Real wsock32.dll export ordinals (Wine wsock32.spec).
static const ModuleOrdinal g_wsock_ordinals[] = {
    {1, "accept"},
    {2, "bind"},
    {3, "closesocket"},
    {4, "connect"},
    {5, "getpeername"},
    {6, "getsockname"},
    {7, "getsockopt"},
    {8, "htonl"},
    {9, "htons"},
    {10, "inet_addr"},
    {11, "inet_ntoa"},
    {12, "ioctlsocket"},
    {13, "listen"},
    {14, "ntohl"},
    {15, "ntohs"},
    {16, "recv"},
    {17, "recvfrom"},
    {18, "select"},
    {19, "send"},
    {20, "sendto"},
    {21, "setsockopt"},
    {22, "shutdown"},
    {23, "socket"},
    {51, "gethostbyaddr"},
    {52, "gethostbyname"},
    {53, "getprotobyname"},
    {54, "getprotobynumber"},
    {55, "getservbyname"},
    {56, "getservbyport"},
    {57, "gethostname"},
    {101, "WSAAsyncSelect"},
    {102, "WSAAsyncGetHostByAddr"},
    {103, "WSAAsyncGetHostByName"},
    {104, "WSAAsyncGetProtoByNumber"},
    {105, "WSAAsyncGetProtoByName"},
    {106, "WSAAsyncGetServByPort"},
    {107, "WSAAsyncGetServByName"},
    {108, "WSACancelAsyncRequest"},
    {109, "WSASetBlockingHook"},
    {110, "WSAUnhookBlockingHook"},
    {111, "WSAGetLastError"},
    {112, "WSASetLastError"},
    {113, "WSACancelBlockingCall"},
    {114, "WSAIsBlocking"},
    {115, "WSAStartup"},
    {116, "WSACleanup"},
    {151, "__WSAFDIsSet"},
};

void sockets_init(void) {
    const char* modules[] = {"ws2_32.dll", "wsock32.dll"};
    for (u32 mi = 0; mi < ARRAY_SIZE(modules); mi++) {
        Module* m = module_find(modules[mi]);
        if (!m)
            continue;
        u32 installed = 0;
        for (u32 i = 0; i < ARRAY_SIZE(g_exports); i++) {
            if (module_set_export_fn(m, g_exports[i].name, g_exports[i].fn))
                installed++;
            else if (module_add_export(m, g_exports[i].name, g_exports[i].fn))
                installed++;
        }
        if (mi == 0)
            module_install_ordinals(m, g_ws2_ordinals, (u32)ARRAY_SIZE(g_ws2_ordinals));
        else
            module_install_ordinals(m, g_wsock_ordinals, (u32)ARRAY_SIZE(g_wsock_ordinals));
        LOG_DEBUG("%s: installed %u socket exports", modules[mi], installed);
    }
}
