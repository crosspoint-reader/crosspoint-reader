#pragma once

#include <Runtime.h>

extern "C" {
#include <pdfio-private.h>
#include <pdfio.h>
}

namespace pdf {

// A PDF value with references followed. Every accessor accepts a missing value.
class Value {
 public:
  Value() = default;
  Value(_pdfio_value_t* value);  // NOLINT(google-explicit-constructor)
  explicit Value(pdfio_obj_t* object);

  explicit operator bool() const { return raw != nullptr; }
  bool operator==(const Value& other) const { return raw == other.raw; }
  pdfio_obj_t* object() const { return source; }  // set for a value that is an object of its own

  Value operator[](const char* key) const;  // dictionary, or the dictionary of a stream
  Value at(size_t index) const;             // array
  size_t size() const;                      // array length, 0 for anything else
  bool isDict() const { return raw && raw->type == PDFIO_VALTYPE_DICT; }
  bool isArray() const { return raw && raw->type == PDFIO_VALTYPE_ARRAY; }
  bool isStream() const { return source && isDict() && source->stream_offset; }
  bool isNumber() const { return raw && raw->type == PDFIO_VALTYPE_NUMBER; }

  float number(float fallback = 0) const;
  int integer(int fallback = 0) const;
  bool boolean(bool fallback = false) const;
  const char* name() const;  // "" when it is not a name
  bool isName(const char* expected) const { return !strcmp(name(), expected); }
  bool string(const char*& text, size_t& bytes) const;  // text or hexadecimal string
  pdfio_dict_t* dict() const { return isDict() ? raw->value.dict : nullptr; }
  // Up to `count` numbers of an array; returns how many there are.
  size_t numbers(float* out, size_t count) const;

 private:
  _pdfio_value_t* raw = nullptr;
  pdfio_obj_t* source = nullptr;
};

extern pdfio_file_t* file;
void openFile();
Value page(uint32_t index);
Value inherited(Value page, const char* key);  // looks in the parents of a page too
int pageNumber(Value page);                    // -1 if it is not a page

// Text strings are UTF-16 or PDFDocEncoding.
void decodeText(Value value, cpm::Text& out);

// Memory that lives until the current page is finished.
void* pageAlloc(size_t bytes);  // zeroed
void releasePage();
template <typename T>
T* pageNew() {
  return new (pageAlloc(sizeof(T))) T();
}

}  // namespace pdf
