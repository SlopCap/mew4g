// WinHTTP request API, backed by an optional host libcurl.
//
// The implementation is synchronous: WinHttpSendRequest/ReceiveResponse perform
// the whole HTTP exchange, WinHttpWriteData only accumulates a request body,
// and response headers/body are then served from memory. That covers the usual
// game-services usage (open, send, receive, read) without a completion worker.
// Async sessions report completion through WINHTTP_CALLBACK_STATUS_* status
// callbacks delivered by the API call that finishes each operation.
//
// Child handles copy the settings and strings they need (agent, proxy, host,
// timeouts), so closing a session or connect handle never invalidates an
// in-flight request.

#include "core/common.h"
#include "core/fp_state.h"
#include "core/handles.h"
#include "core/log.h"
#include "core/strings.h"
#include "core/sync.h"
#include "core/teb.h"
#include "win32/win32.h"
#include "module/module.h"
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef MEW4G_STATIC_MUSL
#include "loader/static_dlopen.h"
#include "bridge/sdl_dlopen.h"
#define WINHTTP_HOST_ENTER() sdl_host_enter()
#define WINHTTP_HOST_LEAVE() sdl_host_leave()
#else
#define WINHTTP_HOST_ENTER() ((void)0)
#define WINHTTP_HOST_LEAVE() ((void)0)
#endif

namespace {

// ── libcurl ──────────────────────────────────────────────────────────────

struct CurlApi {
    void* library;
    void* (*easy_init)();
    int (*easy_setopt)(void*, int, ...);
    int (*easy_perform)(void*);
    void (*easy_cleanup)(void*);
    int (*global_init)(long);
    int (*easy_getinfo)(void*, int, ...);
    void* (*slist_append)(void*, const char*);
    void (*slist_free_all)(void*);
};

static CurlApi g_curl;
static mew4g_once_t g_curl_once = MEW4G_ONCE_INIT;

static void curl_load() {
    HostCallFp fp;
#ifdef MEW4G_STATIC_MUSL
    const Mew4gDlopen* loader = mew4g_static_dlopen();
    if (!loader) return;
    WINHTTP_HOST_ENTER();
    auto open = loader->dlopen;
    auto sym = loader->dlsym;
    auto close = loader->dlclose;
#else
    auto open = dlopen;
    auto sym = dlsym;
    auto close = dlclose;
#endif
    void* lib = open("libcurl.so.4", RTLD_NOW | RTLD_LOCAL);
    if (!lib) lib = open("libcurl-gnutls.so.4", RTLD_NOW | RTLD_LOCAL);
    if (lib) {
        g_curl.easy_init = (decltype(g_curl.easy_init))sym(lib, "curl_easy_init");
        g_curl.easy_setopt = (decltype(g_curl.easy_setopt))sym(lib, "curl_easy_setopt");
        g_curl.easy_perform = (decltype(g_curl.easy_perform))sym(lib, "curl_easy_perform");
        g_curl.easy_cleanup = (decltype(g_curl.easy_cleanup))sym(lib, "curl_easy_cleanup");
        g_curl.global_init = (decltype(g_curl.global_init))sym(lib, "curl_global_init");
        g_curl.easy_getinfo = (decltype(g_curl.easy_getinfo))sym(lib, "curl_easy_getinfo");
        g_curl.slist_append = (decltype(g_curl.slist_append))sym(lib, "curl_slist_append");
        g_curl.slist_free_all = (decltype(g_curl.slist_free_all))sym(lib, "curl_slist_free_all");
        if (g_curl.easy_init && g_curl.easy_setopt && g_curl.easy_perform &&
            g_curl.easy_cleanup && g_curl.global_init && g_curl.easy_getinfo &&
            g_curl.slist_append && g_curl.slist_free_all && !g_curl.global_init(3L))
            g_curl.library = lib;
        else
            close(lib);
    }
    WINHTTP_HOST_LEAVE();
}

// ── Constants (winhttp.h) ────────────────────────────────────────────────

constexpr u32 WINHTTP_ACCESS_TYPE_DEFAULT_PROXY = 0;
constexpr u32 WINHTTP_ACCESS_TYPE_NO_PROXY = 1;
constexpr u32 WINHTTP_ACCESS_TYPE_NAMED_PROXY = 3;
constexpr u32 WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY = 4;

constexpr u32 WINHTTP_FLAG_SECURE = 0x00800000u;
constexpr u32 WINHTTP_FLAG_ASYNC = 0x10000000u;

// WINHTTP_CALLBACK_STATUS_* notifications that complete a request operation.
constexpr u32 WINHTTP_CALLBACK_STATUS_HANDLE_CREATED = 0x00000400u;
constexpr u32 WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING = 0x00000800u;
constexpr u32 WINHTTP_CALLBACK_STATUS_SECURE_FAILURE = 0x00010000u;
constexpr u32 WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE = 0x00020000u;
constexpr u32 WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE = 0x00040000u;
constexpr u32 WINHTTP_CALLBACK_STATUS_READ_COMPLETE = 0x00080000u;
constexpr u32 WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE = 0x00100000u;
constexpr u32 WINHTTP_CALLBACK_STATUS_REQUEST_ERROR = 0x00200000u;
constexpr u32 WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE = 0x00400000u;

// WINHTTP_ASYNC_RESULT.dwResult values (the API that failed).
constexpr u32 API_RECEIVE_RESPONSE_ = 1;
constexpr u32 API_QUERY_DATA_AVAILABLE_ = 2;
constexpr u32 API_READ_DATA_ = 3;

constexpr u32 ERROR_IO_PENDING_ = 997;

constexpr u32 WINHTTP_QUERY_STATUS_CODE = 19;
constexpr u32 WINHTTP_QUERY_STATUS_TEXT = 20;
constexpr u32 WINHTTP_QUERY_RAW_HEADERS = 21;
constexpr u32 WINHTTP_QUERY_RAW_HEADERS_CRLF = 22;
constexpr u32 WINHTTP_QUERY_CUSTOM = 65535;
constexpr u32 WINHTTP_QUERY_FLAG_NUMBER = 0x20000000u;

constexpr u32 ERROR_INSUFFICIENT_BUFFER_ = 122;
constexpr u32 ERROR_WINHTTP_TIMEOUT = 12002;
constexpr u32 ERROR_WINHTTP_INTERNAL_ERROR = 12004;
constexpr u32 ERROR_WINHTTP_INVALID_URL = 12005;
constexpr u32 ERROR_WINHTTP_INVALID_OPTION = 12009;
constexpr u32 ERROR_WINHTTP_NAME_NOT_RESOLVED = 12007;
constexpr u32 ERROR_WINHTTP_INCORRECT_HANDLE_TYPE = 12018;
constexpr u32 ERROR_WINHTTP_CANNOT_CONNECT = 12029;
constexpr u32 ERROR_WINHTTP_CONNECTION_ERROR = 12030;
constexpr u32 ERROR_WINHTTP_INVALID_SERVER_RESPONSE = 12032;
constexpr u32 ERROR_WINHTTP_HEADER_NOT_FOUND = 12150;
constexpr u32 ERROR_WINHTTP_SECURE_FAILURE = 12175;

constexpr int CURLOPT_PROTOCOLS_ = 181;
constexpr int CURLOPT_REDIR_PROTOCOLS_ = 182;

// ── Handles ──────────────────────────────────────────────────────────────

struct WinHttpObj {
    u32 kind; // 1 = session, 2 = connect, 3 = request
    u32 parent; // handle this object was opened from
    u32 access;
    u32 port;
    bool secure;
    bool async;
    bool performed;
    u32 status;
    u32 last_error;

    char* agent;
    char* proxy;
    char* bypass;
    char* host;
    char* verb;
    char* object;
    char* url_override;

    u32 resolve_timeout;
    u32 connect_timeout;
    u32 send_timeout;
    u32 receive_timeout;
    u32 redirect_policy;
    u32 context;
    bool context_set; // application set WINHTTP_OPTION_CONTEXT_VALUE
    u32 decompress; // WINHTTP_DECOMPRESSION_FLAG_*

    void* callback;
    u32 callback_flags;

    u8* extra_headers;
    usize extra_headers_len;
    usize extra_headers_cap;
    u8* body;
    usize body_size;
    usize body_cap;
    u8* data;
    usize data_size;
    usize data_cap;
    usize data_pos;
    u8* resp_headers;
    usize resp_headers_len;
    usize resp_headers_cap;
    char* status_text;
    void* active_easy; // valid only during synchronous curl_easy_perform
    bool blocked_downgrade;
    u32 refs; // protected by g_winhttp_lock; includes the open handle
    mew4g_mutex_t io_lock; // serializes per-handle state & curl_easy_perform
};

static mew4g_mutex_t g_winhttp_lock = MEW4G_MUTEX_INITIALIZER;

static char* dup_utf16(const u16* s) {
    if (!s)
        return nullptr;
    i32 n = utf16_to_utf8(s, -1, nullptr, 0);
    if (n < 0)
        return nullptr;
    char* out = (char*)malloc((usize)n + 1);
    if (!out)
        return nullptr;
    utf16_to_utf8(s, -1, out, n + 1);
    return out;
}

static bool buffer_append(u8** buf, usize* size, usize* cap, const void* data, usize n) {
    if (n > (usize)-1 - *size - 1)
        return false;
    usize need = *size + n + 1;
    if (need > *cap) {
        usize next = *cap ? *cap : 256;
        while (next < need) {
            if (next > (usize)-1 / 2) {
                next = need;
                break;
            }
            next *= 2;
        }
        u8* grown = (u8*)realloc(*buf, next);
        if (!grown)
            return false;
        *buf = grown;
        *cap = next;
    }
    if (n)
        memcpy(*buf + *size, data, n);
    *size += n;
    (*buf)[*size] = 0;
    return true;
}

static void winhttp_free(WinHttpObj* h) {
    if (!h)
        return;
    mew4g_mutex_destroy(&h->io_lock);
    free(h->agent);
    free(h->proxy);
    free(h->bypass);
    free(h->host);
    free(h->verb);
    free(h->object);
    free(h->url_override);
    free(h->extra_headers);
    free(h->body);
    free(h->data);
    free(h->resp_headers);
    free(h->status_text);
    free(h);
}

static WinHttpObj* winhttp_alloc(u32 kind) {
    WinHttpObj* h = (WinHttpObj*)calloc(1, sizeof(*h));
    if (!h)
        return nullptr;
    h->kind = kind;
    h->refs = 1;
    mew4g_mutex_init(&h->io_lock, 0);
    return h;
}

// Acquires a reference to a live WinHttpObj under g_winhttp_lock so callers
// can release g_winhttp_lock before blocking in curl_easy_perform().
struct WinHttpRef {
    WinHttpObj* h = nullptr;
    WinHttpRef(void* handle, u32 required_kind) {
        mew4g_mutex_lock(&g_winhttp_lock);
        WinHttpObj* obj = (WinHttpObj*)handle_get((u32)(uptr)handle, HANDLE_WINHTTP);
        if (obj && (required_kind == 0 || obj->kind == required_kind)) {
            ++obj->refs;
            h = obj;
        }
        mew4g_mutex_unlock(&g_winhttp_lock);
    }
    WinHttpRef(const WinHttpRef&) = delete;
    WinHttpRef& operator=(const WinHttpRef&) = delete;
    ~WinHttpRef() {
        if (!h)
            return;
        mew4g_mutex_lock(&g_winhttp_lock);
        bool last = --h->refs == 0;
        mew4g_mutex_unlock(&g_winhttp_lock);
        if (last)
            winhttp_free(h);
    }
};

// ── Status callbacks ─────────────────────────────────────────────────────
//
// Completion notifications are delivered synchronously by the API call that
// completes the operation. A guest callback normally starts the next
// operation from inside the notification (ReceiveResponse from
// SENDREQUEST_COMPLETE, ReadData from DATA_AVAILABLE, ...). Invoking those
// nested completions directly would recurse once per read and can exhaust a
// guest stack on a large response, so notifications raised while a callback is
// running are queued and dispatched iteratively by the outermost delivery
// loop. FIFO order is preserved.

typedef void (__attribute__((stdcall)) *WinHttpCallbackFn)(void*, u32, u32, void*,
                                                           u32);

struct WinHttpCallbackNotice {
    void* callback;
    u32 flags;
    u32 context;
};

static WinHttpCallbackNotice winhttp_capture_callback(WinHttpObj* h) {
    WinHttpCallbackNotice n;
    n.callback = h->callback;
    n.flags = h->callback_flags;
    n.context = h->context;
    return n;
}

struct PendingCallback {
    PendingCallback* next;
    void* handle;
    void* callback;
    u32 context;
    u32 status;
    const void* info;
    u32 info_len;
    u32 inline_info[2];
};

static __thread PendingCallback* g_pending_callbacks;
static __thread PendingCallback* g_pending_callbacks_tail;
static __thread bool g_delivering_callback;

static void invoke_status_callback(const PendingCallback* item) {
    WinHttpCallbackFn fn = (WinHttpCallbackFn)item->callback;
    GuestCallFp fp;
    fn(item->handle, item->context, item->status, (void*)item->info, item->info_len);
}

static void winhttp_deliver_status(const WinHttpCallbackNotice& notice, void* handle,
                                   u32 status, const void* info, u32 info_len,
                                   const void* inline_src, u32 inline_len) {
    if (!notice.callback || notice.callback == (void*)(uptr)-1 ||
        !(notice.flags & status))
        return;
    PendingCallback* item = (PendingCallback*)calloc(1, sizeof(*item));
    if (!item) {
        WinHttpCallbackFn fn = (WinHttpCallbackFn)notice.callback;
        GuestCallFp fp;
        fn(handle, notice.context, status, (void*)info, info_len);
        return;
    }
    item->handle = handle;
    item->callback = notice.callback;
    item->context = notice.context;
    item->status = status;
    item->info = info;
    item->info_len = info_len;
    if (inline_src && inline_len && inline_len <= sizeof(item->inline_info)) {
        memcpy(item->inline_info, inline_src, inline_len);
        item->info = item->inline_info;
    }
    if (g_delivering_callback) {
        if (g_pending_callbacks_tail)
            g_pending_callbacks_tail->next = item;
        else
            g_pending_callbacks = item;
        g_pending_callbacks_tail = item;
        return;
    }
    g_delivering_callback = true;
    invoke_status_callback(item);
    free(item);
    while (g_pending_callbacks) {
        item = g_pending_callbacks;
        g_pending_callbacks = item->next;
        if (!g_pending_callbacks)
            g_pending_callbacks_tail = nullptr;
        invoke_status_callback(item);
        free(item);
    }
    g_delivering_callback = false;
}

static void winhttp_deliver_request_error(const WinHttpCallbackNotice& notice,
                                          void* handle, u32 api, u32 error) {
    if (error == ERROR_WINHTTP_SECURE_FAILURE) {
        u32 flag = 0x80000000u; // WINHTTP_CALLBACK_STATUS_FLAG_SECURITY_CHANNEL_ERROR
        winhttp_deliver_status(notice, handle, WINHTTP_CALLBACK_STATUS_SECURE_FAILURE,
                               &flag, sizeof(flag), &flag, sizeof(flag));
    }
    u32 result[2] = {api, error};
    winhttp_deliver_status(notice, handle, WINHTTP_CALLBACK_STATUS_REQUEST_ERROR,
                           result, sizeof(result), result, sizeof(result));
}

// ── libcurl callbacks ────────────────────────────────────────────────────

static size_t curl_write(char* data, size_t size, size_t count, void* opaque) {
    WINHTTP_HOST_LEAVE();
    WinHttpObj* r = (WinHttpObj*)opaque;
    size_t n = size && count > (size_t)-1 / size ? 0 : size * count;
    bool ok = n == 0 || buffer_append(&r->data, &r->data_size, &r->data_cap, data, n);
    WINHTTP_HOST_ENTER();
    return ok ? n : 0;
}

static size_t curl_header(char* data, size_t size, size_t count, void* opaque) {
    WINHTTP_HOST_LEAVE();
    WinHttpObj* r = (WinHttpObj*)opaque;
    size_t n = size && count > (size_t)-1 / size ? 0 : size * count;
    // Each response in a redirect chain starts with a new status line; keep
    // only the final response's headers, like WinHTTP does.
    if (n >= 5 && strncmp(data, "HTTP/", 5) == 0) {
        r->resp_headers_len = 0;
        r->status = 0;
        free(r->status_text);
        r->status_text = nullptr;
    }
    // libcurl's redirect protocol mask cannot express "HTTP until the first
    // HTTPS hop, then never downgrade". Inspect each redirect against the
    // URL actually being fetched, including redirects in longer chains.
    bool downgrade = false;
    if (r->redirect_policy == 1 && r->status >= 300 && r->status < 400 &&
        n >= 9 && !strncasecmp(data, "Location:", 9)) {
        const char* p = data + 9;
        const char* end = data + n;
        while (p < end && (*p == ' ' || *p == '\t')) ++p;
        if ((usize)(end - p) >= 5 && !strncasecmp(p, "http:", 5)) {
            char* current = nullptr;
            WINHTTP_HOST_ENTER();
            int info = g_curl.easy_getinfo(r->active_easy, 0x100001, &current); // EFFECTIVE_URL
            WINHTTP_HOST_LEAVE();
            // If libcurl cannot provide the current URL, fail closed.
            downgrade = info != 0 || !current || strncasecmp(current, "http://", 7) != 0;
        }
    }
    if (downgrade) r->blocked_downgrade = true;
    bool ok = !downgrade && (n == 0 ||
              buffer_append(&r->resp_headers, &r->resp_headers_len,
                            &r->resp_headers_cap, data, n));
    if (ok && n >= 5 && strncmp(data, "HTTP/", 5) == 0) {
        const char* p = data + 5;
        const char* end = data + n;
        while (p < end && *p != ' ')
            p++;
        if (p < end && *p == ' ') {
            p++;
            u32 code = 0;
            const char* num = p;
            while (num < end && *num >= '0' && *num <= '9') {
                code = code * 10 + (u32)(*num - '0');
                num++;
            }
            r->status = code;
            const char* text = p;
            while (text < end && *text != ' ' && *text != '\r' && *text != '\n')
                text++;
            while (text < end && *text == ' ')
                text++;
            const char* text_end = text;
            while (text_end < end && *text_end != '\r' && *text_end != '\n')
                text_end++;
            size_t len = (size_t)(text_end - text);
            char* copy = (char*)malloc(len + 1);
            if (copy) {
                memcpy(copy, text, len);
                copy[len] = 0;
                free(r->status_text);
                r->status_text = copy;
            }
        }
    }
    WINHTTP_HOST_ENTER();
    return ok ? n : 0;
}

// ── Request execution ────────────────────────────────────────────────────

static u32 winhttp_error_from_curl(int rc) {
    switch (rc) {
    case 1: case 2: case 3: case 4: return ERROR_WINHTTP_INVALID_URL;
    case 6: return ERROR_WINHTTP_NAME_NOT_RESOLVED;
    case 7: return ERROR_WINHTTP_CANNOT_CONNECT;
    case 28: return ERROR_WINHTTP_TIMEOUT;
    case 35: case 51: case 53: case 54: case 58: case 59: case 60:
    case 64: case 66: case 77: case 80: case 83: case 90: case 91:
        return ERROR_WINHTTP_SECURE_FAILURE;
    case 18: case 55: case 56: case 92: return ERROR_WINHTTP_INVALID_SERVER_RESPONSE;
    case 5: case 9: case 10: case 16: case 26: case 27: case 47:
        return ERROR_WINHTTP_CONNECTION_ERROR;
    default: return ERROR_WINHTTP_CONNECTION_ERROR;
    }
}

static bool write_verb_has_body(const char* verb) {
    return !verb || !strcasecmp(verb, "POST") || !strcasecmp(verb, "PUT") ||
           !strcasecmp(verb, "PATCH");
}

// Builds the absolute URL for a request. Returns snprintf's result so callers
// can detect truncation.
static int build_request_url(const WinHttpObj* r, char* url, usize cap) {
    char path_buf[2048];
    const char* object = r->object && *r->object ? r->object : "/";
    // WinHttpOpenRequest normally receives a path, but callers that pass a
    // full URL verbatim keep working.
    bool absolute = !strncasecmp(object, "http://", 7) ||
                    !strncasecmp(object, "https://", 8);
    const char* path = object;
    if (!absolute && path[0] != '/') {
        snprintf(path_buf, sizeof(path_buf), "/%s", path);
        path = path_buf;
    }

    char host_buf[512];
    const char* host = r->host ? r->host : "";
    if (strchr(host, ':') && host[0] != '[') {
        snprintf(host_buf, sizeof(host_buf), "[%s]", host);
        host = host_buf;
    }

    if (r->url_override && *r->url_override)
        return snprintf(url, cap, "%s", r->url_override);
    if (absolute)
        return snprintf(url, cap, "%s", path);
    const char* scheme = r->secure ? "https" : "http";
    bool default_port = r->port == 0 ||
                        (r->secure ? r->port == 443 : r->port == 80);
    if (default_port)
        return snprintf(url, cap, "%s://%s%s", scheme, host, path);
    return snprintf(url, cap, "%s://%s:%u%s", scheme, host, r->port, path);
}

static bool winhttp_perform(WinHttpObj* r) {
    if (r->performed)
        return r->last_error == 0;
    r->performed = true;
    if (!g_curl.library) {
        r->last_error = ERROR_WINHTTP_INTERNAL_ERROR;
        teb_set_last_error(r->last_error);
        return false;
    }

    char url[4096];
    int n = build_request_url(r, url, sizeof(url));
    if (n < 0 || (usize)n >= sizeof(url)) {
        r->last_error = ERROR_WINHTTP_INVALID_URL;
        teb_set_last_error(r->last_error);
        return false;
    }

    r->data_size = 0;
    r->data_pos = 0;
    r->resp_headers_len = 0;
    r->status = 0;

    char* header_copy = r->extra_headers ? strdup((char*)r->extra_headers) : nullptr;
    int rc = 0;
    long code = 0;
    {
        HostCallFp fp;
        WINHTTP_HOST_ENTER();
        void* easy = g_curl.easy_init();
        void* list = nullptr;
        rc = easy ? 0 : 1;
        bool have_agent = false;
        for (char* line = header_copy; !rc && line && *line;) {
            char* end = line;
            while (*end && *end != '\r' && *end != '\n')
                ++end;
            char* next = end;
            if (*next) {
                while (*next == '\r' || *next == '\n')
                    ++next;
                *end = 0;
            }
            // libcurl derives both from the body it is given.
            bool skip = !strncasecmp(line, "Content-Length:", 15) ||
                        !strncasecmp(line, "Transfer-Encoding:", 18);
            if (*line && !skip) {
                if (!strncasecmp(line, "User-Agent:", 11))
                    have_agent = true;
                void* added = g_curl.slist_append(list, line);
                if (!added)
                    rc = 1;
                else
                    list = added;
            }
            line = next;
        }
        if (!rc) rc = g_curl.easy_setopt(easy, 10002, url);
        if (!rc && r->agent && !have_agent)
            rc = g_curl.easy_setopt(easy, 10018, r->agent);
        if (!rc && list)
            rc = g_curl.easy_setopt(easy, 10023, list);
        if (!rc && r->access == WINHTTP_ACCESS_TYPE_NO_PROXY)
            rc = g_curl.easy_setopt(easy, 10004, "");
        if (!rc && r->access == WINHTTP_ACCESS_TYPE_NAMED_PROXY && r->proxy && *r->proxy)
            rc = g_curl.easy_setopt(easy, 10004, r->proxy);
        if (!rc && r->bypass && *r->bypass)
            rc = g_curl.easy_setopt(easy, 10177, r->bypass);
        if (!rc) rc = g_curl.easy_setopt(easy, CURLOPT_PROTOCOLS_, 3L);
        // Both protocols are allowed here; curl_header rejects each insecure
        // downgrade when WinHTTP's default policy is selected.
        if (!rc) rc = g_curl.easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_, 3L);
        if (!rc) rc = g_curl.easy_setopt(easy, 52, r->redirect_policy ? 1L : 0L); // FOLLOWLOCATION
        if (!rc) rc = g_curl.easy_setopt(easy, 68, 10L); // MAXREDIRS
        if (!rc) rc = g_curl.easy_setopt(easy, 99, 1L); // NOSIGNAL
        if (!rc && r->decompress)
            rc = g_curl.easy_setopt(easy, 10102, ""); // ACCEPT_ENCODING
        if (!rc && r->connect_timeout)
            rc = g_curl.easy_setopt(easy, 156, (long)r->connect_timeout);
        if (!rc && r->receive_timeout) {
            rc = g_curl.easy_setopt(easy, 19, 1L); // LOW_SPEED_LIMIT
            if (!rc)
                rc = g_curl.easy_setopt(easy, 20,
                                        (long)((r->receive_timeout + 999) / 1000));
        }
        if (!rc) rc = g_curl.easy_setopt(easy, 10001, r); // WRITEDATA
        if (!rc) rc = g_curl.easy_setopt(easy, 20011, &curl_write);
        if (!rc) rc = g_curl.easy_setopt(easy, 10029, r); // HEADERDATA
        if (!rc) rc = g_curl.easy_setopt(easy, 20079, &curl_header);
        if (!rc && r->verb && !strcasecmp(r->verb, "HEAD"))
            rc = g_curl.easy_setopt(easy, 44, 1L); // NOBODY
        if (!rc && r->verb && strcasecmp(r->verb, "GET") != 0 &&
            strcasecmp(r->verb, "POST") != 0 && strcasecmp(r->verb, "HEAD") != 0)
            rc = g_curl.easy_setopt(easy, 10036, r->verb); // CUSTOMREQUEST
        bool body_method = write_verb_has_body(r->verb);
        if (!rc && r->body_size == 0 && body_method)
            rc = g_curl.easy_setopt(easy, 10015, ""); // POSTFIELDS
        if (!rc && r->body_size)
            rc = g_curl.easy_setopt(easy, 10015, (const char*)r->body);
        if (!rc && (r->body_size || body_method))
            rc = g_curl.easy_setopt(easy, 60, (long)r->body_size); // POSTFIELDSIZE
        r->active_easy = easy;
        r->blocked_downgrade = false;
        if (!rc) rc = g_curl.easy_perform(easy);
        r->active_easy = nullptr;
        if (!rc) g_curl.easy_getinfo(easy, 0x200002, &code); // RESPONSE_CODE
        if (easy) g_curl.easy_cleanup(easy);
        if (list) g_curl.slist_free_all(list);
        WINHTTP_HOST_LEAVE();
    }
    free(header_copy);
    if (rc) {
        r->last_error = r->blocked_downgrade ? ERROR_WINHTTP_SECURE_FAILURE
                                             : winhttp_error_from_curl(rc);
        teb_set_last_error(r->last_error);
        LOG_DEBUG("winhttp: %s failed (%d) -> error %u", url, rc, r->last_error);
        return false;
    }
    r->status = (u32)code;
    r->last_error = 0;
    LOG_DEBUG("winhttp: %s %s -> %u (%llu bytes)", r->verb ? r->verb : "GET", url,
              r->status, (unsigned long long)r->data_size);
    return true;
}

// ── Header queries ───────────────────────────────────────────────────────

static const char* header_name_for_level(u32 level) {
    switch (level) {
    case 0: return "MIME-Version";
    case 1: return "Content-Type";
    case 2: return "Content-Transfer-Encoding";
    case 3: return "Content-Id";
    case 4: return "Content-Description";
    case 5: return "Content-Length";
    case 6: return "Content-Language";
    case 7: return "Allow";
    case 8: return "Public";
    case 9: return "Date";
    case 10: return "Expires";
    case 11: return "Last-Modified";
    case 12: return "Message-Id";
    case 13: return "URI";
    case 14: return "Derived-From";
    case 15: return "Cost";
    case 16: return "Link";
    case 17: return "Pragma";
    case 23: return "Connection";
    case 24: return "Accept";
    case 25: return "Accept-Charset";
    case 26: return "Accept-Encoding";
    case 27: return "Accept-Language";
    case 28: return "Authorization";
    case 29: return "Content-Encoding";
    case 30: return "Forwarded";
    case 31: return "From";
    case 32: return "If-Modified-Since";
    case 33: return "Location";
    case 34: return "Orig-Uri";
    case 35: return "Referer";
    case 36: return "Retry-After";
    case 37: return "Server";
    case 38: return "Title";
    case 39: return "User-Agent";
    case 40: return "WWW-Authenticate";
    case 41: return "Proxy-Authenticate";
    case 42: return "Accept-Ranges";
    case 43: return "Set-Cookie";
    case 44: return "Cookie";
    case 46: return "Refresh";
    case 47: return "Content-Disposition";
    case 48: return "Age";
    case 49: return "Cache-Control";
    case 50: return "Content-Base";
    case 51: return "Content-Location";
    case 52: return "Content-MD5";
    case 53: return "Content-Range";
    case 54: return "ETag";
    case 55: return "Host";
    case 56: return "If-Match";
    default: return nullptr;
    }
}

static const char* find_header_value(const char* raw, const char* name, u32 index) {
    static __thread char value[2048];
    size_t name_len = strlen(name);
    u32 seen = 0;
    const char* p = raw;
    while (p && *p) {
        const char* end = strchr(p, '\n');
        size_t len = end ? (usize)(end - p) : strlen(p);
        if (len && p[len - 1] == '\r')
            --len;
        if (len >= 5 && !strncmp(p, "HTTP/", 5)) {
            p = end ? end + 1 : nullptr;
            continue;
        }
        const char* colon = (const char*)memchr(p, ':', len);
        if (colon && (usize)(colon - p) == name_len &&
            !strncasecmp(p, name, name_len)) {
            if (seen++ != index) {
                p = end ? end + 1 : nullptr;
                continue;
            }
            const char* v = colon + 1;
            while ((usize)(v - p) < len && (*v == ' ' || *v == '\t'))
                ++v;
            size_t vlen = len - (usize)(v - p);
            if (vlen >= sizeof(value))
                vlen = sizeof(value) - 1;
            memcpy(value, v, vlen);
            value[vlen] = 0;
            return value;
        }
        p = end ? end + 1 : nullptr;
    }
    return nullptr;
}

static bool query_headers_locked(WinHttpObj* r, u32 info_level, const u16* name,
                                 void* buffer, u32* buffer_len, u32* index) {
    if (!buffer_len) {
        teb_set_last_error(87);
        return false;
    }
    constexpr u32 kQueryRequestHeaders = 0x80000000u;
    u32 level = info_level & ~(WINHTTP_QUERY_FLAG_NUMBER | 0x01000000u | kQueryRequestHeaders);
    bool numeric = (info_level & WINHTTP_QUERY_FLAG_NUMBER) != 0;
    u32 which = index ? *index : 0;

    char name_buf[256];
    const char* header_name = nullptr;
    if (level == WINHTTP_QUERY_CUSTOM) {
        if (!name) {
            teb_set_last_error(87);
            return false;
        }
        utf16_to_utf8(name, -1, name_buf, sizeof(name_buf));
        header_name = name_buf;
    } else {
        header_name = header_name_for_level(level);
    }

    if (numeric) {
        u32 value = 0;
        if (level == WINHTTP_QUERY_STATUS_CODE) {
            value = r->status;
        } else if (!header_name) {
            teb_set_last_error(ERROR_WINHTTP_INVALID_OPTION);
            return false;
        } else {
            const char* found = r->resp_headers
                ? find_header_value((const char*)r->resp_headers, header_name, which)
                : nullptr;
            if (!found) {
                teb_set_last_error(ERROR_WINHTTP_HEADER_NOT_FOUND);
                return false;
            }
            value = (u32)strtoul(found, nullptr, 10);
        }
        if (!buffer || *buffer_len < 4) {
            *buffer_len = 4;
            teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_);
            return false;
        }
        memcpy(buffer, &value, 4);
        *buffer_len = 4;
        return true;
    }

    const char* text = nullptr;
    u8* owned = nullptr;
    usize text_len = 0;
    char number[16];
    switch (level) {
    case WINHTTP_QUERY_STATUS_CODE:
        snprintf(number, sizeof(number), "%u", r->status);
        text = number;
        break;
    case WINHTTP_QUERY_STATUS_TEXT:
        text = r->status_text ? r->status_text : "";
        break;
    case 18: { // WINHTTP_QUERY_VERSION: "HTTP/1.1" from the status line
        static __thread char version[16];
        version[0] = 0;
        const char* raw = r->resp_headers ? (const char*)r->resp_headers : "";
        if (!strncmp(raw, "HTTP/", 5)) {
            memcpy(version, "HTTP/", 5);
            usize n = 5;
            while (n < sizeof(version) - 1 && raw[n] && raw[n] != ' ' && raw[n] != '\r')
                version[n] = raw[n], ++n;
            version[n] = 0;
        }
        text = version;
        break;
    }
    case 45: // WINHTTP_QUERY_REQUEST_METHOD
        text = r->verb ? r->verb : "";
        break;
    case WINHTTP_QUERY_RAW_HEADERS_CRLF:
        text = r->resp_headers ? (const char*)r->resp_headers : "";
        text_len = r->resp_headers_len;
        break;
    case WINHTTP_QUERY_RAW_HEADERS: {
        // NUL-separated lines, ending with an empty entry.
        const char* p = r->resp_headers ? (const char*)r->resp_headers : "";
        usize cap = 0, len = 0;
        while (*p) {
            const char* end = strchr(p, '\n');
            usize n = end ? (usize)(end - p) : strlen(p);
            if (n && p[n - 1] == '\r')
                --n;
            if (n) {
                if (!buffer_append(&owned, &len, &cap, p, n) ||
                    !buffer_append(&owned, &len, &cap, "", 1)) {
                    free(owned);
                    teb_set_last_error(8);
                    return false;
                }
            }
            if (!end)
                break;
            p = end + 1;
        }
        if (!owned) {
            if (!buffer_append(&owned, &len, &cap, "", 1)) {
                teb_set_last_error(8);
                return false;
            }
        }
        owned[len] = 0;
        text = (const char*)owned;
        text_len = len;
        break;
    }
    default:
        if (!header_name) {
            teb_set_last_error(ERROR_WINHTTP_INVALID_OPTION);
            return false;
        }
        if (r->resp_headers)
            text = find_header_value((const char*)r->resp_headers, header_name, which);
        if (!text) {
            teb_set_last_error(ERROR_WINHTTP_HEADER_NOT_FOUND);
            return false;
        }
        break;
    }

    if (!text)
        text = "";
    if (text_len == 0)
        text_len = strlen(text);
    i32 units = utf8_to_utf16(text, (i32)text_len, nullptr, 0);
    if (units < 0)
        units = 0;
    u32 need_bytes = ((u32)units + 1) * 2;
    if (!buffer || *buffer_len < need_bytes) {
        *buffer_len = need_bytes;
        free(owned);
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_);
        return false;
    }
    utf8_to_utf16(text, (i32)text_len, (u16*)buffer, (i32)(*buffer_len / 2));
    *buffer_len = (u32)units * 2;
    free(owned);
    return true;
}

// ── Exported API ─────────────────────────────────────────────────────────

void* MEW4GAPI WinHttpOpen(const u16* agent, u32 access, const u16* proxy,
                           const u16* bypass, u32 flags) {
    if (access == WINHTTP_ACCESS_TYPE_NAMED_PROXY && !proxy) {
        teb_set_last_error(87);
        return nullptr;
    }
    if (access != WINHTTP_ACCESS_TYPE_DEFAULT_PROXY &&
        access != WINHTTP_ACCESS_TYPE_NO_PROXY &&
        access != WINHTTP_ACCESS_TYPE_NAMED_PROXY &&
        access != WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY) {
        teb_set_last_error(87);
        return nullptr;
    }
    mew4g_once(&g_curl_once, curl_load);
    if (!g_curl.library) {
        teb_set_last_error(ERROR_WINHTTP_INTERNAL_ERROR);
        return nullptr;
    }
    WinHttpObj* h = winhttp_alloc(1);
    if (!h) {
        teb_set_last_error(8);
        return nullptr;
    }
    h->access = access;
    h->async = (flags & WINHTTP_FLAG_ASYNC) != 0;
    h->redirect_policy = 1; // WINHTTP_OPTION_REDIRECT_POLICY_DEFAULT
    h->connect_timeout = 60000;
    h->send_timeout = 30000;
    h->receive_timeout = 30000;
    h->agent = dup_utf16(agent);
    h->proxy = dup_utf16(proxy);
    h->bypass = dup_utf16(bypass);
    if ((agent && !h->agent) || (proxy && !h->proxy) || (bypass && !h->bypass)) {
        winhttp_free(h);
        teb_set_last_error(8);
        return nullptr;
    }
    u32 id = handle_alloc(HANDLE_WINHTTP, h);
    if (!id) {
        winhttp_free(h);
        teb_set_last_error(8);
        return nullptr;
    }
    LOG_DEBUG("winhttp: session %08x access=%u async=%d", id, access, h->async);
    return (void*)(uptr)id;
}

void* MEW4GAPI WinHttpConnect(void* session, const u16* server, u16 port,
                              u32 reserved) {
    if (!server || reserved) {
        teb_set_last_error(87);
        return nullptr;
    }
    WinHttpRef sref(session, 1);
    WinHttpObj* s = sref.h;
    if (!s) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return nullptr;
    }
    WinHttpObj* h = winhttp_alloc(2);
    if (!h) {
        teb_set_last_error(8);
        return nullptr;
    }
    mew4g_mutex_lock(&s->io_lock);
    h->parent = (u32)(uptr)session;
    h->access = s->access;
    h->async = s->async;
    h->port = port;
    h->host = dup_utf16(server);
    h->agent = s->agent ? strdup(s->agent) : nullptr;
    h->proxy = s->proxy ? strdup(s->proxy) : nullptr;
    h->bypass = s->bypass ? strdup(s->bypass) : nullptr;
    h->resolve_timeout = s->resolve_timeout;
    h->connect_timeout = s->connect_timeout;
    h->send_timeout = s->send_timeout;
    h->receive_timeout = s->receive_timeout;
    h->redirect_policy = s->redirect_policy;
    h->decompress = s->decompress;
    h->callback = s->callback;
    h->callback_flags = s->callback_flags;
    h->context = s->context;
    h->context_set = s->context_set;
    bool oom = !h->host || (s->agent && !h->agent) || (s->proxy && !h->proxy) ||
               (s->bypass && !h->bypass);
    mew4g_mutex_unlock(&s->io_lock);
    if (oom) {
        winhttp_free(h);
        teb_set_last_error(8);
        return nullptr;
    }
    u32 id = handle_alloc(HANDLE_WINHTTP, h);
    if (!id) {
        winhttp_free(h);
        teb_set_last_error(8);
        return nullptr;
    }
    LOG_DEBUG("winhttp: connect %08x host=%s:%u", id, h->host, (u32)port);
    WinHttpCallbackNotice notice = winhttp_capture_callback(h);
    u32 created_handle = id;
    winhttp_deliver_status(notice, (void*)(uptr)id,
                           WINHTTP_CALLBACK_STATUS_HANDLE_CREATED, &created_handle,
                           sizeof(created_handle), &created_handle,
                           sizeof(created_handle));
    return (void*)(uptr)id;
}

void* MEW4GAPI WinHttpOpenRequest(void* connect, const u16* verb,
                                  const u16* object, const u16* version,
                                  const u16* referrer, const u16** accept_types,
                                  u32 flags) {
    (void)version;
    WinHttpRef cref(connect, 2);
    WinHttpObj* c = cref.h;
    if (!c) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return nullptr;
    }
    WinHttpObj* h = winhttp_alloc(3);
    if (!h) {
        teb_set_last_error(8);
        return nullptr;
    }
    mew4g_mutex_lock(&c->io_lock);
    h->parent = (u32)(uptr)connect;
    h->access = c->access;
    h->async = c->async;
    h->port = c->port;
    h->secure = (flags & WINHTTP_FLAG_SECURE) != 0;
    h->verb = verb ? dup_utf16(verb) : strdup("GET");
    h->object = object ? dup_utf16(object) : strdup("/");
    h->host = c->host ? strdup(c->host) : nullptr;
    h->agent = c->agent ? strdup(c->agent) : nullptr;
    h->proxy = c->proxy ? strdup(c->proxy) : nullptr;
    h->bypass = c->bypass ? strdup(c->bypass) : nullptr;
    h->resolve_timeout = c->resolve_timeout;
    h->connect_timeout = c->connect_timeout;
    h->send_timeout = c->send_timeout;
    h->receive_timeout = c->receive_timeout;
    h->redirect_policy = c->redirect_policy;
    h->decompress = c->decompress;
    h->callback = c->callback;
    h->callback_flags = c->callback_flags;
    h->context = c->context;
    h->context_set = c->context_set;
    bool oom = !h->verb || !h->object || (c->host && !h->host) ||
               (c->agent && !h->agent) || (c->proxy && !h->proxy) ||
               (c->bypass && !h->bypass);
    mew4g_mutex_unlock(&c->io_lock);
    if (referrer && referrer[0]) {
        char* ref = dup_utf16(referrer);
        if (ref) {
            buffer_append(&h->extra_headers, &h->extra_headers_len, &h->extra_headers_cap,
                          "\r\nReferer: ", 11);
            buffer_append(&h->extra_headers, &h->extra_headers_len, &h->extra_headers_cap,
                          ref, strlen(ref));
            free(ref);
        }
    }
    if (accept_types && accept_types[0]) {
        buffer_append(&h->extra_headers, &h->extra_headers_len, &h->extra_headers_cap,
                      "\r\nAccept: ", 10);
        for (u32 i = 0; accept_types[i]; i++) {
            char* item = dup_utf16(accept_types[i]);
            if (item) {
                if (i > 0)
                    buffer_append(&h->extra_headers, &h->extra_headers_len,
                                  &h->extra_headers_cap, ", ", 2);
                buffer_append(&h->extra_headers, &h->extra_headers_len,
                              &h->extra_headers_cap, item, strlen(item));
                free(item);
            }
        }
    }
    if (oom) {
        winhttp_free(h);
        teb_set_last_error(8);
        return nullptr;
    }
    u32 id = handle_alloc(HANDLE_WINHTTP, h);
    if (!id) {
        winhttp_free(h);
        teb_set_last_error(8);
        return nullptr;
    }
    LOG_DEBUG("winhttp: request %08x %s %s", id, h->verb, h->object);
    WinHttpCallbackNotice notice = winhttp_capture_callback(h);
    u32 created_handle = id;
    winhttp_deliver_status(notice, (void*)(uptr)id,
                           WINHTTP_CALLBACK_STATUS_HANDLE_CREATED, &created_handle,
                           sizeof(created_handle), &created_handle,
                           sizeof(created_handle));
    return (void*)(uptr)id;
}

static bool append_request_headers(WinHttpObj* r, const u16* headers, u32 length) {
    if (!headers)
        return true;
    i32 wide_len = length == 0xffffffffu ? -1 : (i32)length;
    i32 need = utf16_to_utf8(headers, wide_len, nullptr, 0);
    if (need < 0)
        return false;
    char* text = (char*)malloc((usize)need + 1);
    if (!text)
        return false;
    utf16_to_utf8(headers, wide_len, text, need + 1);
    bool ok = buffer_append(&r->extra_headers, &r->extra_headers_len,
                            &r->extra_headers_cap, "\r\n", 2) &&
              buffer_append(&r->extra_headers, &r->extra_headers_len,
                            &r->extra_headers_cap, text, (usize)need);
    free(text);
    return ok;
}

BOOL MEW4GAPI WinHttpAddRequestHeaders(void* request, const u16* headers,
                                       u32 length, u32 modifiers) {
    (void)modifiers; // headers are appended; duplicates are resolved by libcurl
    WinHttpRef ref(request, 3);
    WinHttpObj* r = ref.h;
    if (!r) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    mew4g_mutex_lock(&r->io_lock);
    bool ok = append_request_headers(r, headers, length);
    mew4g_mutex_unlock(&r->io_lock);
    if (!ok) {
        teb_set_last_error(8);
        return FALSE_;
    }
    return TRUE_;
}

BOOL MEW4GAPI WinHttpSendRequest(void* request, const u16* headers,
                                 u32 headers_length, void* optional,
                                 u32 optional_length, u32 total_length,
                                 u32 context) {
    (void)total_length;
    WinHttpRef ref(request, 3);
    WinHttpObj* r = ref.h;
    if (!r) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    mew4g_mutex_lock(&r->io_lock);
    // Support reusing a request handle for auth retries or manual redirects.
    if (r->performed) {
        r->performed = false;
        r->body_size = 0;
        r->data_size = 0;
        r->data_pos = 0;
        r->resp_headers_len = 0;
        r->status = 0;
        r->last_error = 0;
        free(r->status_text);
        r->status_text = nullptr;
    }
    // Send a context of zero means "keep the one assigned with
    // WINHTTP_OPTION_CONTEXT_VALUE", as in Microsoft's async sample.
    if (context != 0 || !r->context_set)
        r->context = context;
    bool async_mode = r->async;
    WinHttpCallbackNotice notice{};
    if (async_mode)
        notice = winhttp_capture_callback(r);
    bool ok = append_request_headers(r, headers, headers_length);
    if (ok && optional) {
        usize n = optional_length == 0xffffffffu ? strlen((const char*)optional)
                                                 : optional_length;
        ok = n == 0 || buffer_append(&r->body, &r->body_size, &r->body_cap, optional, n);
    }
    mew4g_mutex_unlock(&r->io_lock);
    if (!ok) {
        teb_set_last_error(8);
        return FALSE_;
    }
    if (async_mode) {
        winhttp_deliver_status(notice, request,
                               WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE, nullptr, 0,
                               nullptr, 0);
        teb_set_last_error(ERROR_IO_PENDING_);
    }
    return TRUE_;
}

BOOL MEW4GAPI WinHttpWriteData(void* request, const void* buffer, u32 to_write,
                               u32* written) {
    if (written)
        *written = 0;
    WinHttpRef ref(request, 3);
    WinHttpObj* r = ref.h;
    if (!r) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    mew4g_mutex_lock(&r->io_lock);
    bool async_mode = r->async;
    if ((!written && !async_mode) || (!buffer && to_write)) {
        mew4g_mutex_unlock(&r->io_lock);
        teb_set_last_error(87);
        return FALSE_;
    }
    if (r->performed) {
        mew4g_mutex_unlock(&r->io_lock);
        teb_set_last_error(87);
        return FALSE_;
    }
    WinHttpCallbackNotice notice{};
    if (async_mode)
        notice = winhttp_capture_callback(r);
    bool ok = to_write == 0 ||
              buffer_append(&r->body, &r->body_size, &r->body_cap, buffer, to_write);
    if (ok && written)
        *written = to_write;
    mew4g_mutex_unlock(&r->io_lock);
    if (!ok) {
        teb_set_last_error(8);
        return FALSE_;
    }
    if (async_mode) {
        u32 written_dw = to_write;
        winhttp_deliver_status(notice, request,
                               WINHTTP_CALLBACK_STATUS_WRITE_COMPLETE, &written_dw,
                               sizeof(written_dw), &written_dw, sizeof(written_dw));
        teb_set_last_error(ERROR_IO_PENDING_);
    }
    return TRUE_;
}

BOOL MEW4GAPI WinHttpReceiveResponse(void* request, void* reserved) {
    (void)reserved;
    WinHttpRef ref(request, 3);
    WinHttpObj* r = ref.h;
    if (!r) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    mew4g_mutex_lock(&r->io_lock);
    bool ok = winhttp_perform(r);
    bool async_mode = r->async;
    u32 error = r->last_error;
    WinHttpCallbackNotice notice{};
    if (async_mode)
        notice = winhttp_capture_callback(r);
    mew4g_mutex_unlock(&r->io_lock);
    if (ok) {
        if (async_mode) {
            winhttp_deliver_status(notice, request,
                                   WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE, nullptr, 0,
                                   nullptr, 0);
            teb_set_last_error(ERROR_IO_PENDING_);
        }
        return TRUE_;
    }
    if (async_mode) {
        winhttp_deliver_request_error(notice, request, API_RECEIVE_RESPONSE_, error);
        teb_set_last_error(ERROR_IO_PENDING_);
        return TRUE_;
    }
    return FALSE_;
}

BOOL MEW4GAPI WinHttpQueryHeaders(void* request, u32 info_level,
                                  const u16* name, void* buffer,
                                  u32* buffer_length, u32* index) {
    WinHttpRef ref(request, 3);
    WinHttpObj* r = ref.h;
    if (!r) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    mew4g_mutex_lock(&r->io_lock);
    bool ok = winhttp_perform(r) &&
              query_headers_locked(r, info_level, name, buffer, buffer_length, index);
    if (index) {
        if (ok)
            ++*index;
        else if (teb_get_last_error() == ERROR_WINHTTP_HEADER_NOT_FOUND)
            *index = 0;
    }
    mew4g_mutex_unlock(&r->io_lock);
    return ok ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI WinHttpQueryDataAvailable(void* request, u32* available) {
    WinHttpRef ref(request, 3);
    WinHttpObj* r = ref.h;
    if (!r) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    mew4g_mutex_lock(&r->io_lock);
    // Asynchronous callers pass NULL and take the count from the
    // DATA_AVAILABLE notification instead.
    bool async_mode = r->async;
    if (!available && !async_mode) {
        mew4g_mutex_unlock(&r->io_lock);
        teb_set_last_error(87);
        return FALSE_;
    }
    bool ok = winhttp_perform(r);
    u32 error = r->last_error;
    u32 avail = 0;
    if (ok) {
        avail = (u32)(r->data_size - r->data_pos);
        if (available)
            *available = avail;
    }
    WinHttpCallbackNotice notice{};
    if (async_mode)
        notice = winhttp_capture_callback(r);
    mew4g_mutex_unlock(&r->io_lock);
    if (ok) {
        if (async_mode) {
            winhttp_deliver_status(notice, request,
                                   WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE, &avail,
                                   sizeof(avail), &avail, sizeof(avail));
            teb_set_last_error(ERROR_IO_PENDING_);
        }
        return TRUE_;
    }
    if (async_mode) {
        winhttp_deliver_request_error(notice, request, API_QUERY_DATA_AVAILABLE_, error);
        teb_set_last_error(ERROR_IO_PENDING_);
        return TRUE_;
    }
    return FALSE_;
}

BOOL MEW4GAPI WinHttpReadData(void* request, void* buffer, u32 to_read,
                              u32* read) {
    if (read)
        *read = 0;
    WinHttpRef ref(request, 3);
    WinHttpObj* r = ref.h;
    if (!r) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    mew4g_mutex_lock(&r->io_lock);
    bool async_mode = r->async;
    if ((!read && !async_mode) || (!buffer && to_read)) {
        mew4g_mutex_unlock(&r->io_lock);
        teb_set_last_error(87);
        return FALSE_;
    }
    bool ok = winhttp_perform(r);
    u32 error = r->last_error;
    u32 n = 0;
    if (ok) {
        usize got = r->data_size - r->data_pos;
        if (got > to_read)
            got = to_read;
        if (got)
            memcpy(buffer, r->data + r->data_pos, got);
        r->data_pos += got;
        n = (u32)got;
        if (read)
            *read = n;
    }
    WinHttpCallbackNotice notice{};
    if (async_mode)
        notice = winhttp_capture_callback(r);
    mew4g_mutex_unlock(&r->io_lock);
    if (ok) {
        if (async_mode) {
            winhttp_deliver_status(notice, request,
                                   WINHTTP_CALLBACK_STATUS_READ_COMPLETE, buffer, n,
                                   nullptr, 0);
            teb_set_last_error(ERROR_IO_PENDING_);
        }
        return TRUE_;
    }
    if (async_mode) {
        winhttp_deliver_request_error(notice, request, API_READ_DATA_, error);
        teb_set_last_error(ERROR_IO_PENDING_);
        return TRUE_;
    }
    return FALSE_;
}

BOOL MEW4GAPI WinHttpSetTimeouts(void* handle, i32 resolve, i32 connect,
                                 i32 send, i32 receive) {
    WinHttpRef ref(handle, 0);
    WinHttpObj* h = ref.h;
    if (!h) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    mew4g_mutex_lock(&h->io_lock);
    if (resolve >= 0)
        h->resolve_timeout = (u32)resolve;
    if (connect >= 0)
        h->connect_timeout = (u32)connect;
    if (send >= 0)
        h->send_timeout = (u32)send;
    if (receive >= 0)
        h->receive_timeout = (u32)receive;
    mew4g_mutex_unlock(&h->io_lock);
    return TRUE_;
}

BOOL MEW4GAPI WinHttpSetOption(void* handle, u32 option, void* buffer,
                               u32 length) {
    WinHttpRef ref(handle, 0);
    WinHttpObj* h = ref.h;
    if (!h) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    mew4g_mutex_lock(&h->io_lock);
    bool ok = true;
    switch (option) {
    case 3: // WINHTTP_OPTION_CONNECT_TIMEOUT
        if (buffer && length >= 4)
            h->connect_timeout = *(u32*)buffer;
        else
            ok = false;
        break;
    case 5: // WINHTTP_OPTION_SEND_TIMEOUT
        if (buffer && length >= 4)
            h->send_timeout = *(u32*)buffer;
        else
            ok = false;
        break;
    case 6: // WINHTTP_OPTION_RECEIVE_TIMEOUT
    case 7: // WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT
        if (buffer && length >= 4)
            h->receive_timeout = *(u32*)buffer;
        else
            ok = false;
        break;
    case 38: { // WINHTTP_OPTION_PROXY (WINHTTP_PROXY_INFO)
        if (!buffer || length < 12) {
            ok = false;
            break;
        }
        u32 access = ((u32*)buffer)[0];
        const u16* proxy = (const u16*)(uptr)((u32*)buffer)[1];
        const u16* bypass = (const u16*)(uptr)((u32*)buffer)[2];
        char* new_proxy = dup_utf16(proxy);
        char* new_bypass = dup_utf16(bypass);
        if ((proxy && !new_proxy) || (bypass && !new_bypass)) {
            free(new_proxy);
            free(new_bypass);
            ok = false;
            break;
        }
        h->access = access;
        free(h->proxy);
        free(h->bypass);
        h->proxy = new_proxy;
        h->bypass = new_bypass;
        break;
    }
    case 41: { // WINHTTP_OPTION_USER_AGENT
        if (!buffer) {
            ok = false;
            break;
        }
        i32 wlen = length ? (i32)(length / sizeof(u16)) : -1;
        const u16* ws = (const u16*)buffer;
        if (wlen > 0 && ws[wlen - 1] == 0) wlen--;
        i32 need = utf16_to_utf8(ws, wlen, nullptr, 0);
        char* agent = need >= 0 ? (char*)malloc((usize)need + 1) : nullptr;
        if (!agent) {
            ok = false;
            break;
        }
        utf16_to_utf8(ws, wlen, agent, need + 1);
        agent[need] = 0;
        free(h->agent);
        h->agent = agent;
        break;
    }
    case 34: { // WINHTTP_OPTION_URL
        if (!buffer || h->kind != 3) {
            ok = false;
            break;
        }
        i32 wlen = length ? (i32)(length / sizeof(u16)) : -1;
        const u16* ws = (const u16*)buffer;
        if (wlen > 0 && ws[wlen - 1] == 0) wlen--;
        i32 need = utf16_to_utf8(ws, wlen, nullptr, 0);
        char* url = need >= 0 ? (char*)malloc((usize)need + 1) : nullptr;
        if (!url) {
            ok = false;
            break;
        }
        utf16_to_utf8(ws, wlen, url, need + 1);
        url[need] = 0;
        free(h->url_override);
        h->url_override = url;
        break;
    }
    case 45: // WINHTTP_OPTION_CONTEXT_VALUE
        if (buffer && length >= 4) {
            h->context = *(u32*)buffer;
            h->context_set = true;
        } else {
            ok = false;
        }
        break;
    case 2:  // WINHTTP_OPTION_RESOLVE_TIMEOUT
    case 4:  // WINHTTP_OPTION_CONNECT_RETRIES
    case 12: // WINHTTP_OPTION_READ_BUFFER_SIZE
    case 13: // WINHTTP_OPTION_WRITE_BUFFER_SIZE
    case 31: // WINHTTP_OPTION_SECURITY_FLAGS
    case 84: // WINHTTP_OPTION_SECURE_PROTOCOLS
    case 133: // WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL
        // Accepted and ignored: libcurl negotiates its own supported set.
        break;
    case 63: // WINHTTP_OPTION_DISABLE_FEATURE
        if (!buffer || length < 4 || (*(u32*)buffer & ~0xFu))
            ok = false;
        else if (*(u32*)buffer & 2u) // WINHTTP_DISABLE_REDIRECTS
            h->redirect_policy = 0;
        break;
    case 88: // WINHTTP_OPTION_REDIRECT_POLICY
        if (buffer && length >= 4 && *(u32*)buffer <= 2)
            h->redirect_policy = *(u32*)buffer;
        else
            ok = false;
        break;
    case 118: // WINHTTP_OPTION_DECOMPRESSION
        if (buffer && length >= 4)
            h->decompress = *(u32*)buffer;
        else
            ok = false;
        break;
    default:
        LOG_DEBUG("winhttp: ignoring option %u", option);
        break;
    }
    mew4g_mutex_unlock(&h->io_lock);
    if (!ok) {
        teb_set_last_error(87);
        return FALSE_;
    }
    return TRUE_;
}

void* MEW4GAPI WinHttpSetStatusCallback(void* handle, void* callback,
                                        u32 flags, u32 reserved) {
    (void)reserved;
    // The guest cannot validate code pointers; only reject WinHTTP's own
    // "invalid callback" sentinel.
    if (callback == (void*)(uptr)-1) {
        teb_set_last_error(87);
        return (void*)(uptr)-1;
    }
    WinHttpRef ref(handle, 0);
    WinHttpObj* h = ref.h;
    if (!h) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return (void*)(uptr)-1;
    }
    mew4g_mutex_lock(&h->io_lock);
    void* previous = h->callback;
    h->callback = callback;
    h->callback_flags = flags;
    mew4g_mutex_unlock(&h->io_lock);
    return previous;
}

BOOL MEW4GAPI WinHttpCloseHandle(void* handle) {
    mew4g_mutex_lock(&g_winhttp_lock);
    WinHttpObj* obj = (WinHttpObj*)handle_get((u32)(uptr)handle, HANDLE_WINHTTP);
    if (!obj || !handle_close((u32)(uptr)handle, nullptr, nullptr, HANDLE_NONE, true)) {
        mew4g_mutex_unlock(&g_winhttp_lock);
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    WinHttpCallbackNotice notice = winhttp_capture_callback(obj);
    bool last = --obj->refs == 0;
    mew4g_mutex_unlock(&g_winhttp_lock);
    if (last)
        winhttp_free(obj);
    u32 closing_handle = (u32)(uptr)handle;
    winhttp_deliver_status(notice, handle, WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING,
                           &closing_handle, sizeof(closing_handle), &closing_handle,
                           sizeof(closing_handle));
    return TRUE_;
}

// ── URL and proxy helpers ────────────────────────────────────────────────

struct UrlComponents {
    u32 dwStructSize;
    u16* lpszScheme;
    u32 dwSchemeLength;
    u32 nScheme;
    u16* lpszHostName;
    u32 dwHostNameLength;
    u16 nPort;
    u16 _pad;
    u16* lpszUserName;
    u32 dwUserNameLength;
    u16* lpszPassword;
    u32 dwPasswordLength;
    u16* lpszUrlPath;
    u32 dwUrlPathLength;
    u16* lpszExtraInfo;
    u32 dwExtraInfoLength;
};
static_assert(sizeof(UrlComponents) == 60, "URL_COMPONENTS guest layout");

static bool copy_url_component(const u16* url_base, const char* text_base,
                               u16** dst_ptr, u32* length, const char* src,
                               usize chars, bool* ok) {
    if (!*dst_ptr && *length == 0)
        return true;
    if (!src || chars == 0) {
        if (*dst_ptr && *length > 0)
            (*dst_ptr)[0] = 0;
        *length = 0;
        return true;
    }
    i32 units = utf8_to_utf16(src, (i32)chars, nullptr, 0);
    if (units < 0)
        units = 0;
    if (*dst_ptr) {
        u32 cap = *length;
        if (cap < (u32)units + 1) {
            *length = (u32)units + 1;
            *ok = false;
            return true;
        }
        utf8_to_utf16(src, (i32)chars, *dst_ptr, (i32)cap);
    } else {
        // In-place pointer mode: lpsz* == NULL && dw*Length != 0.
        i32 off = utf8_to_utf16(text_base, (i32)(src - text_base), nullptr, 0);
        if (off < 0)
            off = 0;
        *dst_ptr = (u16*)(url_base + off);
    }
    *length = (u32)units;
    return true;
}

BOOL MEW4GAPI WinHttpCrackUrl(const u16* url, u32 url_length, u32 flags,
                              UrlComponents* components) {
    (void)flags;
    if (!url || !components || components->dwStructSize < 28) {
        teb_set_last_error(87);
        return FALSE_;
    }
    i32 wide_len = url_length ? (i32)url_length : -1;
    i32 need = utf16_to_utf8(url, wide_len, nullptr, 0);
    if (need <= 0) {
        teb_set_last_error(ERROR_WINHTTP_INVALID_URL);
        return FALSE_;
    }
    char* text = (char*)malloc((usize)need + 1);
    if (!text) {
        teb_set_last_error(8);
        return FALSE_;
    }
    utf16_to_utf8(url, wide_len, text, need + 1);

    const char* scheme = nullptr;
    usize scheme_len = 0;
    const char* auth = text;
    const char* sep = strstr(text, "://");
    u32 scheme_id = 0;
    if (sep) {
        scheme = text;
        scheme_len = (usize)(sep - text);
        auth = sep + 3;
        if (scheme_len == 4 && !strncasecmp(scheme, "http", 4))
            scheme_id = 1;
        else if (scheme_len == 5 && !strncasecmp(scheme, "https", 5))
            scheme_id = 2;
        else if (scheme_len == 3 && !strncasecmp(scheme, "ftp", 3))
            scheme_id = 3;
        else if (scheme_len == 6 && !strncasecmp(scheme, "gopher", 6))
            scheme_id = 4;
        else if (scheme_len == 4 && !strncasecmp(scheme, "file", 4))
            scheme_id = 5;
    }
    if (!sep || scheme_id == 0) {
        // WinHttpCrackUrl requires an absolute URL with a recognised scheme.
        free(text);
        teb_set_last_error(ERROR_WINHTTP_INVALID_URL);
        return FALSE_;
    }
    const char* auth_end = auth + strcspn(auth, "/?#");
    const char* at = (const char*)memchr(auth, '@', (usize)(auth_end - auth));
    const char* user = nullptr;
    usize user_len = 0;
    const char* password = nullptr;
    usize password_len = 0;
    const char* host = auth;
    if (at) {
        user = auth;
        const char* colon = (const char*)memchr(user, ':', (usize)(at - user));
        if (colon) {
            user_len = (usize)(colon - user);
            password = colon + 1;
            password_len = (usize)(at - password);
        } else {
            user_len = (usize)(at - user);
        }
        host = at + 1;
    }
    const char* host_end = auth_end;
    const char* port_colon = nullptr;
    if (host < auth_end && *host == '[') {
        const char* close = (const char*)memchr(host, ']', (usize)(auth_end - host));
        if (close) {
            host_end = close + 1;
            if (host_end < auth_end && *host_end == ':') {
                bool digits = host_end + 1 < auth_end;
                for (const char* q = host_end + 1; q < auth_end; ++q)
                    if (*q < '0' || *q > '9')
                        digits = false;
                if (digits)
                    port_colon = host_end;
            }
        }
    } else {
        for (const char* p = host; p < auth_end; ++p) {
            if (*p == ':') {
                bool digits = p + 1 < auth_end;
                for (const char* q = p + 1; q < auth_end; ++q)
                    if (*q < '0' || *q > '9')
                        digits = false;
                if (digits)
                    port_colon = p;
                break;
            }
        }
    }
    if (port_colon)
        host_end = port_colon;
    usize host_len = (usize)(host_end - host);

    u32 port = 0;
    if (port_colon) {
        for (const char* p = port_colon + 1; p < auth_end; ++p) {
            port = port * 10 + (u32)(*p - '0');
            if (port > 65535) {
                free(text);
                teb_set_last_error(ERROR_WINHTTP_INVALID_URL);
                return FALSE_;
            }
        }
    } else if (scheme_id == 1) {
        port = 80;
    } else if (scheme_id == 2) {
        port = 443;
    } else if (scheme_id == 3) {
        port = 21;
    } else if (scheme_id == 4) {
        port = 70;
    }

    const char* path = nullptr;
    usize path_len = 0;
    if (*auth_end == '/') {
        const char* path_end = auth_end + strcspn(auth_end, "?#");
        path = auth_end;
        path_len = (usize)(path_end - auth_end);
        auth_end = path_end;
    }
    const char* extra = nullptr;
    usize extra_len = 0;
    if (*auth_end == '?' || *auth_end == '#') {
        extra = auth_end;
        extra_len = strlen(extra);
    }

    bool ok = true;
    usize size = components->dwStructSize;
    if (size >= 16) {
        components->nScheme = scheme_id;
        copy_url_component(url, text, &components->lpszScheme, &components->dwSchemeLength,
                           scheme, scheme_len, &ok);
    }
    if (size >= 24)
        copy_url_component(url, text, &components->lpszHostName, &components->dwHostNameLength,
                           host, host_len, &ok);
    if (size >= 28)
        components->nPort = (u16)port;
    if (size >= 36)
        copy_url_component(url, text, &components->lpszUserName, &components->dwUserNameLength,
                           user, user_len, &ok);
    if (size >= 44)
        copy_url_component(url, text, &components->lpszPassword, &components->dwPasswordLength,
                           password, password_len, &ok);
    if (size >= 52)
        copy_url_component(url, text, &components->lpszUrlPath, &components->dwUrlPathLength,
                           path, path_len, &ok);
    if (size >= 60)
        copy_url_component(url, text, &components->lpszExtraInfo, &components->dwExtraInfoLength,
                           extra, extra_len, &ok);
    free(text);
    if (!ok) {
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_);
        return FALSE_;
    }
    return TRUE_;
}

struct IeProxyConfig {
    u32 auto_detect;
    u16* auto_config_url;
    u16* proxy;
    u16* proxy_bypass;
};

BOOL MEW4GAPI WinHttpGetIEProxyConfigForCurrentUser(IeProxyConfig* config) {
    if (!config) {
        teb_set_last_error(87);
        return FALSE_;
    }
    // No Internet Explorer settings exist in the prefix; report "no proxy"
    // rather than failing, so services fall back to a direct connection.
    memset(config, 0, sizeof(*config));
    return TRUE_;
}

struct WinHttpProxyInfo {
    u32 access;
    u16* proxy;
    u16* bypass;
};
static_assert(sizeof(WinHttpProxyInfo) == 12, "WINHTTP_PROXY_INFO guest layout");

// Strings handed back through WINHTTP_PROXY_INFO are released by the guest
// with GlobalFree, which is free() in this runtime.
static u16* dup_utf8_utf16(const char* s) {
    if (!s)
        return nullptr;
    i32 units = utf8_to_utf16(s, -1, nullptr, 0);
    if (units < 0)
        return nullptr;
    u16* out = (u16*)malloc(((usize)units + 1) * sizeof(u16));
    if (!out)
        return nullptr;
    utf8_to_utf16(s, -1, out, units + 1);
    return out;
}

static bool query_option_dword(u32 value, void* buffer, u32* length) {
    if (!buffer || *length < 4) {
        *length = 4;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_);
        return false;
    }
    memcpy(buffer, &value, 4);
    *length = 4;
    return true;
}

static bool query_option_string(const char* value, void* buffer, u32* length) {
    if (!value)
        value = "";
    i32 units = utf8_to_utf16(value, -1, nullptr, 0);
    if (units < 0)
        units = 0;
    u32 need = (u32)units * 2 + 2;
    if (!buffer || *length < need) {
        *length = need;
        teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_);
        return false;
    }
    utf8_to_utf16(value, -1, (u16*)buffer, units + 1);
    *length = need;
    return true;
}

BOOL MEW4GAPI WinHttpQueryOption(void* handle, u32 option, void* buffer,
                                 u32* length) {
    WinHttpRef ref(handle, 0);
    WinHttpObj* h = ref.h;
    if (!h) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    if (!length) {
        teb_set_last_error(87);
        return FALSE_;
    }
    mew4g_mutex_lock(&h->io_lock);

    u32 value = 0;
    char url[4096];
    const char* string = nullptr;
    bool ok = true;
    switch (option) {
    case 1: value = (u32)(uptr)h->callback; break; // WINHTTP_OPTION_CALLBACK
    case 2: value = h->resolve_timeout; break;
    case 3: value = h->connect_timeout; break;
    case 5: value = h->send_timeout; break;
    case 6: // WINHTTP_OPTION_RECEIVE_TIMEOUT
    case 7: // WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT
        value = h->receive_timeout;
        break;
    case 9: value = h->kind; break; // WINHTTP_OPTION_HANDLE_TYPE
    case 21: // WINHTTP_OPTION_PARENT_HANDLE
        if (!h->parent) {
            mew4g_mutex_unlock(&h->io_lock);
            teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
            return FALSE_;
        }
        value = h->parent;
        break;
    case 24: // WINHTTP_OPTION_EXTENDED_ERROR
        value = 0;
        break;
    case 31: // WINHTTP_OPTION_SECURITY_FLAGS (no TLS details to report)
        value = 0;
        break;
    case 34: { // WINHTTP_OPTION_URL
        if (h->kind != 3) {
            mew4g_mutex_unlock(&h->io_lock);
            teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
            return FALSE_;
        }
        int n = build_request_url(h, url, sizeof(url));
        if (n < 0 || (usize)n >= sizeof(url)) {
            mew4g_mutex_unlock(&h->io_lock);
            teb_set_last_error(ERROR_WINHTTP_INVALID_URL);
            return FALSE_;
        }
        string = url;
        break;
    }
    case 38: { // WINHTTP_OPTION_PROXY
        if (!buffer || *length < sizeof(WinHttpProxyInfo)) {
            *length = sizeof(WinHttpProxyInfo);
            mew4g_mutex_unlock(&h->io_lock);
            teb_set_last_error(ERROR_INSUFFICIENT_BUFFER_);
            return FALSE_;
        }
        u16* proxy = dup_utf8_utf16(h->proxy);
        u16* bypass = dup_utf8_utf16(h->bypass);
        if ((h->proxy && !proxy) || (h->bypass && !bypass)) {
            free(proxy);
            free(bypass);
            mew4g_mutex_unlock(&h->io_lock);
            teb_set_last_error(8);
            return FALSE_;
        }
        WinHttpProxyInfo* info = (WinHttpProxyInfo*)buffer;
        info->access = h->access;
        info->proxy = proxy;
        info->bypass = bypass;
        *length = sizeof(WinHttpProxyInfo);
        mew4g_mutex_unlock(&h->io_lock);
        return TRUE_;
    }
    case 41: // WINHTTP_OPTION_USER_AGENT
        string = h->agent ? h->agent : "";
        break;
    case 45: value = h->context; break; // WINHTTP_OPTION_CONTEXT_VALUE
    case 84: // WINHTTP_OPTION_SECURE_PROTOCOLS (TLS 1.0/1.1/1.2)
        value = 0x00000A80u;
        break;
    case 88: value = h->redirect_policy; break;
    case 118: value = h->decompress; break;
    case 133: // WINHTTP_OPTION_ENABLE_HTTP_PROTOCOL (HTTP/1.1 only)
    case 134: // WINHTTP_OPTION_HTTP_PROTOCOL_USED
        value = 0;
        break;
    default:
        ok = false;
        break;
    }

    bool result;
    if (!ok) {
        teb_set_last_error(ERROR_WINHTTP_INVALID_OPTION);
        result = false;
    } else if (string) {
        result = query_option_string(string, buffer, length);
    } else {
        result = query_option_dword(value, buffer, length);
    }
    mew4g_mutex_unlock(&h->io_lock);
    return result ? TRUE_ : FALSE_;
}

BOOL MEW4GAPI WinHttpGetProxyForUrl(void* session, const u16* url,
                                    void* auto_proxy_options,
                                    WinHttpProxyInfo* info) {
    (void)auto_proxy_options;
    if (!url || !info) {
        teb_set_last_error(87);
        return FALSE_;
    }
    WinHttpRef sref(session, 1);
    WinHttpObj* s = sref.h;
    if (!s) {
        teb_set_last_error(ERROR_WINHTTP_INCORRECT_HANDLE_TYPE);
        return FALSE_;
    }
    mew4g_mutex_lock(&s->io_lock);
    // There is no PAC/WPAD resolver in the prefix. A named session proxy is
    // still returned so callers that configure it keep using it; everything
    // else resolves to a direct connection.
    u32 access = WINHTTP_ACCESS_TYPE_NO_PROXY;
    u16* proxy = nullptr;
    u16* bypass = nullptr;
    if (s->access == WINHTTP_ACCESS_TYPE_NAMED_PROXY) {
        access = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
        proxy = dup_utf8_utf16(s->proxy);
        bypass = dup_utf8_utf16(s->bypass);
        if ((s->proxy && !proxy) || (s->bypass && !bypass)) {
            free(proxy);
            free(bypass);
            mew4g_mutex_unlock(&s->io_lock);
            teb_set_last_error(8);
            return FALSE_;
        }
    }
    memset(info, 0, sizeof(*info));
    info->access = access;
    info->proxy = proxy;
    info->bypass = bypass;
    mew4g_mutex_unlock(&s->io_lock);
    return TRUE_;
}

BOOL MEW4GAPI WinHttpGetDefaultProxyConfiguration(WinHttpProxyInfo* info) {
    if (!info) {
        teb_set_last_error(87);
        return FALSE_;
    }
    // The prefix has no WinINet proxy settings; report a direct connection.
    memset(info, 0, sizeof(*info));
    info->access = WINHTTP_ACCESS_TYPE_NO_PROXY;
    return TRUE_;
}

BOOL MEW4GAPI WinHttpCheckPlatform(void) {
    return TRUE_;
}

} // namespace

static const ModuleExport g_winhttp_exports[] = {
    {"WinHttpOpen", 0, (void*)(uptr)&WinHttpOpen, nullptr},
    {"WinHttpConnect", 0, (void*)(uptr)&WinHttpConnect, nullptr},
    {"WinHttpOpenRequest", 0, (void*)(uptr)&WinHttpOpenRequest, nullptr},
    {"WinHttpAddRequestHeaders", 0, (void*)(uptr)&WinHttpAddRequestHeaders, nullptr},
    {"WinHttpSendRequest", 0, (void*)(uptr)&WinHttpSendRequest, nullptr},
    {"WinHttpWriteData", 0, (void*)(uptr)&WinHttpWriteData, nullptr},
    {"WinHttpReceiveResponse", 0, (void*)(uptr)&WinHttpReceiveResponse, nullptr},
    {"WinHttpQueryHeaders", 0, (void*)(uptr)&WinHttpQueryHeaders, nullptr},
    {"WinHttpQueryDataAvailable", 0, (void*)(uptr)&WinHttpQueryDataAvailable, nullptr},
    {"WinHttpReadData", 0, (void*)(uptr)&WinHttpReadData, nullptr},
    {"WinHttpCloseHandle", 0, (void*)(uptr)&WinHttpCloseHandle, nullptr},
    {"WinHttpSetTimeouts", 0, (void*)(uptr)&WinHttpSetTimeouts, nullptr},
    {"WinHttpSetOption", 0, (void*)(uptr)&WinHttpSetOption, nullptr},
    {"WinHttpSetStatusCallback", 0, (void*)(uptr)&WinHttpSetStatusCallback, nullptr},
    {"WinHttpCrackUrl", 0, (void*)(uptr)&WinHttpCrackUrl, nullptr},
    {"WinHttpQueryOption", 0, (void*)(uptr)&WinHttpQueryOption, nullptr},
    {"WinHttpGetProxyForUrl", 0, (void*)(uptr)&WinHttpGetProxyForUrl, nullptr},
    {"WinHttpGetDefaultProxyConfiguration", 0,
     (void*)(uptr)&WinHttpGetDefaultProxyConfiguration, nullptr},
    {"WinHttpCheckPlatform", 0, (void*)(uptr)&WinHttpCheckPlatform, nullptr},
    {"WinHttpGetIEProxyConfigForCurrentUser", 0,
     (void*)(uptr)&WinHttpGetIEProxyConfigForCurrentUser, nullptr},
};

void winhttp_init(void) {
    Module* m = module_find("winhttp.dll");
    if (!m) {
        module_register_builtin("winhttp.dll", g_winhttp_exports,
                                (u32)ARRAY_SIZE(g_winhttp_exports), 0, nullptr);
        return;
    }
    u32 installed = 0;
    for (u32 i = 0; i < (u32)ARRAY_SIZE(g_winhttp_exports); i++) {
        if (module_set_export_fn(m, g_winhttp_exports[i].name,
                                 g_winhttp_exports[i].fn) ||
            module_add_export(m, g_winhttp_exports[i].name, g_winhttp_exports[i].fn))
            installed++;
    }
    LOG_DEBUG("winhttp: installed %u exports", installed);
}
