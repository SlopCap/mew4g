// Deterministic stand-in for the host libcurl used by src/win32/winhttp.cpp.
//
// The services fixture needs one request to succeed and one to fail, without a
// network or a 32-bit system libcurl. services.sh builds this as a shared
// object, puts it on LD_LIBRARY_PATH ahead of any real libcurl, and the
// runtime's dlopen("libcurl.so.4") picks it up.
#include <stdarg.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <unistd.h>

#define BODY_SIZE 16384

#define CURLOPT_URL 10002
#define CURLOPT_WRITEDATA 10001
#define CURLOPT_WRITEFUNCTION 20011
#define CURLOPT_HEADERDATA 10029
#define CURLOPT_HEADERFUNCTION 20079
#define CURLINFO_RESPONSE_CODE 0x200002
#define CURLE_COULDNT_CONNECT 7

typedef size_t (*write_fn)(char*, size_t, size_t, void*);
typedef size_t (*header_fn)(char*, size_t, size_t, void*);

struct fake_easy {
    char url[1024];
    char redirect[1024];
    char* write_data;
    write_fn write_cb;
    char* header_data;
    header_fn header_cb;
    long code;
    char cookie[1024];
    int wininet_request;
    void* headers;
};

struct fake_header { struct fake_header* next; char* text; };

static unsigned char g_body[BODY_SIZE];

void* curl_easy_init(void) {
    return calloc(1, sizeof(struct fake_easy));
}

void curl_easy_cleanup(void* easy) {
    free(easy);
}

int curl_global_init(long flags) {
    (void)flags;
    return 0;
}

void* curl_slist_append(void* list, const char* text) {
    struct fake_header* item = calloc(1, sizeof(*item));
    if (!item) return NULL;
    item->text = strdup(text);
    if (!item->text) { free(item); return NULL; }
    if (!list) return item;
    struct fake_header* tail = list;
    while (tail->next) tail = tail->next;
    tail->next = item;
    return list;
}

void curl_slist_free_all(void* list) {
    struct fake_header* item = list;
    while (item) {
        struct fake_header* next = item->next;
        free(item->text); free(item); item = next;
    }
}

int curl_easy_setopt(void* easy, int option, ...) {
    struct fake_easy* e = (struct fake_easy*)easy;
    va_list ap;
    va_start(ap, option);
    switch (option) {
    case CURLOPT_URL: {
        const char* url = va_arg(ap, const char*);
        strncpy(e->url, url ? url : "", sizeof(e->url) - 1);
        break;
    }
    case CURLOPT_WRITEDATA: e->write_data = va_arg(ap, char*); break;
    case CURLOPT_WRITEFUNCTION: e->write_cb = va_arg(ap, write_fn); break;
    case CURLOPT_HEADERDATA: e->header_data = va_arg(ap, char*); break;
    case CURLOPT_HEADERFUNCTION: e->header_cb = va_arg(ap, header_fn); break;
    case 10023: e->headers = va_arg(ap, void*); break;
    case 10022: {
        const char* cookie = va_arg(ap, const char*);
        e->cookie[0] = 0;
        if (cookie) { strncpy(e->cookie, cookie, sizeof(e->cookie) - 1); e->wininet_request = 1; }
        break;
    }
    default:
        // Every other option this fixture's request path sets is a string or
        // a 32-bit long, so consuming a pointer-sized argument is correct.
        (void)va_arg(ap, void*);
        break;
    }
    va_end(ap);
    return 0;
}

int curl_easy_perform(void* easy) {
    struct fake_easy* e = (struct fake_easy*)easy;
    if (!e || !e->url[0])
        return 1;

    if (strstr(e->url, "/fail"))
        return CURLE_COULDNT_CONNECT;

    if (e->header_cb && (strstr(e->url, "/redirect-http") ||
                         strstr(e->url, "/redirect-downgrade"))) {
        static const char status[] = "HTTP/1.1 302 Found\r\n";
        static const char location[] = "Location: http://example.test/final\r\n";
        if (e->header_cb((char*)status, 1, sizeof(status) - 1, e->header_data) != sizeof(status) - 1 ||
            e->header_cb((char*)location, 1, sizeof(location) - 1, e->header_data) != sizeof(location) - 1)
            return 23; // CURLE_WRITE_ERROR
    }

    // WinINet's loopback fixture expects a real connection so it can inspect
    // the Cookie header while closing the session concurrently.
    if (e->wininet_request && !strncmp(e->url, "http://127.0.0.1:", 17)) {
        unsigned long port = strtoul(e->url + 17, NULL, 10);
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in addr = {0};
        addr.sin_family = AF_INET;
        addr.sin_port = htons((unsigned short)port);
        addr.sin_addr.s_addr = htonl(0x7f000001);
        if (fd < 0 || connect(fd, (struct sockaddr*)&addr, sizeof(addr))) {
            if (fd >= 0) close(fd);
            return CURLE_COULDNT_CONNECT;
        }
        char request[1400];
        const char* path = strchr(e->url + 17, '/');
        int len = snprintf(request, sizeof(request),
                           "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\n%s%s%s",
                           path ? path : "/", *e->cookie ? "Cookie: " : "", e->cookie,
                           *e->cookie ? "\r\n" : "");
        for (struct fake_header* h = e->headers; h && len >= 0 && (size_t)len < sizeof(request); h = h->next) {
            int added = snprintf(request + len, sizeof(request) - len, "%s\r\n", h->text);
            if (added < 0) { len = -1; break; }
            len += added;
        }
        if (len >= 0 && (size_t)len < sizeof(request))
            len += snprintf(request + len, sizeof(request) - len, "Connection: close\r\n\r\n");
        if (len < 0 || (size_t)len >= sizeof(request) || send(fd, request, len, 0) != len) {
            close(fd); return CURLE_COULDNT_CONNECT;
        }
        char response[2048]; size_t used = 0;
        ssize_t n;
        while (used < sizeof(response) - 1 && (n = recv(fd, response + used, sizeof(response) - 1 - used, 0)) > 0) {
            used += (size_t)n;
            response[used] = 0;
            char* body = strstr(response, "\r\n\r\n");
            if (body && used - (size_t)(body + 4 - response) >= 2) break;
        }
        close(fd); response[used] = 0;
        char* body = strstr(response, "\r\n\r\n");
        if (!body) return CURLE_COULDNT_CONNECT;
        body += 4;
        e->redirect[0] = 0;
        char* location = strstr(response, "Location: ");
        if (location && location < body) {
            location += 10;
            char* end = strchr(location, '\r');
            if (end && (!strncmp(location, "http://", 7) || !strncmp(location, "https://", 8))) {
                size_t n = (size_t)(end - location);
                if (n < sizeof(e->redirect)) {
                    memcpy(e->redirect, location, n);
                    e->redirect[n] = 0;
                }
            } else if (end && *location == '/') {
                const char* path = strchr(e->url + 17, '/');
                size_t origin = path ? (size_t)(path - e->url) : strlen(e->url);
                if (origin + (size_t)(end - location) < sizeof(e->redirect)) {
                    memcpy(e->redirect, e->url, origin);
                    memcpy(e->redirect + origin, location, (size_t)(end - location));
                    e->redirect[origin + (size_t)(end - location)] = 0;
                }
            }
        }
        if (e->header_cb) {
            char* line = response;
            while (line < body) {
                char* end = strchr(line, '\n');
                if (!end || end >= body) break;
                size_t len = (size_t)(end + 1 - line);
                if (e->header_cb(line, 1, len, e->header_data) != len) return 23;
                line = end + 1;
            }
        }
        if (e->write_cb) e->write_cb(body, 1, used - (size_t)(body - response), e->write_data);
        return 0;
    }

    for (unsigned i = 0; i < BODY_SIZE; i++)
        g_body[i] = (unsigned char)((i * 7) & 0xff);

    static const char headers[] =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: application/octet-stream\r\n"
        "Content-Length: 16384\r\n"
        "Connection: close\r\n"
        "\r\n";
    const char* p = headers;
    while (p && *p) {
        const char* nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p + 1) : strlen(p);
        if (e->header_cb)
            e->header_cb((char*)p, 1, n, e->header_data);
        if (!nl)
            break;
        p = nl + 1;
    }
    if (e->write_cb)
        e->write_cb((char*)g_body, 1, BODY_SIZE, e->write_data);
    e->code = 200;
    return 0;
}

int curl_easy_getinfo(void* easy, int info, ...) {
    struct fake_easy* e = (struct fake_easy*)easy;
    va_list ap;
    va_start(ap, info);
    if (info == CURLINFO_RESPONSE_CODE) {
        long* out = va_arg(ap, long*);
        if (out) *out = e->code;
    } else if (info == 0x10001f) { // CURLINFO_REDIRECT_URL
        char** out = va_arg(ap, char**);
        if (out) *out = *e->redirect ? e->redirect : NULL;
    } else if (info == 0x100001) { // CURLINFO_EFFECTIVE_URL
        char** out = va_arg(ap, char**);
        if (out) *out = e->url;
    }
    va_end(ap);
    return 0;
}
