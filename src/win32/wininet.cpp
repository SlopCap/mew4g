// Synchronous WinINet URL requests, backed by an optional host libcurl.

#include "core/common.h"
#include "core/fp_state.h"
#include "core/teb.h"
#include "core/strings.h"
#include "win32/win32.h"
#include "module/module.h"
#include "core/sync.h"
#include "core/handles.h"
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifdef MEW4G_STATIC_MUSL
#include "loader/static_dlopen.h"
#include "bridge/sdl_dlopen.h"
#define CURL_HOST_ENTER() sdl_host_enter()
#define CURL_HOST_LEAVE() sdl_host_leave()
#else
#define CURL_HOST_ENTER() ((void)0)
#define CURL_HOST_LEAVE() ((void)0)
#endif

namespace {

struct CurlApi {
    void* library;
    void* (*easy_init)();
    int (*easy_setopt)(void*, int, ...);
    int (*easy_perform)(void*);
    int (*easy_getinfo)(void*, int, ...);
    void (*easy_cleanup)(void*);
    int (*global_init)(long);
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
    CURL_HOST_ENTER();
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
        g_curl.easy_getinfo = (decltype(g_curl.easy_getinfo))sym(lib, "curl_easy_getinfo");
        g_curl.easy_cleanup = (decltype(g_curl.easy_cleanup))sym(lib, "curl_easy_cleanup");
        g_curl.global_init = (decltype(g_curl.global_init))sym(lib, "curl_global_init");
        g_curl.slist_append = (decltype(g_curl.slist_append))sym(lib, "curl_slist_append");
        g_curl.slist_free_all = (decltype(g_curl.slist_free_all))sym(lib, "curl_slist_free_all");
        if (g_curl.easy_init && g_curl.easy_setopt && g_curl.easy_perform &&
            g_curl.easy_getinfo && g_curl.easy_cleanup && g_curl.global_init && g_curl.slist_append &&
            g_curl.slist_free_all && !g_curl.global_init(3L))
            g_curl.library = lib;
        else
            close(lib);
    }
    CURL_HOST_LEAVE();
}

struct InternetHandle {
    u32 kind;
    char* agent;
    char* proxy;
    char* bypass;
    u32 access;
    char* data;
    size_t size;
    size_t pos;
    u32 refs; // Protected by g_internet_lock; includes the open handle.
    void* easy;
    bool no_cookies;
};

static mew4g_mutex_t g_internet_lock = MEW4G_MUTEX_INITIALIZER;

static void internet_free(InternetHandle* h) {
    free(h->agent); free(h->proxy); free(h->bypass); free(h->data); free(h);
}

struct InternetRef {
    InternetHandle* h;
    explicit InternetRef(void* handle) {
        mew4g_mutex_lock(&g_internet_lock);
        h = (InternetHandle*)handle_get((u32)(uptr)handle, HANDLE_INTERNET);
        if (h) ++h->refs;
        mew4g_mutex_unlock(&g_internet_lock);
    }
    InternetRef(const InternetRef&) = delete;
    InternetRef& operator=(const InternetRef&) = delete;
    ~InternetRef() {
        if (!h) return;
        mew4g_mutex_lock(&g_internet_lock);
        bool last = --h->refs == 0;
        mew4g_mutex_unlock(&g_internet_lock);
        if (last) internet_free(h);
    }
};

// libcurl invokes this on the same host-libc thread as easy_perform.
static size_t curl_write(char* data, size_t size, size_t count, void* opaque) {
    CURL_HOST_LEAVE();
    InternetHandle* h = (InternetHandle*)opaque;
    size_t n = size && count > (size_t)-1 / size ? 0 : size * count;
    if (n > (size_t)-1 - h->size) n = 0;
    char* next = n ? (char*)realloc(h->data, h->size + n) : nullptr;
    if (next) {
        h->data = next;
        memcpy(h->data + h->size, data, n);
        h->size += n;
    } else if (n) {
        n = 0;
    }
    CURL_HOST_ENTER();
    return n;
}

// Session cookies are deliberately host-only. Refuse attributes we cannot
// enforce rather than accidentally leaking a cookie across origins.
struct Cookie {
    Cookie* next;
    char* host;
    char* path;
    char* name;
    char* value;
    bool secure;
    bool http_only;
};
static Cookie* g_cookies;
static mew4g_mutex_t g_cookie_lock = MEW4G_MUTEX_INITIALIZER;

static bool cookie_url(const char* url, char* host, usize host_cap,
                       char* path, usize path_cap, bool* secure) {
    if (!url) return false;
    const char* p;
    if (!strncasecmp(url, "https://", 8)) { p = url + 8; *secure = true; }
    else if (!strncasecmp(url, "http://", 7)) { p = url + 7; *secure = false; }
    else return false;
    const char* end = p;
    while (*end && *end != '/' && *end != '?' && *end != '#') ++end;
    if (end == p || memchr(p, '@', end - p)) return false;
    const char* host_end = end;
    if (*p == '[') {
        const char* close = (const char*)memchr(p, ']', end - p);
        if (!close) return false;
        host_end = close + 1;
    } else {
        const char* colon = (const char*)memchr(p, ':', end - p);
        if (colon) host_end = colon;
    }
    usize n = (usize)(host_end - p);
    if (!n || n >= host_cap) return false;
    memcpy(host, p, n); host[n] = 0;
    const char* path_end = end;
    if (*end == '/') while (*path_end && *path_end != '?' && *path_end != '#') ++path_end;
    n = (usize)(path_end - end);
    if (n >= path_cap) return false;
    if (!n) { path[0] = '/'; path[1] = 0; }
    else { memcpy(path, end, n); path[n] = 0; }
    return true;
}

// A redirect may only retain caller-provided headers within the same origin.
// Unknown or malformed authorities are treated as different origins.
static bool same_origin(const char* a, const char* b) {
    struct Origin { const char* host; usize host_len; u32 port; bool secure; };
    auto parse = [](const char* url, Origin* out) -> bool {
        const char* p;
        if (!strncasecmp(url, "http://", 7)) { p = url + 7; out->secure = false; }
        else if (!strncasecmp(url, "https://", 8)) { p = url + 8; out->secure = true; }
        else return false;
        const char* end = p;
        while (*end && *end != '/' && *end != '?' && *end != '#') ++end;
        if (p == end || memchr(p, '@', end - p)) return false;
        const char* host_end = end;
        if (*p == '[') {
            const char* close = (const char*)memchr(p, ']', end - p);
            if (!close) return false;
            host_end = close + 1;
        } else {
            const char* colon = (const char*)memchr(p, ':', end - p);
            if (colon) host_end = colon;
        }
        if (host_end == p) return false;
        out->host = p;
        out->host_len = (usize)(host_end - p);
        out->port = out->secure ? 443 : 80;
        if (host_end != end) {
            if (*host_end++ != ':' || host_end == end) return false;
            u32 port = 0;
            while (host_end != end) {
                if (*host_end < '0' || *host_end > '9') return false;
                port = port * 10 + (u32)(*host_end++ - '0');
                if (port > 65535) return false;
            }
            out->port = port;
        }
        return true;
    };
    Origin x = {}, y = {};
    return parse(a, &x) && parse(b, &y) && x.secure == y.secure &&
           x.port == y.port && x.host_len == y.host_len &&
           !strncasecmp(x.host, y.host, x.host_len);
}

static bool cookie_path_match(const char* request, const char* cookie) {
    usize n = strlen(cookie);
    if (!n) return true;
    return !strncmp(request, cookie, n) &&
           (request[n] == 0 || cookie[n - 1] == '/' || request[n] == '/');
}

// Returns a heap-owned header value, or nullptr when no cookie matches.
// Allocation failures are distinguished from an empty jar.
static char* cookie_collect(const char* host, const char* path, bool secure, bool include_http_only,
                            bool* oom, const char* filter_name = nullptr) {
    if (oom) *oom = false;
    mew4g_mutex_lock(&g_cookie_lock);
    usize total = 0;
    for (Cookie* c = g_cookies; c; c = c->next)
        if (!strcasecmp(c->host, host) && cookie_path_match(path, c->path) &&
            (!c->secure || secure) && (include_http_only || !c->http_only) &&
            (!filter_name || !*filter_name || !strcmp(c->name, filter_name)))
            total += strlen(c->name) + strlen(c->value) + 3;
    char* result = total ? (char*)malloc(total + 1) : nullptr;
    if (total && !result && oom) *oom = true;
    if (result) {
        result[0] = 0;
        for (Cookie* c = g_cookies; c; c = c->next) {
            if (strcasecmp(c->host, host) || !cookie_path_match(path, c->path) ||
                (c->secure && !secure) || (c->http_only && !include_http_only) ||
                (filter_name && *filter_name && strcmp(c->name, filter_name))) continue;
            if (*result) strcat(result, "; ");
            if (*c->name) { strcat(result, c->name); strcat(result, "="); }
            strcat(result, c->value);
        }
    }
    mew4g_mutex_unlock(&g_cookie_lock);
    return result;
}

static BOOL cookie_set(const char* url, const char* name, const char* data, bool from_http) {
    char host[256], path[1024]; bool secure_url;
    if (!data || !cookie_url(url, host, sizeof(host), path, sizeof(path), &secure_url)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_;
    }
    char* copy = strdup(data);
    if (!copy) { teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return FALSE_; }
    char* attrs = strchr(copy, ';');
    if (attrs) *attrs++ = 0;
    char* cookie_name = (char*)(name ? name : "");
    char* value = copy;
    if (!name) {
        char* eq = strchr(copy, '=');
        if (eq) { *eq = 0; cookie_name = copy; value = eq + 1; }
    }
    if (strchr(cookie_name, '=') || strpbrk(cookie_name, "\r\n;") ||
        strpbrk(value, "\r\n")) {
        free(copy); teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_;
    }
    char* last = strrchr(path, '/');
    if (last && last != path) *last = 0; else strcpy(path, "/");
    bool secure = false, remove = false, http_only = false;
    for (char* attr = attrs; attr && *attr;) {
        char* next = strchr(attr, ';');
        if (next) *next++ = 0;
        while (*attr == ' ' || *attr == '\t') ++attr;
        char* attr_end = attr + strlen(attr);
        while (attr_end > attr && (attr_end[-1] == ' ' || attr_end[-1] == '\t'))
            *--attr_end = 0;
        if (!strcasecmp(attr, "secure")) secure = true;
        else if (!strcasecmp(attr, "httponly") && from_http) http_only = true;
        else if (!strncasecmp(attr, "path=", 5) && attr[5] == '/') {
            if (strlen(attr + 5) >= sizeof(path)) { free(copy); teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
            strcpy(path, attr + 5);
        } else if (!strncasecmp(attr, "max-age=", 8)) {
            char* endp = nullptr;
            long age = strtol(attr + 8, &endp, 10);
            if (endp != attr + 8 && age <= 0) remove = true;
        } else if (!strncasecmp(attr, "expires=", 8) ||
                   !strncasecmp(attr, "domain=", 7) ||
                   !strncasecmp(attr, "samesite=", 9) ||
                   !strncasecmp(attr, "priority=", 9) ||
                   !strcasecmp(attr, "partitioned")) {
            // Accept standard cookie attributes.
        } else if (*attr) { free(copy); teb_set_last_error(ERROR_CALL_NOT_IMPLEMENTED); return FALSE_; }
        attr = next;
    }
    if (secure && !secure_url) { free(copy); teb_set_last_error(ERROR_ACCESS_DENIED); return FALSE_; }
    Cookie* c = nullptr;
    if (!remove) {
        c = (Cookie*)calloc(1, sizeof(*c));
        if (c) { c->host = strdup(host); c->path = strdup(path); c->name = strdup(cookie_name); c->value = strdup(value); c->secure = secure; c->http_only = http_only; }
        if (!c || !c->host || !c->path || !c->name || !c->value) {
            if (c) { free(c->host); free(c->path); free(c->name); free(c->value); free(c); }
            free(copy); teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return FALSE_;
        }
    }
    mew4g_mutex_lock(&g_cookie_lock);
    Cookie** link = &g_cookies;
    while (*link) {
        Cookie* old = *link;
        if (!strcasecmp(old->host, host) && !strcmp(old->path, path) && !strcmp(old->name, cookie_name)) {
            if (old->http_only && !from_http) {
                mew4g_mutex_unlock(&g_cookie_lock);
                if (c) { free(c->host); free(c->path); free(c->name); free(c->value); free(c); }
                free(copy); teb_set_last_error(ERROR_ACCESS_DENIED); return FALSE_;
            }
            *link = old->next; free(old->host); free(old->path); free(old->name); free(old->value); free(old); break;
        }
        link = &old->next;
    }
    if (c) { c->next = g_cookies; g_cookies = c; }
    mew4g_mutex_unlock(&g_cookie_lock);
    free(copy);
    return TRUE_;
}

static constexpr u32 kInternetCookieHttpOnly = 0x00002000u;
static constexpr u32 kCookieStateUnknown = 0u;
static constexpr u32 kCookieStateAccept = 1u;

BOOL MEW4GAPI InternetSetCookieA(const char* url, const char* name, const char* data) {
    return cookie_set(url, name, data, false);
}

u32 MEW4GAPI InternetSetCookieExA(const char* url, const char* name, const char* data,
                                  u32 flags, u32 reserved) {
    (void)reserved;
    bool allow_http_only = (flags & kInternetCookieHttpOnly) != 0;
    return cookie_set(url, name, data, allow_http_only) ? kCookieStateAccept : kCookieStateUnknown;
}

static char* cookie_get(const char* url, bool include_http_only = false,
                        const char* filter_name = nullptr) {
    char host[256], path[1024]; bool secure;
    if (!cookie_url(url, host, sizeof(host), path, sizeof(path), &secure)) {
        teb_set_last_error(ERROR_INVALID_PARAMETER); return nullptr;
    }
    bool oom = false;
    char* result = cookie_collect(host, path, secure, include_http_only, &oom, filter_name);
    if (!result) teb_set_last_error(oom ? ERROR_NOT_ENOUGH_MEMORY : 259); // ERROR_NO_MORE_ITEMS
    return result;
}

BOOL MEW4GAPI InternetGetCookieExA(const char* url, const char* name, char* data,
                                   u32* size, u32 flags, void* reserved) {
    (void)reserved;
    if (!size) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char* value = cookie_get(url, (flags & kInternetCookieHttpOnly) != 0, name);
    if (!value) { *size = 0; return FALSE_; }
    u32 needed = (u32)strlen(value) + 1;
    if (!data || *size < needed) { *size = needed; free(value); teb_set_last_error(ERROR_INSUFFICIENT_BUFFER); return FALSE_; }
    memcpy(data, value, needed); *size = needed; free(value); return TRUE_;
}

BOOL MEW4GAPI InternetGetCookieA(const char* url, const char* name, char* data, u32* size) {
    return InternetGetCookieExA(url, name, data, size, 0, nullptr);
}

static char* cookie_narrow(const u16* value) {
    if (!value) return nullptr;
    i32 len = utf16_to_utf8(value, -1, nullptr, 0);
    if (len < 0) return nullptr;
    char* result = (char*)malloc((usize)len + 1);
    if (result) utf16_to_utf8(value, -1, result, len + 1);
    return result;
}

BOOL MEW4GAPI InternetSetCookieW(const u16* url, const u16* name, const u16* data) {
    char* u = cookie_narrow(url); char* n = cookie_narrow(name); char* d = cookie_narrow(data);
    if ((url && !u) || (name && !n) || (data && !d)) {
        free(u); free(n); free(d); teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return FALSE_;
    }
    BOOL ok = InternetSetCookieA(u, n, d);
    free(u); free(n); free(d); return ok;
}

u32 MEW4GAPI InternetSetCookieExW(const u16* url, const u16* name, const u16* data,
                                  u32 flags, u32 reserved) {
    char* u = cookie_narrow(url); char* n = cookie_narrow(name); char* d = cookie_narrow(data);
    if ((url && !u) || (name && !n) || (data && !d)) {
        free(u); free(n); free(d); teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return kCookieStateUnknown;
    }
    u32 state = InternetSetCookieExA(u, n, d, flags, reserved);
    free(u); free(n); free(d); return state;
}

BOOL MEW4GAPI InternetGetCookieExW(const u16* url, const u16* name, u16* data,
                                   u32* size, u32 flags, void* reserved) {
    (void)reserved;
    if (!size) { teb_set_last_error(ERROR_INVALID_PARAMETER); return FALSE_; }
    char* u = cookie_narrow(url);
    char* n = cookie_narrow(name);
    if ((url && !u) || (name && !n)) {
        free(u); free(n);
        teb_set_last_error(ERROR_NOT_ENOUGH_MEMORY); return FALSE_;
    }
    char* value = cookie_get(u, (flags & kInternetCookieHttpOnly) != 0, n);
    free(u); free(n);
    if (!value) { *size = 0; return FALSE_; }
    u32 needed = (u32)utf8_to_utf16(value, -1, nullptr, 0) + 1;
    if (!data || *size < needed) { *size = needed; free(value); teb_set_last_error(ERROR_INSUFFICIENT_BUFFER); return FALSE_; }
    utf8_to_utf16(value, -1, data, (i32)*size); *size = needed; free(value); return TRUE_;
}

BOOL MEW4GAPI InternetGetCookieW(const u16* url, const u16* name, u16* data, u32* size) {
    return InternetGetCookieExW(url, name, data, size, 0, nullptr);
}

// libcurl provides complete header lines, not NUL-terminated strings. Use
// the effective URL for each response so redirected cookies remain scoped to
// the origin that actually set them.
static size_t curl_cookie_header(char* line, size_t size, size_t count, void* opaque) {
    CURL_HOST_LEAVE();
    if (size && count > (size_t)-1 / size) {
        CURL_HOST_ENTER();
        return 0;
    }
    size_t n = size * count;
    InternetHandle* h = (InternetHandle*)opaque;
    if (!h->no_cookies && n > 11 && !strncasecmp(line, "Set-Cookie:", 11)) {
        char* effective = nullptr;
        CURL_HOST_ENTER();
        int result = g_curl.easy_getinfo(h->easy, 0x100001, &effective);
        CURL_HOST_LEAVE();
        if (!result && effective) {
            size_t len = n - 11;
            while (len && (line[11 + len - 1] == '\r' || line[11 + len - 1] == '\n')) --len;
            char* data = (char*)malloc(len + 1);
            if (data) {
                memcpy(data, line + 11, len); data[len] = 0;
                char* value = data;
                while (*value == ' ' || *value == '\t') ++value;
                cookie_set(effective, nullptr, value, true);
                free(data);
            }
        }
    }
    CURL_HOST_ENTER();
    return n;
}

static u32 wininet_error_from_curl(int rc) {
    switch (rc) {
    case 1: case 2: case 3: case 4: return 12005; // ERROR_INTERNET_INVALID_URL
    case 6: return 12007;                         // ERROR_INTERNET_NAME_NOT_RESOLVED
    case 7: return 12029;                         // ERROR_INTERNET_CANNOT_CONNECT
    case 28: return 12002;                        // ERROR_INTERNET_TIMEOUT
    case 35: case 51: case 53: case 54: case 58: case 59: case 60:
    case 64: case 66: case 77: case 80: case 83: case 90: case 91:
        return 12175;                             // ERROR_INTERNET_SECURITY_CHANNEL_ERROR
    case 18: case 55: case 56: case 92: return 12032; // ERROR_INTERNET_INVALID_SERVER_RESPONSE
    default: return 12030;                        // ERROR_INTERNET_CONNECTION_ABORTED
    }
}

extern "C" BOOL MEW4GAPI mew4g_network_alive(u32* flags);

BOOL MEW4GAPI InternetGetConnectedState(u32* flags, u32 reserved) {
    (void)reserved;
    BOOL alive = mew4g_network_alive(nullptr);
    if (flags) *flags = alive ? 0x2 : 0; // INTERNET_CONNECTION_LAN
    return alive;
}

void* MEW4GAPI InternetOpenA(const char* agent, u32 access, const char* proxy,
                             const char* bypass, u32 flags) {
    // Async callbacks and preconfigured Windows proxy settings are not yet
    // supported; never silently turn those requests into synchronous ones.
    if ((flags & 0x10000000u) || (access != 0 && access != 1 && access != 3 && access != 4) ||
        (access == 3 && (!proxy || !*proxy))) {
        teb_set_last_error(87); return nullptr;
    }
    mew4g_once(&g_curl_once, curl_load);
    if (!g_curl.library) {
        teb_set_last_error(12007);
        return nullptr;
    }
    InternetHandle* h = (InternetHandle*)calloc(1, sizeof(*h));
    if (!h) { teb_set_last_error(8); return nullptr; }
    h->kind = 1;
    h->refs = 1;
    h->access = access;
    h->agent = agent ? strdup(agent) : nullptr;
    h->proxy = proxy ? strdup(proxy) : nullptr;
    h->bypass = bypass ? strdup(bypass) : nullptr;
    if ((agent && !h->agent) || (proxy && !h->proxy) || (bypass && !h->bypass)) {
        free(h->agent); free(h->proxy); free(h->bypass); free(h);
        teb_set_last_error(8); return nullptr;
    }
    u32 id = handle_alloc(HANDLE_INTERNET, h);
    if (!id) {
        free(h->agent); free(h->proxy); free(h->bypass); free(h);
        teb_set_last_error(8); return nullptr;
    }
    return (void*)(uptr)id;
}

void* MEW4GAPI InternetOpenUrlA(void* handle, const char* url,
                                const char* headers, u32 headers_len,
                                u32 flags, u32 ctx) {
    (void)flags; (void)ctx;
    InternetRef session_ref(handle);
    InternetHandle* session = session_ref.h;
    if (!session || session->kind != 1 || !url || (!headers && headers_len)) {
        teb_set_last_error(87); return nullptr;
    }
    InternetHandle* h = (InternetHandle*)calloc(1, sizeof(*h));
    if (!h) { teb_set_last_error(8); return nullptr; }
    h->kind = 2;
    h->refs = 1;
    size_t header_size = headers ? (headers_len == 0xffffffffu ? strlen(headers) : headers_len) : 0;
    char* header_copy = nullptr;
    if (header_size) {
        if (header_size == (size_t)-1) { free(h); teb_set_last_error(8); return nullptr; }
        header_copy = (char*)malloc(header_size + 1);
        if (!header_copy) { free(h); teb_set_last_error(8); return nullptr; }
        memcpy(header_copy, headers, header_size); header_copy[header_size] = 0;
    }
    char* cookies = nullptr;
    int result = 0;
    {
        HostCallFp fp;
        CURL_HOST_ENTER();
        void* easy = g_curl.easy_init();
        h->easy = easy;
        h->no_cookies = (flags & 0x00080000u) != 0;
        void* list = nullptr;
        result = easy ? 0 : 1;
        for (char* line = header_copy; !result && line && *line;) {
            char* end = line;
            while (*end && *end != '\r' && *end != '\n') ++end;
            char* next = end;
            if (*next) {
                while (*next == '\r' || *next == '\n') ++next;
                *end = 0;
            }
            if (*line) {
                void* added = g_curl.slist_append(list, line);
                if (!added) result = 1; else list = added;
            }
            line = next;
        }
        if (easy) {
            // Stable libcurl ABI option numbers: URL, USERAGENT, WRITEDATA,
            // WRITEFUNCTION, FOLLOWLOCATION, NOSIGNAL.
            if (!result) result = g_curl.easy_setopt(easy, 10002, url);
            if (!result && session->agent) result = g_curl.easy_setopt(easy, 10018, session->agent);
            if (!result && list) result = g_curl.easy_setopt(easy, 10023, list);
            if (!result && session->access == 1) result = g_curl.easy_setopt(easy, 10004, "");
            if (!result && session->access == 3) result = g_curl.easy_setopt(easy, 10004, session->proxy);
            if (!result && session->bypass) result = g_curl.easy_setopt(easy, 10177, session->bypass);
            // Restrict direct and redirected URLs to HTTP(S).
            if (!result) result = g_curl.easy_setopt(easy, 181, 3L);
            if (!result) result = g_curl.easy_setopt(easy, 182, 3L);
            if (!result) result = g_curl.easy_setopt(easy, 10001, h);
            if (!result) result = g_curl.easy_setopt(easy, 20011, &curl_write);
            if (!result) result = g_curl.easy_setopt(easy, 10029, h); // CURLOPT_HEADERDATA
            if (!result) result = g_curl.easy_setopt(easy, 20079, &curl_cookie_header);
            // Follow redirects ourselves so each hop receives only cookies scoped
            // to its own URL. CURLOPT_COOKIE otherwise follows across origins.
            if (!result) result = g_curl.easy_setopt(easy, 52, 0L);
            if (!result) result = g_curl.easy_setopt(easy, 99, 1L);
            CURL_HOST_LEAVE();
            char* current = strdup(url);
            if (!current) result = 1;
            CURL_HOST_ENTER();
            for (u32 redirects = 0; !result; ++redirects) {
                CURL_HOST_LEAVE();
                free(cookies); cookies = nullptr;
                if (!h->no_cookies) {
                    char host[256], path[1024]; bool secure = false, oom = false;
                    if (!cookie_url(current, host, sizeof(host), path, sizeof(path), &secure)) {
                        CURL_HOST_ENTER(); result = 3; break;
                    }
                    cookies = cookie_collect(host, path, secure, true, &oom);
                    if (oom) { CURL_HOST_ENTER(); result = 27; break; }
                }
                free(h->data); h->data = nullptr; h->size = h->pos = 0;
                CURL_HOST_ENTER();
                result = g_curl.easy_setopt(easy, 10002, current);
                if (!result) result = g_curl.easy_setopt(easy, 10022, cookies);
                if (!result) result = g_curl.easy_perform(easy);
                if (result || (flags & 0x00200000u)) break; // INTERNET_FLAG_NO_AUTO_REDIRECT
                char* next = nullptr;
                result = g_curl.easy_getinfo(easy, 0x10001f, &next); // CURLINFO_REDIRECT_URL
                if (result || !next) break;
                if (redirects >= 19) { result = 47; break; }
                CURL_HOST_LEAVE();
                bool preserve_headers = same_origin(current, next);
                char* copy = strdup(next);
                if (copy) { free(current); current = copy; }
                CURL_HOST_ENTER();
                if (!copy) { result = 27; break; }
                // Drop all caller-supplied headers on an origin change: arbitrary
                // application-defined headers may contain credentials too. Never
                // restore them if a later redirect returns to the original origin.
                if (!preserve_headers && list)
                    result = g_curl.easy_setopt(easy, 10023, (void*)nullptr);
            }
            CURL_HOST_LEAVE();
            free(current);
            CURL_HOST_ENTER();
            g_curl.easy_cleanup(easy);
        }
        if (list) g_curl.slist_free_all(list);
        CURL_HOST_LEAVE();
    }
    free(header_copy);
    free(cookies);
    if (result) {
        free(h->data); free(h); teb_set_last_error(wininet_error_from_curl(result)); return nullptr;
    }
    u32 id = handle_alloc(HANDLE_INTERNET, h);
    if (!id) { free(h->data); free(h); teb_set_last_error(8); return nullptr; }
    return (void*)(uptr)id;
}

BOOL MEW4GAPI InternetReadFile(void* handle, void* buffer, u32 to_read,
                               u32* read) {
    InternetRef ref(handle);
    InternetHandle* h = ref.h;
    if (read) *read = 0;
    if (!h || h->kind != 2 || !read || (!buffer && to_read)) {
        teb_set_last_error(87); return FALSE_;
    }
    mew4g_mutex_lock(&g_internet_lock);
    size_t n = h->size - h->pos;
    if (n > to_read) n = to_read;
    if (n) memcpy(buffer, h->data + h->pos, n);
    h->pos += n;
    *read = (u32)n;
    mew4g_mutex_unlock(&g_internet_lock);
    return TRUE_;
}

BOOL MEW4GAPI InternetCloseHandle(void* handle) {
    mew4g_mutex_lock(&g_internet_lock);
    InternetHandle* h = (InternetHandle*)handle_get((u32)(uptr)handle, HANDLE_INTERNET);
    if (!h || !handle_close((u32)(uptr)handle, nullptr, nullptr, HANDLE_NONE, true)) {
        mew4g_mutex_unlock(&g_internet_lock);
        teb_set_last_error(6); return FALSE_;
    }
    bool last = --h->refs == 0;
    mew4g_mutex_unlock(&g_internet_lock);
    if (last) internet_free(h);
    return TRUE_;
}

} // namespace

static const ModuleExport g_wininet_exports[] = {
    {"InternetGetCookieA", 0, (void*)&InternetGetCookieA, nullptr},
    {"InternetGetCookieW", 0, (void*)&InternetGetCookieW, nullptr},
    {"InternetGetCookieExA", 0, (void*)&InternetGetCookieExA, nullptr},
    {"InternetGetCookieExW", 0, (void*)&InternetGetCookieExW, nullptr},
    {"InternetSetCookieA", 0, (void*)&InternetSetCookieA, nullptr},
    {"InternetSetCookieW", 0, (void*)&InternetSetCookieW, nullptr},
    {"InternetSetCookieExA", 0, (void*)&InternetSetCookieExA, nullptr},
    {"InternetSetCookieExW", 0, (void*)&InternetSetCookieExW, nullptr},
    {"InternetGetConnectedState", 0, (void*)&InternetGetConnectedState, nullptr},
    {"InternetOpenA", 0, (void*)&InternetOpenA, nullptr},
    {"InternetOpenUrlA", 0, (void*)&InternetOpenUrlA, nullptr},
    {"InternetReadFile", 0, (void*)&InternetReadFile, nullptr},
    {"InternetCloseHandle", 0, (void*)&InternetCloseHandle, nullptr},
};

void wininet_init(void) {
    module_register_builtin("wininet.dll", g_wininet_exports,
                            (u32)ARRAY_SIZE(g_wininet_exports), 0, nullptr);
}
