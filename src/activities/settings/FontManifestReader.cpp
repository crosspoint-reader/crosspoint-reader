#include "FontManifestReader.h"

#include <Logging.h>
#include <StreamingJsonParser.h>

int FontManifestReader::read() {
  char c;
  return readBytes(&c, 1) == 1 ? static_cast<unsigned char>(c) : -1;
}

int FontManifestReader::nextToken() {
  int c;
  do {
    c = read();
  } while (c == ' ' || c == '\t' || c == '\r' || c == '\n');
  return c;
}

DeserializationError FontManifestReader::locateFamilies() {
  if (!seek(0)) return DeserializationError::InvalidInput;
  struct Cursor {
    unsigned depth = 0;
    bool families = false;
  } cursor;
  JsonCallbacks cb{};
  cb.ctx = &cursor;
  cb.onObjectStart = cb.onArrayStart = [](void* p) { ++static_cast<Cursor*>(p)->depth; };
  cb.onObjectEnd = cb.onArrayEnd = [](void* p) { --static_cast<Cursor*>(p)->depth; };
  cb.onKey = [](void* p, const char* key, size_t length) {
    auto& c = *static_cast<Cursor*>(p);
    c.families = c.depth == 1 && length == 8 && memcmp(key, "families", 8) == 0;
  };
  auto parser = makeUniqueNoThrow<StreamingJsonParser>(cb);
  if (!parser) {
    LOG_ERR("FONT", "OOM: %zu byte JSON cursor", sizeof(StreamingJsonParser));
    return DeserializationError::NoMemory;
  }
  char c;
  while (readBytes(&c, 1) && !parser->hasError()) {
    parser->feed(&c, 1);
    if (cursor.families) {
      if (nextToken() != ':' || nextToken() != '[') return DeserializationError::InvalidInput;
      familiesOffset = position();
      return DeserializationError::Ok;
    }
  }
  return DeserializationError::InvalidInput;
}

DeserializationError FontManifestReader::nextFamily(JsonDocument& family, const JsonDocument& filter) {
  const bool first = position() == familiesOffset;
  int token = nextToken();
  if (token == ']') {
    family.clear();
    return DeserializationError::Ok;
  }
  if (!first) {
    if (token != ',') return DeserializationError::InvalidInput;
    token = nextToken();
  }
  if (token != '{' || !seek(position() - 1)) return DeserializationError::InvalidInput;
  return deserializeJson(family, *this, DeserializationOption::Filter(filter));
}
