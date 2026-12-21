#pragma once

#include <cstddef>

#define WOLFSSL_SUCCESS 1

using wolfSSL_Malloc_cb = void* (*)(size_t);
using wolfSSL_Free_cb = void (*)(void*);
using wolfSSL_Realloc_cb = void* (*)(void*, size_t);

// What wolfSSL was handed, for the tests to call as wolfSSL would.
inline int testWolfInitCalls = 0;
inline wolfSSL_Malloc_cb testWolfMalloc = nullptr;
inline wolfSSL_Free_cb testWolfFree = nullptr;
inline wolfSSL_Realloc_cb testWolfRealloc = nullptr;

inline int wolfSSL_Init() {
  ++testWolfInitCalls;
  return WOLFSSL_SUCCESS;
}
inline int wolfSSL_SetAllocators(wolfSSL_Malloc_cb m, wolfSSL_Free_cb f, wolfSSL_Realloc_cb r) {
  testWolfMalloc = m;
  testWolfFree = f;
  testWolfRealloc = r;
  return 0;
}
