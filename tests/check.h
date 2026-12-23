#pragma once
#include <cstdio>
inline int g_failed = 0, g_ran = 0;
#define CHECK(x) \
    do { g_ran++; if (!(x)) { g_failed++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #x); } } while (0)
inline int report() { printf("%d checks, %d failed\n", g_ran, g_failed); return g_failed ? 1 : 0; }
