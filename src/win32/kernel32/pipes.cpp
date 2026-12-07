#include "win32/kernel32/internal.h"

// ---------------------------------------------------------------------------
// Named pipes and mailslots
//
// A named-pipe instance is a socketpair: the server keeps one end and the first
// client to open the name takes the pending end, so both sides are plain host
// sockets from then on. Reconnecting a server after DisconnectNamedPipe swaps
// in a fresh socketpair. Mailslots use an abstract AF_UNIX datagram socket per
// name, which gives message boundaries and lets several clients write to one
// slot. Both live in this process only, matching the single-guest design.

extern "C" {

constexpr usize kPipePrefixLen = 9;     // "\\\\.\\pipe\\"
constexpr usize kMailslotPrefixLen = 13; // "\\\\.\\mailslot\\"
constexpr u32 kMaxPipeInstances = 64;
constexpr u32 kMaxMailslots = 32;
constexpr u32 kPipeFirstInstance = 0x00080000;
constexpr u32 kMailslotWaitForever = 0xffffffffu;

PipeInstance* g_pipes[kMaxPipeInstances];
MailslotObj* g_mailslots[kMaxMailslots];
static mew4g_mutex_t g_pipe_lock = MEW4G_MUTEX_INITIALIZER;

bool prefix_ci(const char* s, const char* prefix, usize len) {
    return s && strncasecmp(s, prefix, len) == 0;
}

bool is_pipe_path(const char* s) {
    return prefix_ci(s, "\\\\.\\pipe\\", kPipePrefixLen) && s[kPipePrefixLen];
}

bool is_mailslot_path(const char* s) {
    return prefix_ci(s, "\\\\.\\mailslot\\", kMailslotPrefixLen) && s[kMailslotPrefixLen];
}

bool fd_is_socket(int fd) {
    int type = 0;
    socklen_t len = sizeof(type);
    return getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &len) == 0;
}

// Names are case-insensitive on Windows; the hash keeps the abstract socket
// address short and free of separator characters.
u32 fnv1a_ci(const char* s) {
    u32 h = 2166136261u;
    for (; *s; s++) {
        h ^= (u32)tolower((unsigned char)*s);
        h *= 16777619u;
    }
    return h;
}

socklen_t mailslot_address(const char* name, sockaddr_un* addr) {
    memset(addr, 0, sizeof(*addr));
    addr->sun_family = AF_UNIX;
    addr->sun_path[0] = '\0';
    int n = snprintf(addr->sun_path + 1, sizeof(addr->sun_path) - 1,
                     "mew4g.%d.mailslot.%08x", (int)getpid(), fnv1a_ci(name));
    return (socklen_t)(sizeof(addr->sun_family) + 1 + (usize)n);
}

PipeInstance* pipe_find_locked(const char* name, bool* busy) {
    if (busy)
        *busy = false;
    for (u32 i = 0; i < kMaxPipeInstances; i++) {
        PipeInstance* p = g_pipes[i];
        if (!p || strcasecmp(p->name, name) != 0)
            continue;
        if (p->client_fd >= 0)
            return p;
        if (busy)
            *busy = true;
    }
    return nullptr;
}

void pipe_complete_connect(void* overlapped, u32 handle, u32 status) {
    if (!overlapped)
        return;
    Overlapped32* ov = (Overlapped32*)overlapped;
    ov->internal = status ? 0xC0000001u : 0;
    ov->internal_high = 0;
    if (u32 ev = ov->event & ~1u)
        SetEvent(ev);
    iocp_complete(handle, overlapped, 0, status);
}

void pipe_release_object(PipeInstance* p, bool server) {
    void* ov = nullptr;
    u32 ch = 0;
    mew4g_mutex_lock(&g_pipe_lock);
    if (server) {
        p->listening = false;
        p->connected = false;
        for (u32 i = 0; i < kMaxPipeInstances; i++) {
            if (g_pipes[i] == p)
                g_pipes[i] = nullptr;
        }
        if (p->client_fd >= 0) {
            close(p->client_fd);
            p->client_fd = -1;
        }
        ov = p->connect_ov;
        ch = p->connect_handle;
        p->connect_ov = nullptr;
    }
    if (p->refs)
        p->refs--;
    bool last = p->refs == 0 && p->waiters == 0;
    if (last)
        free(p);
    mew4g_mutex_unlock(&g_pipe_lock);
    if (ov)
        pipe_complete_connect(ov, ch, ERROR_OPERATION_ABORTED);
}

void mailslot_release_object(MailslotObj* m) {
    mew4g_mutex_lock(&g_pipe_lock);
    for (u32 i = 0; i < kMaxMailslots; i++) {
        if (g_mailslots[i] == m)
            g_mailslots[i] = nullptr;
    }
    mew4g_mutex_unlock(&g_pipe_lock);
    free(m);
}

u32 pipe_client_open(const char* name, bool overlapped) {
    PipeInstance* p = nullptr;
    int fd = -1;
    void* ov = nullptr;
    u32 connect_handle = 0;
    bool busy = false;
    mew4g_mutex_lock(&g_pipe_lock);
    p = pipe_find_locked(name, &busy);
    if (p) {
        fd = p->client_fd;
        p->client_fd = -1;
        p->connected = true;
        p->refs++;
        ov = p->connect_ov;
        connect_handle = p->connect_handle;
        p->connect_ov = nullptr;
    }
    mew4g_mutex_unlock(&g_pipe_lock);
    if (!p) {
        teb_set_last_error(busy ? ERROR_PIPE_BUSY : ERROR_FILE_NOT_FOUND);
        return kInvalidHandleValue;
    }
    FileObject* f = (FileObject*)calloc(1, sizeof(FileObject));
    if (!f) {
        close(fd);
        pipe_release_object(p, false);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    f->fd = fd;
    f->is_pipe = true;
    f->overlapped = overlapped;
    f->pipe = p;
    snprintf(f->path, sizeof(f->path), "%s", name);
    u32 h = handle_alloc(HANDLE_FILE, f);
    if (!h) {
        close(fd);
        free(f);
        pipe_release_object(p, false);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    pipe_complete_connect(ov, connect_handle, 0);
    teb_set_last_error(0);
    return h;
}

u32 mailslot_client_open(const char* name) {
    sockaddr_un addr;
    socklen_t addr_len = 0;
    mew4g_mutex_lock(&g_pipe_lock);
    MailslotObj* m = nullptr;
    for (u32 i = 0; i < kMaxMailslots; i++) {
        if (g_mailslots[i] && strcasecmp(g_mailslots[i]->name, name) == 0) {
            m = g_mailslots[i];
            break;
        }
    }
    if (m) {
        addr = m->addr;
        addr_len = m->addr_len;
    }
    mew4g_mutex_unlock(&g_pipe_lock);
    if (!m) {
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return kInvalidHandleValue;
    }
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    if (connect(fd, (const sockaddr*)&addr, addr_len) != 0) {
        close(fd);
        teb_set_last_error(ERROR_FILE_NOT_FOUND);
        return kInvalidHandleValue;
    }
    FileObject* f = (FileObject*)calloc(1, sizeof(FileObject));
    if (!f) {
        close(fd);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    f->fd = fd;
    f->is_mailslot = true;
    snprintf(f->path, sizeof(f->path), "%s", name);
    u32 h = handle_alloc(HANDLE_FILE, f);
    if (!h) {
        close(fd);
        free(f);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    teb_set_last_error(0);
    return h;
}


BOOL MEW4GAPI CreatePipe(u32* read_handle, u32* write_handle, const void* sa, u32 size) {
    (void)size;
    if (!read_handle || !write_handle) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return FALSE_;
    }
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    shutdown(fds[0], SHUT_WR);
    shutdown(fds[1], SHUT_RD);
    FileObject* r = (FileObject*)calloc(1, sizeof(FileObject));
    FileObject* w = (FileObject*)calloc(1, sizeof(FileObject));
    if (!r || !w) {
        free(r); free(w);
        close(fds[0]); close(fds[1]);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    r->fd = fds[0];
    w->fd = fds[1];
    r->is_pipe = true;
    w->is_pipe = true;
    strcpy(r->path, "\\\\.\\pipe\\read");
    strcpy(w->path, "\\\\.\\pipe\\write");
    u32 hflags = (sa && ((const u32*)sa)[2] != 0) ? 1u : 0u; // SECURITY_ATTRIBUTES.bInheritHandle
    u32 hr = handle_alloc(HANDLE_FILE, r, hflags);
    u32 hw = handle_alloc(HANDLE_FILE, w, hflags);
    if (!hr || !hw) {
        if (hr) handle_close(hr, nullptr, nullptr);
        if (hw) handle_close(hw, nullptr, nullptr);
        free(r); free(w);
        close(fds[0]); close(fds[1]);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    *read_handle = hr;
    *write_handle = hw;
    return TRUE_;
}

BOOL MEW4GAPI PeekNamedPipe(u32 h, void* buffer, u32 buf_size, u32* read,
                            u32* avail, u32* left) {
    FileObject* f = file_from_handle(h);
    if (!f) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    int bytes = 0;
    if (ioctl(f->fd, FIONREAD, &bytes) != 0 || bytes < 0)
        bytes = 0;
    if (avail)
        *avail = (u32)bytes;
    if (left)
        *left = 0;
    if (read)
        *read = 0;
    if (buffer && buf_size && bytes > 0 && fd_is_socket(f->fd)) {
        u32 want = (u32)bytes < buf_size ? (u32)bytes : buf_size;
        ssize_t n = recv(f->fd, buffer, want, MSG_PEEK | MSG_DONTWAIT);
        if (n > 0 && read)
            *read = (u32)n;
    }
    return TRUE_;
}

BOOL MEW4GAPI SetNamedPipeHandleState(u32 h, const u32* mode, const u32* max,
                                      const u32* collect) {
    (void)max; (void)collect;
    FileObject* f = file_from_handle(h);
    if (!f || !f->pipe) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    if (mode) {
        mew4g_mutex_lock(&g_pipe_lock);
        f->pipe->pipe_mode = (f->pipe->pipe_mode & ~3u) | (*mode & 3u);
        mew4g_mutex_unlock(&g_pipe_lock);
    }
    return TRUE_;
}

BOOL MEW4GAPI GetNamedPipeHandleStateA(u32 h, u32* state, u32* cur_instances,
                                       u32* max_collection, u32* collect_timeout,
                                       char* user_name, u32 user_name_size) {
    FileObject* f = file_from_handle(h);
    if (!f || !f->is_pipe || !f->pipe) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    mew4g_mutex_lock(&g_pipe_lock);
    u32 mode = f->pipe->pipe_mode;
    mew4g_mutex_unlock(&g_pipe_lock);
    if (state)
        *state = mode & 3u; // PIPE_READMODE_* and PIPE_NOWAIT
    if (cur_instances)
        *cur_instances = 1;
    if (max_collection)
        *max_collection = 0;
    if (collect_timeout)
        *collect_timeout = 0;
    if (user_name && user_name_size)
        user_name[0] = 0;
    return TRUE_;
}

BOOL MEW4GAPI GetNamedPipeHandleStateW(u32 h, u32* state, u32* cur_instances,
                                       u32* max_collection, u32* collect_timeout,
                                       u16* user_name, u32 user_name_size) {
    FileObject* f = file_from_handle(h);
    if (!f || !f->is_pipe || !f->pipe) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    mew4g_mutex_lock(&g_pipe_lock);
    u32 mode = f->pipe->pipe_mode;
    mew4g_mutex_unlock(&g_pipe_lock);
    if (state)
        *state = mode & 3u;
    if (cur_instances)
        *cur_instances = 1;
    if (max_collection)
        *max_collection = 0;
    if (collect_timeout)
        *collect_timeout = 0;
    if (user_name && user_name_size)
        user_name[0] = 0;
    return TRUE_;
}

u32 MEW4GAPI CreateNamedPipeA(const char* name, u32 open_mode, u32 pipe_mode,
                             u32 max_instances, u32 out_size, u32 in_size,
                             u32 default_timeout, void* sa) {
    (void)default_timeout;
    (void)sa;
    if (!is_pipe_path(name) || strlen(name) >= sizeof(((PipeInstance*)0)->name)) {
        teb_set_last_error(ERROR_INVALID_NAME);
        return kInvalidHandleValue;
    }
    if ((open_mode & 3u) == 0 || max_instances == 0 || max_instances > 255) {
        teb_set_last_error(ERROR_INVALID_PARAMETER);
        return kInvalidHandleValue;
    }
    if (open_mode & kPipeFirstInstance) {
        mew4g_mutex_lock(&g_pipe_lock);
        bool exists = false;
        for (u32 i = 0; i < kMaxPipeInstances; i++) {
            if (g_pipes[i] && strcasecmp(g_pipes[i]->name, name) == 0)
                exists = true;
        }
        mew4g_mutex_unlock(&g_pipe_lock);
        if (exists) {
            teb_set_last_error(ERROR_ACCESS_DENIED);
            return kInvalidHandleValue;
        }
    }
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    PipeInstance* p = (PipeInstance*)calloc(1, sizeof(PipeInstance));
    FileObject* f = (FileObject*)calloc(1, sizeof(FileObject));
    if (!p || !f) {
        free(p);
        free(f);
        close(sv[0]);
        close(sv[1]);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    snprintf(p->name, sizeof(p->name), "%s", name);
    p->server_fd = sv[0];
    p->client_fd = sv[1];
    p->listening = true;
    p->open_mode = open_mode;
    p->pipe_mode = pipe_mode;
    p->out_size = out_size;
    p->in_size = in_size;
    p->refs = 1;
    f->fd = sv[0];
    f->is_pipe = true;
    f->overlapped = (open_mode & 0x40000000u) != 0;
    f->is_server = true;
    f->pipe = p;
    snprintf(f->path, sizeof(f->path), "%s", name);
    u32 h = handle_alloc(HANDLE_FILE, f);
    if (!h) {
        close(sv[0]);
        close(sv[1]);
        free(f);
        free(p);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    mew4g_mutex_lock(&g_pipe_lock);
    u32 slot = kMaxPipeInstances;
    for (u32 i = 0; i < kMaxPipeInstances; i++) {
        if (!g_pipes[i]) {
            slot = i;
            break;
        }
    }
    if (slot < kMaxPipeInstances) {
        g_pipes[slot] = p;
        p->server_handle = h;
    }
    mew4g_mutex_unlock(&g_pipe_lock);
    if (slot == kMaxPipeInstances) {
        void* fp = nullptr;
        HandleType type = HANDLE_NONE;
        handle_close(h, &fp, &type);
        close(sv[0]);
        close(sv[1]);
        free(fp);
        free(p);
        teb_set_last_error(ERROR_TOO_MANY_OPEN_FILES);
        return kInvalidHandleValue;
    }
    teb_set_last_error(0);
    return h;
}

u32 MEW4GAPI CreateNamedPipeW(const u16* name, u32 open_mode, u32 pipe_mode,
                             u32 max_instances, u32 out_size, u32 in_size,
                             u32 default_timeout, void* sa) {
    char buf[1024];
    buf[0] = 0;
    utf16_to_utf8(name, -1, buf, sizeof(buf));
    return CreateNamedPipeA(buf, open_mode, pipe_mode, max_instances, out_size, in_size,
                            default_timeout, sa);
}

BOOL MEW4GAPI ConnectNamedPipe(u32 h, void* lpOverlapped) {
    FileObject* f = file_from_handle(h);
    if (!f || !f->is_pipe || !f->is_server || !f->pipe) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    PipeInstance* p = f->pipe;
    Overlapped32* ov = (Overlapped32*)lpOverlapped;
    mew4g_mutex_lock(&g_pipe_lock);
    if (p->connected) {
        mew4g_mutex_unlock(&g_pipe_lock);
        teb_set_last_error(ERROR_PIPE_CONNECTED);
        return FALSE_;
    }
    if (ov) {
        ov->internal = 0x00000103u; // STATUS_PENDING
        ov->internal_high = 0;
        if (ov->event)
            ResetEvent(ov->event & ~1u);
        p->connect_ov = ov;
        p->connect_handle = h;
        mew4g_mutex_unlock(&g_pipe_lock);
        teb_set_last_error(ERROR_IO_PENDING);
        return FALSE_;
    }
    p->waiters++;
    mew4g_mutex_unlock(&g_pipe_lock);
    for (;;) {
        mew4g_mutex_lock(&g_pipe_lock);
        bool connected = p->connected;
        bool alive = p->listening && p->server_handle == h;
        mew4g_mutex_unlock(&g_pipe_lock);
        if (connected) {
            mew4g_mutex_lock(&g_pipe_lock);
            p->waiters--;
            bool last = p->refs == 0 && p->waiters == 0;
            if (last)
                free(p);
            mew4g_mutex_unlock(&g_pipe_lock);
            return TRUE_;
        }
        if (!alive) {
            mew4g_mutex_lock(&g_pipe_lock);
            p->waiters--;
            bool last = p->refs == 0 && p->waiters == 0;
            if (last)
                free(p);
            mew4g_mutex_unlock(&g_pipe_lock);
            teb_set_last_error(ERROR_INVALID_HANDLE);
            return FALSE_;
        }
        time_sleep_ms(10);
        // Drop our waiter ref across thread_check_terminate() so a terminated
        // thread cannot leak PipeInstance.
        mew4g_mutex_lock(&g_pipe_lock);
        p->waiters--;
        bool gone = p->refs == 0 && p->waiters == 0;
        if (gone)
            free(p);
        mew4g_mutex_unlock(&g_pipe_lock);
        if (gone) {
            teb_set_last_error(ERROR_INVALID_HANDLE);
            return FALSE_;
        }
        thread_check_terminate();
        mew4g_mutex_lock(&g_pipe_lock);
        FileObject* cur = file_from_handle(h);
        if (!cur || cur->pipe != p) {
            mew4g_mutex_unlock(&g_pipe_lock);
            teb_set_last_error(ERROR_INVALID_HANDLE);
            return FALSE_;
        }
        p->waiters++;
        mew4g_mutex_unlock(&g_pipe_lock);
    }
}

BOOL MEW4GAPI DisconnectNamedPipe(u32 h) {
    FileObject* f = file_from_handle(h);
    if (!f || !f->is_pipe || !f->is_server || !f->pipe) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    PipeInstance* p = f->pipe;
    mew4g_mutex_lock(&g_pipe_lock);
    if (!p->connected) {
        mew4g_mutex_unlock(&g_pipe_lock);
        teb_set_last_error(ERROR_PIPE_NOT_CONNECTED);
        return FALSE_;
    }
    int old_server = p->server_fd;
    int pending = p->client_fd;
    p->connected = false;
    p->connect_ov = nullptr;
    p->client_fd = -1;
    int sv[2];
    bool ok = socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0;
    if (ok) {
        p->server_fd = sv[0];
        p->client_fd = sv[1];
        f->fd = sv[0];
    } else {
        p->server_fd = -1;
        f->fd = -1;
    }
    mew4g_mutex_unlock(&g_pipe_lock);
    close(old_server);
    if (pending >= 0)
        close(pending);
    if (!ok) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI WaitNamedPipeA(const char* name, u32 timeout) {
    if (!is_pipe_path(name)) {
        teb_set_last_error(ERROR_INVALID_NAME);
        return FALSE_;
    }
    u64 start = time_monotonic_ns() / 1000000u;
    for (;;) {
        bool ready = false;
        bool exists = false;
        mew4g_mutex_lock(&g_pipe_lock);
        for (u32 i = 0; i < kMaxPipeInstances; i++) {
            PipeInstance* p = g_pipes[i];
            if (!p || strcasecmp(p->name, name) != 0)
                continue;
            exists = true;
            if (p->client_fd >= 0)
                ready = true;
        }
        mew4g_mutex_unlock(&g_pipe_lock);
        if (ready)
            return TRUE_;
        if (!exists) {
            teb_set_last_error(ERROR_FILE_NOT_FOUND);
            return FALSE_;
        }
        if (timeout == 0) {
            teb_set_last_error(ERROR_SEM_TIMEOUT);
            return FALSE_;
        }
        if (timeout != 0xffffffffu) {
            u64 elapsed = time_monotonic_ns() / 1000000u - start;
            if (elapsed >= timeout) {
                teb_set_last_error(ERROR_SEM_TIMEOUT);
                return FALSE_;
            }
        }
        thread_check_terminate();
        time_sleep_ms(10);
    }
}

BOOL MEW4GAPI WaitNamedPipeW(const u16* name, u32 timeout) {
    char buf[1024];
    buf[0] = 0;
    utf16_to_utf8(name, -1, buf, sizeof(buf));
    return WaitNamedPipeA(buf, timeout);
}

BOOL MEW4GAPI TransactNamedPipe(u32 h, const void* in_buf, u32 in_size, void* out_buf,
                               u32 out_size, u32* bytes_read, void* lpOverlapped) {
    FileObject* f = file_from_handle(h);
    if (!f || !f->is_pipe || !f->pipe) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    mew4g_mutex_lock(&g_pipe_lock);
    bool connected = f->pipe->connected;
    mew4g_mutex_unlock(&g_pipe_lock);
    if (!connected) {
        teb_set_last_error(ERROR_PIPE_NOT_CONNECTED);
        return FALSE_;
    }
    usize wrote = 0;
    if (!write_socket_all(f->fd, in_buf, in_size, &wrote)) {
        teb_set_last_error(ERROR_NO_DATA);
        return FALSE_;
    }
    u32 got = 0;
    bool ok = true;
    if (out_buf && out_size) {
        ssize_t n;
        do {
            n = read(f->fd, out_buf, out_size);
        } while (n < 0 && errno == EINTR);
        if (n > 0) {
            got = (u32)n;
        } else {
            ok = false;
        }
    }
    if (bytes_read)
        *bytes_read = got;
    Overlapped32* ov = (Overlapped32*)lpOverlapped;
    if (ov) {
        ov->internal = ok ? 0 : 0xC0000001u;
        ov->internal_high = got;
        if (u32 ev = ov->event & ~1u)
            SetEvent(ev);
        iocp_complete(h, ov, got, ok ? 0 : ERROR_BROKEN_PIPE);
    }
    if (!ok) {
        teb_set_last_error(ERROR_BROKEN_PIPE);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI CallNamedPipeA(const char* name, const void* in_buf, u32 in_size,
                            void* out_buf, u32 out_size, u32* bytes_read, u32 timeout) {
    u32 h = pipe_client_open(name);
    if (h == kInvalidHandleValue && teb_get_last_error() == ERROR_PIPE_BUSY) {
        if (!WaitNamedPipeA(name, timeout))
            return FALSE_;
        h = pipe_client_open(name);
    }
    if (h == kInvalidHandleValue)
        return FALSE_;
    FileObject* f = file_from_handle(h);
    usize wrote = 0;
    u32 got = 0;
    bool ok = f && write_socket_all(f->fd, in_buf, in_size, &wrote);
    if (ok && out_buf && out_size) {
        ssize_t n;
        do {
            n = read(f->fd, out_buf, out_size);
        } while (n < 0 && errno == EINTR);
        if (n > 0)
            got = (u32)n;
        else
            ok = false;
    }
    CloseHandle(h);
    if (bytes_read)
        *bytes_read = got;
    if (!ok) {
        teb_set_last_error(ERROR_BROKEN_PIPE);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI CallNamedPipeW(const u16* name, const void* in_buf, u32 in_size,
                            void* out_buf, u32 out_size, u32* bytes_read, u32 timeout) {
    char buf[1024];
    buf[0] = 0;
    utf16_to_utf8(name, -1, buf, sizeof(buf));
    return CallNamedPipeA(buf, in_buf, in_size, out_buf, out_size, bytes_read, timeout);
}

u32 MEW4GAPI CreateMailslotA(const char* name, u32 max_size, u32 read_timeout, void* sa) {
    (void)sa;
    if (!is_mailslot_path(name) || strlen(name) >= sizeof(((MailslotObj*)0)->name)) {
        teb_set_last_error(ERROR_INVALID_NAME);
        return kInvalidHandleValue;
    }
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    MailslotObj* m = (MailslotObj*)calloc(1, sizeof(MailslotObj));
    if (!m) {
        close(fd);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    snprintf(m->name, sizeof(m->name), "%s", name);
    m->addr_len = mailslot_address(name, &m->addr);
    m->max_size = max_size;
    m->read_timeout = read_timeout;
    m->server_fd = fd;
    if (bind(fd, (const sockaddr*)&m->addr, m->addr_len) != 0) {
        close(fd);
        free(m);
        teb_set_last_error(ERROR_ACCESS_DENIED);
        return kInvalidHandleValue;
    }
    FileObject* f = (FileObject*)calloc(1, sizeof(FileObject));
    if (!f) {
        close(fd);
        free(m);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    f->fd = fd;
    f->is_mailslot = true;
    f->is_server = true;
    f->mailslot = m;
    snprintf(f->path, sizeof(f->path), "%s", name);
    u32 h = handle_alloc(HANDLE_FILE, f);
    if (!h) {
        close(fd);
        free(f);
        free(m);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY);
        return kInvalidHandleValue;
    }
    mew4g_mutex_lock(&g_pipe_lock);
    u32 slot = kMaxMailslots;
    for (u32 i = 0; i < kMaxMailslots; i++) {
        if (!g_mailslots[i]) {
            slot = i;
            break;
        }
    }
    if (slot < kMaxMailslots)
        g_mailslots[slot] = m;
    mew4g_mutex_unlock(&g_pipe_lock);
    if (slot == kMaxMailslots) {
        void* fp = nullptr;
        HandleType type = HANDLE_NONE;
        handle_close(h, &fp, &type);
        close(fd);
        free(fp);
        free(m);
        teb_set_last_error(ERROR_TOO_MANY_OPEN_FILES);
        return kInvalidHandleValue;
    }
    teb_set_last_error(0);
    return h;
}

u32 MEW4GAPI CreateMailslotW(const u16* name, u32 max_size, u32 read_timeout, void* sa) {
    char buf[1024];
    buf[0] = 0;
    utf16_to_utf8(name, -1, buf, sizeof(buf));
    return CreateMailslotA(buf, max_size, read_timeout, sa);
}

BOOL MEW4GAPI GetMailslotInfo(u32 h, u32* max_size, u32* next_size, u32* count,
                              u32* read_timeout) {
    FileObject* f = file_from_handle(h);
    if (!f || !f->is_mailslot || !f->is_server || !f->mailslot) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    int bytes = 0;
    if (ioctl(f->fd, FIONREAD, &bytes) != 0 || bytes < 0)
        bytes = 0;
    if (max_size)
        *max_size = f->mailslot->max_size;
    if (next_size)
        *next_size = bytes > 0 ? (u32)bytes : 0xffffffffu; // MAILSLOT_NO_MESSAGE
    if (count)
        *count = bytes > 0 ? 1 : 0;
    if (read_timeout)
        *read_timeout = f->mailslot->read_timeout;
    return TRUE_;
}

BOOL MEW4GAPI SetMailslotInfo(u32 h, u32 read_timeout) {
    FileObject* f = file_from_handle(h);
    if (!f || !f->is_mailslot || !f->is_server || !f->mailslot) {
        teb_set_last_error(ERROR_INVALID_HANDLE);
        return FALSE_;
    }
    f->mailslot->read_timeout = read_timeout;
    return TRUE_;
}

} // extern "C"
