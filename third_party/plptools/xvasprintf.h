/* xvasprintf.h - gnulib stub for PsiConnect */
#pragma once
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>

static inline char* xvasprintf(const char* fmt, va_list args)
{
    va_list args2;
    va_copy(args2, args);
    int len = std::vsnprintf(nullptr, 0, fmt, args2);
    va_end(args2);
    if (len < 0) return nullptr;
    char* buf = static_cast<char*>(std::malloc(len + 1));
    if (!buf) throw std::bad_alloc();
    std::vsnprintf(buf, len + 1, fmt, args);
    return buf;
}

static inline char* xasprintf(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char* result = xvasprintf(fmt, ap);
    va_end(ap);
    return result;
}
