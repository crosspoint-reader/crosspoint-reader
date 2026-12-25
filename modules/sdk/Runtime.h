#pragma once

#include <BookModuleAbi.h>
#include <stdlib.h>
#include <string.h>

#include <initializer_list>
#include <new>

// What a format implements. Null members report CPM_UNSUPPORTED.
struct CpmFormat {
  CpmStatus (*open)();
  CpmStatus (*describe)(const CpmBookSink& sink);
  CpmStatus (*readItem)(const char* href);
  CpmStatus (*pageCount)(uint32_t& count);
  CpmStatus (*pageInfo)(uint32_t page, CpmPageInfo& info);
  CpmStatus (*renderPage)(const CpmPageRequest& request);
};
extern const CpmFormat cpmFormat;

namespace cpm {

const CpmSource& source();
const CpmStore* store();

// Ends the current call with an error. malloc() failure and abort() do the same, so a module
// never sees a null allocation. Destructors do not run: hold nothing but memory.
[[noreturn]] void fail(CpmStatus status, const char* reason);

// Reads exactly `bytes` or fails the call.
void readSource(uint32_t offset, void* out, uint32_t bytes);

// Call this in loops that can run for long without reading the source: it ends the call when the firmware asks.
void poll();

// Output of readItem(). Buffered. When the reader wants no more, the rest is dropped and stopped() is true:
// leave early then, but release memory as usual, because the book stays open.
void put(const char* data, size_t bytes);
inline void put(const char* text) { put(text, strlen(text)); }
bool stopped();
void putEscaped(const char* text, size_t bytes);
void logf(const char* format, ...) __attribute__((format(printf, 1, 2)));

// Growable array of trivially copyable items. Memory is released at shutdown at the latest.
template <typename T>
struct Vec {
  T* data = nullptr;
  size_t size = 0;
  size_t capacity = 0;

  void reserve(size_t wanted) {
    if (wanted <= capacity) return;
    if (wanted > SIZE_MAX / sizeof(T)) abort();
    data = static_cast<T*>(realloc(data, wanted * sizeof(T)));
    capacity = wanted;
  }
  void push(const T& value) {
    if (size == capacity) {
      const T copy = value;  // `value` may live in the block being moved
      reserve(capacity ? capacity * 2 : 16);
      data[size++] = copy;
      return;
    }
    data[size++] = value;
  }
  void append(const T* items, size_t count) {
    if (count > capacity - size) reserve(size + count > capacity * 2 ? size + count : capacity * 2);
    if (count) memcpy(data + size, items, count * sizeof(T));
    size += count;
  }
  void clear() { size = 0; }
  void release() {
    free(data);
    data = nullptr;
    size = capacity = 0;
  }
  T& operator[](size_t i) { return data[i]; }
  const T& operator[](size_t i) const { return data[i]; }
  T& back() { return data[size - 1]; }
  T* begin() { return data; }
  T* end() { return data + size; }
  const T* begin() const { return data; }
  const T* end() const { return data + size; }
};

struct Text : Vec<char> {
  void add(const char* text) { append(text, strlen(text)); }
  void add(char c) { push(c); }
  void addNumber(uint32_t value);
  void addUtf8(uint32_t codepoint);  // U+FFFD for anything XML does not allow
  const char* str() {
    push('\0');
    --size;
    return data;
  }
};

// Never null. Owned by the module like any other block.
template <typename T>
T* create() {
  return new (malloc(sizeof(T))) T();
}

char* copyText(const char* text, size_t bytes);

// Appends valid UTF-8 without its byte order mark and replaces the rest: the firmware's XML parser
// stops at the first bad byte.
void cleanUtf8(const char* text, size_t bytes, Text& out);

}  // namespace cpm
