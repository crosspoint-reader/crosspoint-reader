#pragma once

#include <HalMemory.h>
#include <noto/HanCard.h>

#include "InkFont.h"

namespace inkFile {
struct Mapping {
  const uint8_t* data = nullptr;
  HalMemory::PsramBuffer memory;
  ~Mapping();
  bool open(HalFile& file, const freeink::noto::card::Entry& entry);
};

struct Ligatures {
  std::unique_ptr<EpdLigaturePair[]> pairs;
  unsigned count = 0;
  bool open(const freeink::inktype::Face& face);
};

struct Layout {
  freeink::noto::card::Entry tables;
  const char* path = nullptr;
  void configure(ComplexShaper& shaper, const char* name);
};

struct Collection;
}  // namespace inkFile

// All point sizes of a family share the indexes. The SD file is only held open during a read batch.
struct InkFont::File {
  static std::shared_ptr<File> open(const char* path);
  File();
  ~File();
  std::string path;
  uint32_t hash = 0;
  uint8_t cacheId = 0;
  inkFile::Mapping primary;
  freeink::inktype::CardFace faces[STYLES];
  uint32_t glyphs[STYLES] = {};
  inkFile::Layout layouts[STYLES];
  inkFile::Ligatures ligatures[STYLES];
  std::unique_ptr<inkFile::Collection> collection;
  bool damageReported = false;

  // In a collection, ordinary faces share the lower half of the 16-bit glyph numbers.
  // The upper half holds 21,531 sparse Han positions and 11,172 Hangul syllables.
  static constexpr unsigned REGIONAL = 0x8000;
  bool regional(unsigned index) const { return collection && index >= REGIONAL; }
  static freeink::inktype::Metrics regionMetrics(unsigned index, int pixels);
  unsigned region() const;
  int lookup(unsigned style, uint32_t cp) const;
  const freeink::inktype::CardFace& face(unsigned style, unsigned& local, uint32_t& start) const;
  bool place(unsigned style, unsigned index, uint32_t& at, unsigned& length) const;
  int drawRegion(HalFile& input, unsigned index, const uint8_t* bytes, unsigned length, int pixels,
                 freeink::inktype::Metrics& box, freeink::inktype::Workspace* bands, uint8_t* dest,
                 size_t capacity) const;
  bool hasScripts() const;
  bool shape(unsigned pixels, const char* text, std::string& out) const;
};
