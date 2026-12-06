#include "PiccoTlsMemory.h"

#ifdef CROSSPOINT_PICCO_TAILNET
#include <esp_heap_caps.h>
#include <esp_memory_utils.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstring>

namespace {
thread_local bool useHttpsPsram = false;
}

namespace piccoTlsMemory {
HttpsScope::HttpsScope(bool usePsram) : previous(useHttpsPsram) { useHttpsPsram = usePsram; }
HttpsScope::~HttpsScope() { useHttpsPsram = previous; }
}  // namespace piccoTlsMemory

extern "C" void* __real_esp_mbedtls_mem_calloc(size_t count, size_t size);
extern "C" void* __real_wolfSSL_Malloc(size_t size);
extern "C" void* __real_wolfSSL_Realloc(void* pointer, size_t size);

extern "C" void* __wrap_esp_mbedtls_mem_calloc(size_t count, size_t size) {
  // The pinned Arduino SDK uses 16 KiB records. Check this range and TailTiny's
  // DERP task name when updating either dependency.
  constexpr size_t TLS_CONTENT_BYTES = 16 * 1024;
  constexpr size_t RECORD_ALLOCATION_LIMIT = TLS_CONTENT_BYTES + 1024;
  if (count != 1 || size < TLS_CONTENT_BYTES || size >= RECORD_ALLOCATION_LIMIT ||
      std::strcmp(pcTaskGetName(nullptr), "ml_derp_tx") != 0) {
    return __real_esp_mbedtls_mem_calloc(count, size);
  }
  // mbedTLS owns the record and releases it through its normal free function.
  return heap_caps_calloc(count, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void* __wrap_wolfSSL_Malloc(size_t size) {
  if (!useHttpsPsram) return __real_wolfSSL_Malloc(size);
  return heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

extern "C" void* __wrap_wolfSSL_Realloc(void* pointer, size_t size) {
  if (!useHttpsPsram && (!pointer || !esp_ptr_external_ram(pointer))) {
    return __real_wolfSSL_Realloc(pointer, size);
  }
  return heap_caps_realloc(pointer, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}
#endif
