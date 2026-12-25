#include "PdfFile.h"

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

// PDFio opens its file by name; these connect it to the book instead.
namespace {
uint32_t filePosition = 0;
constexpr int BOOK_FD = 3;
}  // namespace

extern "C" {
int open(const char*, int flags, ...) {
  if ((flags & O_ACCMODE) != O_RDONLY) return -1;
  filePosition = 0;
  return BOOK_FD;
}
int close(int) { return 0; }
off_t lseek(int, off_t offset, int whence) {
  const int64_t base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? filePosition : cpm::source().size;
  const int64_t target = base + offset;
  if (target < 0 || target > cpm::source().size) {
    errno = EINVAL;
    return -1;
  }
  filePosition = target;
  return target;
}
ssize_t read(int, void* out, size_t bytes) {
  const uint32_t left = cpm::source().size - filePosition;
  if (bytes > left) bytes = left;
  if (bytes) cpm::readSource(filePosition, out, bytes);
  filePosition += bytes;
  return bytes;
}
}

namespace pdf {

pdfio_file_t* file = nullptr;

namespace {

constexpr int MAX_REFERENCES = 8;
constexpr int MAX_PAGE_DEPTH = 32;
cpm::Vec<void*> pageBlocks;
bool locked = false;

bool onError(pdfio_file_t*, const char* message, void*) {
  if (strcasestr(message, "password") || strcasestr(message, "unlock") || strcasestr(message, "encryption")) {
    locked = true;
  }
  cpm::logf("PDF: %s", message);
  return !strncmp(message, "WARNING:", 8);
}

}  // namespace

Value::Value(_pdfio_value_t* value) : raw(value) {
  for (int i = 0; raw && raw->type == PDFIO_VALTYPE_INDIRECT; i++) {
    source = i < MAX_REFERENCES ? pdfioFileFindObj(file, raw->value.indirect.number) : nullptr;
    if (source && source->value.type == PDFIO_VALTYPE_NONE) _pdfioObjLoad(source);
    raw = source ? &source->value : nullptr;
  }
  if (raw && (raw->type == PDFIO_VALTYPE_NONE || raw->type == PDFIO_VALTYPE_NULL)) raw = nullptr;
}

Value::Value(pdfio_obj_t* object) : source(object) {
  if (object && object->value.type == PDFIO_VALTYPE_NONE) _pdfioObjLoad(object);
  if (object && object->value.type != PDFIO_VALTYPE_NONE) raw = &object->value;
}

Value Value::operator[](const char* key) const { return isDict() ? _pdfioDictGetValue(raw->value.dict, key) : nullptr; }

Value Value::at(size_t index) const { return index < size() ? &raw->value.array->values[index] : nullptr; }

size_t Value::size() const { return isArray() ? raw->value.array->num_values : 0; }

float Value::number(float fallback) const { return isNumber() ? static_cast<float>(raw->value.number) : fallback; }

int Value::integer(int fallback) const {
  if (!isNumber()) return fallback;
  const double value = raw->value.number;
  return value >= INT32_MIN && value <= INT32_MAX ? static_cast<int>(value) : fallback;
}

bool Value::boolean(bool fallback) const {
  return raw && raw->type == PDFIO_VALTYPE_BOOLEAN ? raw->value.boolean : fallback;
}

const char* Value::name() const { return raw && raw->type == PDFIO_VALTYPE_NAME ? raw->value.name : ""; }

bool Value::string(const char*& text, size_t& bytes) const {
  if (raw && raw->type == PDFIO_VALTYPE_STRING) {
    text = raw->value.string;
    bytes = strlen(text);
    return true;
  }
  if (raw && raw->type == PDFIO_VALTYPE_BINARY) {
    text = reinterpret_cast<const char*>(raw->value.binary.data);
    bytes = raw->value.binary.datalen;
    return true;
  }
  return false;
}

size_t Value::numbers(float* out, size_t count) const {
  const size_t used = size() < count ? size() : count;
  for (size_t i = 0; i < used; i++) out[i] = at(i).number();
  return size();
}

void openFile() {
  file = pdfioFileOpen("book", nullptr, nullptr, onError, nullptr);
  if (!file) cpm::fail(locked ? CPM_PROTECTED : CPM_DAMAGED, "could not open the PDF");
  if (!pdfioFileGetNumPages(file)) cpm::fail(CPM_DAMAGED, "the PDF has no pages");
}

Value page(uint32_t index) { return Value(pdfioFileGetPage(file, index)); }

Value inherited(Value node, const char* key) {
  for (int depth = 0; node && depth < MAX_PAGE_DEPTH; depth++) {
    if (const Value value = node[key]) return value;
    node = node["Parent"];
  }
  return {};
}

int pageNumber(Value target) {
  if (target.isNumber()) return target.integer(-1);  // some writers store the number itself
  for (size_t i = 0; target.object() && i < file->num_pages; i++) {
    if (file->pages[i] == target.object()) return i;
  }
  return -1;
}

void decodeText(Value value, cpm::Text& out) {
  const char* text;
  size_t bytes;
  if (!value.string(text, bytes)) return;
  const auto* data = reinterpret_cast<const uint8_t*>(text);
  if (bytes >= 2 && ((data[0] == 0xFE && data[1] == 0xFF) || (data[0] == 0xFF && data[1] == 0xFE))) {
    const int high = data[0] == 0xFE ? 0 : 1;
    uint32_t lead = 0;
    for (size_t i = 2; i + 1 < bytes; i += 2) {
      const uint32_t unit = data[i + high] << 8 | data[i + 1 - high];
      if (unit >= 0xD800 && unit < 0xDC00) {
        lead = unit;
      } else if (unit >= 0xDC00 && unit < 0xE000) {
        out.addUtf8(lead ? 0x10000 + ((lead - 0xD800) << 10) + (unit - 0xDC00) : 0xFFFD);
        lead = 0;
      } else if (unit) {
        out.addUtf8(unit);
      }
    }
    return;
  }
  // PDFio converts UTF-16 strings itself, so valid UTF-8 is taken as it is.
  cpm::Text checked;
  cpm::cleanUtf8(text, bytes, checked);
  const char replacement[] = "\xEF\xBF\xBD";
  if (!memmem(checked.data, checked.size, replacement, 3)) {
    out.append(checked.data, checked.size);
  } else {
    for (size_t i = 0; i < bytes; i++) out.addUtf8(data[i] < 0x20 ? ' ' : data[i]);
  }
  checked.release();
}

void* pageAlloc(size_t bytes) {
  void* block = calloc(1, bytes);
  if (!block) cpm::fail(CPM_NO_MEMORY, "page data");  // host builds only: the module's calloc never returns null
  pageBlocks.push(block);
  return block;
}

void releasePage() {
  for (void* block : pageBlocks) free(block);
  pageBlocks.clear();
}

}  // namespace pdf
