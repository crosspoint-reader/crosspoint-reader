#pragma once

#include <cstdint>

// Read-only copies of font indexes and shaping tables in internal flash, memory-mapped
// so the reader does not need a heap buffer for each table.
//
// On boards without PSRAM, the unused spiffs partition holds sector-aligned
// copies of the tables. A content hash identifies each one. The oldest idle
// copies are recycled first. Callers serialize mapping and release.
// Everything here is best-effort: acquire() returns nullptr whenever the
// partition is missing or too small, the blob is too large, or flash access
// fails, and the caller then decides whether the blob may stay in RAM.
namespace FlashBlobCache {

// Upper bound for one font index or shaping table.
constexpr uint32_t MAX_BLOB_BYTES = 128 * 1024;
constexpr uint32_t COPY_BYTES = 4096;  // Peak temporary heap needed on a miss.

// Allow one more attempt after the user refreshes the installed fonts. Thread safe.
void retryFailedCopies();

// Fills buf with `length` bytes of the blob starting at `offset`.
using Reader = bool (*)(void* ctx, uint32_t offset, uint8_t* buf, uint32_t length);

enum class Kind { Shaping, FontIndex };

// Maps the blob whose content hashes to `key` (FNV-1a | 1), copying it in
// through `read` first when flash does not already hold it.
const uint8_t* acquire(uint32_t key, uint32_t length, Reader read, void* ctx, Kind kind = Kind::Shaping);

// Release once per successful acquire(). The last user unmaps the table. Signature matches
// ComplexShaper::Blob::release.
void release(void* data);

// Whether acquire() could ever map this blob: the partition is usable, the
// blob fits the size limit and its copy has not failed. When true, a failed
// acquire() may succeed later (a copy buffer, a mapping being released).
bool canHold(uint32_t key, uint32_t length);

}  // namespace FlashBlobCache
