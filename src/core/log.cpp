#include "core/log.h"

#include <stdarg.h>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include "core/sync.h"

static LogLevel g_level = LOG_INFO;
static mew4g_mutex_t g_lock = MEW4G_MUTEX_INITIALIZER;

void log_set_level(LogLevel level) {
    g_level = level;
}

LogLevel log_get_level(void) {
    return g_level;
}

void log_printf(LogLevel level, const char* fmt, ...) {
    if (level < g_level || g_level == LOG_NONE)
        return;

    static const char* names[] = {"TRACE", "DEBUG", "INFO", "WARN", "ERROR"};

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);

    mew4g_mutex_lock(&g_lock);
    fprintf(stderr, "[%8ld.%03ld] %-5s ", (long)ts.tv_sec, ts.tv_nsec / 1000000,
            names[level < LOG_NONE ? level : LOG_ERROR]);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
    mew4g_mutex_unlock(&g_lock);
}
