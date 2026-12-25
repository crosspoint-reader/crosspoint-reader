#pragma once

#include "PdfFile.h"

namespace pdf {

// Bytes on demand. Streams live in page memory; close() releases what they hold elsewhere.
struct Stream {
  virtual size_t read(uint8_t* out, size_t bytes) = 0;  // fewer than asked only at the end
  virtual void close() {}

 protected:
  ~Stream() = default;
};

enum class Codec { None, Jpeg, Jbig2, Fax, Unsupported };

struct OpenedStream {
  Stream* data = nullptr;
  Codec codec = Codec::None;  // an image codec that is left for the caller to decode
  Value parameters;           // of that codec
};

// Opens a stream object with its filters applied.
OpenedStream openStream(Value stream);
// The same for data in memory. `filters` holds full or abbreviated names; predictors do not apply.
OpenedStream openMemory(const uint8_t* data, size_t bytes, const char* const* filters, size_t filterCount);

void readAll(Stream* stream, cpm::Vec<uint8_t>& out);
// Appends a whole stream object without image data to `out`.
void loadStream(Value stream, cpm::Vec<uint8_t>& out);

struct FaxOptions {
  int k = 0;
  int columns = 1728;
  int rows = 0;
  bool byteAligned = false;
  bool blackIs1 = false;
};
FaxOptions faxOptions(Value parameters);

}  // namespace pdf
