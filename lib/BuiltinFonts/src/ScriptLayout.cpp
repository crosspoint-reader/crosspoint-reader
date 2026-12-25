#include "ScriptLayout.h"

#include <ComplexShaper.h>
#include <FlashBlobCache.h>
#include <FontAlloc.h>
#include <IndicScripts.h>
#include <Logging.h>
#include <Memory.h>
#include <uzlib.h>

#include <algorithm>
#include <iterator>

#include "MarkLayout.h"
#include "noto/Config.h"
#if FREEINK_NOTO_INDIC
#include "noto/LayoutData.h"
#endif

namespace scriptLayout {
#if FREEINK_NOTO_INDIC
namespace {
using namespace freeink::noto::layout;

constexpr uint32_t BLOCK_BYTES = 4096;

struct Source {
  unsigned group;
  std::unique_ptr<uzlib_uncomp> decoder;
};

// Layout tables are stored as separately compressed 4 KB blocks.
bool read(void* context, const uint32_t offset, uint8_t* out, const uint32_t length) {
  auto& source = *static_cast<Source*>(context);
  const uint32_t size = bundles[source.group].size;
  if (offset % BLOCK_BYTES || offset >= size || length != std::min(size - offset, BLOCK_BYTES)) return false;
  auto& d = *source.decoder;
  const uint8_t* data = source.group ? data1 : data0;
  const uint16_t* offsets = source.group ? offsets1 : offsets0;
  const unsigned block = offset / BLOCK_BYTES;
  uzlib_uncompress_init(&d, nullptr, 0);
  d.source = data + offsets[block];
  d.source_limit = data + offsets[block + 1];
  d.dest_start = d.dest = out;
  d.dest_limit = out + length;
  const int result = uzlib_uncompress(&d);
  return (result == TINF_OK || result == TINF_DONE) && d.dest == d.dest_limit;
}

// One group of layout tables, shared by the scripts in it. Boards without PSRAM map it from the
// flash cache partition. Others unpack it into PSRAM.
struct Mapping {
  const uint8_t* data = nullptr;
  unsigned users = 0;
  bool heap = false;
};
Mapping mappings[std::size(bundles)];  // Only touched under ComplexShaper's lock

bool map(const unsigned group) {
  auto& mapping = mappings[group];
  if (mapping.data) return true;
  const auto& bundle = bundles[group];
  // Allocated first: a copy to flash that fails halfway is not tried again.
  Source source{group, makeUniqueNoThrow<uzlib_uncomp>()};
  if (!source.decoder) return false;
  mapping.data = FlashBlobCache::acquire(bundle.key, bundle.size, read, &source);
  mapping.heap = false;
#if defined(BOARD_HAS_PSRAM) || defined(SIMULATOR)
  if (!mapping.data) {
    auto* memory = static_cast<uint8_t*>(fiFontMalloc(bundle.size));
    bool ok = memory != nullptr;
    for (uint32_t at = 0; ok && at < bundle.size; at += BLOCK_BYTES) {
      ok = read(&source, at, memory + at, std::min(bundle.size - at, BLOCK_BYTES));
    }
    if (ok) {
      mapping.data = memory;
      mapping.heap = true;
    } else {
      fiFontFree(memory);
    }
  }
#endif
  if (!mapping.data) LOG_ERR("IND", "Layout tables unavailable");
  return mapping.data != nullptr;
}

void release(void* data) {
  for (const auto& face : faces) {
    auto& mapping = mappings[face.group];
    if (!mapping.data || mapping.data + face.pos != data) continue;
    if (--mapping.users) return;
    if (mapping.heap) {
      fiFontFree(const_cast<uint8_t*>(mapping.data));
    } else {
      FlashBlobCache::release(const_cast<uint8_t*>(mapping.data));
    }
    mapping.data = nullptr;
    return;
  }
}

bool load(void* context, ComplexShaper::Blob* out) {
  const auto& face = *static_cast<const Face*>(context);
  if (!map(face.group)) {
    ComplexShaper::noteSourceUnavailable();
    return false;
  }
  ++mappings[face.group].users;
  *out = {mappings[face.group].data + face.pos, face.size, release};
  return true;
}

// The last glyph of two scripts was added after the others were numbered.
GlyphRange glyphs(const unsigned script) {
  const auto& face = faces[script];
  if (script == 6 || script == 7) return {face.base, face.count - 1, 5069 + script - 6};
  return {face.base};
}

bool shapeComplex(const unsigned pixels, const char* text, std::string& out) {
  return ComplexShaper::shapeGroup(pixels * 64, text, out, [](unsigned script, ComplexShaper& shaper) {
    if (!shaper.hasSource()) shaper.setBlobSource(load, const_cast<Face*>(&faces[script]), faces[script].key);
    return glyphs(script);
  });
}
}  // namespace
#else
namespace {
// Installed fonts shape these scripts themselves.
bool shapeComplex(unsigned, const char*, std::string&) { return false; }
}  // namespace
#endif

bool shape(const unsigned pixels, const char* text, std::string& out) {
  if (!markLayout::contains(text)) return shapeComplex(pixels, text, out);
  std::string mixed;
  const bool shaped = indic::containsIndic(text) && shapeComplex(pixels, text, mixed);
  markLayout::rewrite(pixels, shaped ? mixed.c_str() : text, out);
  return true;
}
}  // namespace scriptLayout
