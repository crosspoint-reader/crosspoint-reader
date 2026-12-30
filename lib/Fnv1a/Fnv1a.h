#pragma once

#include <cstddef>
#include <cstdint>

// FNV-1a. Font ids, the library index and the shaping blob's content key
// (lib/EpdFont/scripts/shaping_blob.py) depend on the exact values, so the
// constants must not change.
namespace fnv1a {

constexpr uint32_t OFFSET_BASIS = 2166136261u;
constexpr uint32_t PRIME = 16777619u;
constexpr uint64_t OFFSET_BASIS_64 = 14695981039346656037ull;
constexpr uint64_t PRIME_64 = 1099511628211ull;

// Hashes `length` bytes; pass a previous result as `seed` to continue it.
inline uint32_t hash(const void* data, const size_t length, const uint32_t seed = OFFSET_BASIS) {
  uint32_t h = seed;
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < length; i++) {
    h ^= bytes[i];
    h *= PRIME;
  }
  return h;
}

// One shared copy: the 64-bit multiply is large on 32-bit CPUs.
__attribute__((noinline)) inline uint64_t hash64(const void* data, const size_t length) {
  uint64_t h = OFFSET_BASIS_64;
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < length; i++) {
    h ^= bytes[i];
    h *= PRIME_64;
  }
  return h;
}

}  // namespace fnv1a
