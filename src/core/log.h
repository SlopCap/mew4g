#pragma once

#include "core/common.h"

enum LogLevel {
    LOG_TRACE = 0,
    LOG_DEBUG,
    LOG_INFO,
    LOG_WARN,
    LOG_ERROR,
    LOG_NONE
};

void log_set_level(LogLevel level);
LogLevel log_get_level(void);
void log_printf(LogLevel level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

#define LOG_TRACE(...) log_printf(LOG_TRACE, __VA_ARGS__)
#define LOG_DEBUG(...) log_printf(LOG_DEBUG, __VA_ARGS__)
#define LOG_INFO(...)  log_printf(LOG_INFO,  __VA_ARGS__)
#define LOG_WARN(...)  log_printf(LOG_WARN,  __VA_ARGS__)
#define LOG_ERROR(...) log_printf(LOG_ERROR, __VA_ARGS__)
