#pragma once

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <vector>

#include "FlashBlobCache.h"

// Fake NOR partition for FlashBlobCache's backend: erase sets bytes to 0xFF,
// writes can only clear bits, and map() hands out pointers into the array.
namespace fake {
constexpr uint32_t kSize = FAKE_FLASH_SIZE;
std::vector<uint8_t> flash(kSize, 0xFF);
int erases = 0;
int writes = 0;
uint32_t nextHandle = 1;
std::map<uint32_t, uint32_t> maps;  // handle -> offset

void reset() {
  std::fill(flash.begin(), flash.end(), 0xFF);
  erases = writes = 0;
  maps.clear();
}
}  // namespace fake

namespace FlashBlobCache::backend {
bool open(uint32_t* size) {
  *size = fake::kSize;
  return true;
}
bool read(const uint32_t offset, void* buf, const uint32_t length) {
  if (offset + length > fake::kSize) return false;
  std::memcpy(buf, fake::flash.data() + offset, length);
  return true;
}
bool erase(const uint32_t offset, const uint32_t length) {
  EXPECT_EQ(offset % 4096, 0u);
  EXPECT_EQ(length % 4096, 0u);
  if (offset + length > fake::kSize) return false;
  std::memset(fake::flash.data() + offset, 0xFF, length);
  fake::erases++;
  return true;
}
bool write(const uint32_t offset, const void* buf, const uint32_t length) {
  if (offset + length > fake::kSize) return false;
  const auto* src = static_cast<const uint8_t*>(buf);
  for (uint32_t i = 0; i < length; i++) fake::flash[offset + i] &= src[i];
  fake::writes++;
  return true;
}
const uint8_t* map(const uint32_t offset, const uint32_t length, uint32_t* handle) {
  if (offset + length > fake::kSize) return nullptr;
  *handle = fake::nextHandle++;
  fake::maps[*handle] = offset;
  return fake::flash.data() + offset;
}
void unmap(const uint32_t handle) { EXPECT_EQ(fake::maps.erase(handle), 1u); }
}  // namespace FlashBlobCache::backend
