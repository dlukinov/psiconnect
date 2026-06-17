/* xalloc.h - gnulib stub for PsiConnect */
#pragma once
#include <cstdlib>
#include <cstring>
#include <stdexcept>

static inline void* xmalloc(std::size_t n)
{
    void* p = std::malloc(n);
    if (!p && n) throw std::bad_alloc();
    return p;
}

static inline void* xrealloc(void* p, std::size_t n)
{
    void* q = std::realloc(p, n);
    if (!q && n) throw std::bad_alloc();
    return q;
}

static inline char* xstrdup(const char* s)
{
    if (!s) return nullptr;
    char* d = static_cast<char*>(xmalloc(std::strlen(s) + 1));
    return std::strcpy(d, s);
}
