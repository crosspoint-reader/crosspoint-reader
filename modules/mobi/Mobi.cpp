// MOBI 6 and KF8 (AZW3) to XHTML. The text is decompressed one record at a time when a chapter is asked for.

#include <ctype.h>
#include <stdio.h>

#include "Html.h"
#include "MobiFile.h"
#include "MobiIndex.h"

using cpm::Text;
using cpm::Vec;
using mobi::NONE;

namespace {

constexpr uint32_t INDEX_MAGIC = 0x314D4F42;  // change it with the layout
constexpr uint32_t MAX_CHAPTER_BYTES = 128 * 1024;
constexpr uint32_t MAX_TOC_DEPTH = 8;
constexpr char XML_HEADER[] = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<html><head><title></title></head><body>\n";

// A chapter. In KF8, [start, end) is the skeleton and its fragments follow it in the text.
struct Item {
  uint32_t start;
  uint32_t end;
  uint32_t firstFragment;
  uint32_t fragmentCount;
};

struct Fragment {
  uint32_t insertAt;  // position in the assembled text
  uint32_t start;     // position in the stored text
  uint32_t length;
};

struct TocEntry {
  uint32_t title;     // offset in `strings`
  uint32_t position;  // MOBI 6: text position. KF8: fragment number
  uint32_t offset;    // KF8: offset in the fragment
  uint32_t level;
};

struct Flow {
  uint32_t start;
  uint32_t end;
};

struct StoredIndex {
  uint32_t magic;
  uint32_t sourceSize;
  uint32_t counts[7];
};

Vec<Item> items;
Vec<Fragment> fragments;
Vec<uint32_t> anchors;  // MOBI 6: every position that something links to, sorted
Vec<TocEntry> toc;
Vec<Flow> flows;  // KF8: the text first, then style sheets and drawings
Text strings;

bool isKf8() { return mobi::header.version == 8; }

template <typename Use>
void eachPart(Use&& use) {
  use(mobi::textOffsets, 0);
  use(items, 1);
  use(fragments, 2);
  use(anchors, 3);
  use(toc, 4);
  use(flows, 5);
  use(strings, 6);
}

bool loadIndex() {
  const CpmStore* store = cpm::store();
  StoredIndex stored;
  if (!store || store->load(store->ctx, 0, &stored, sizeof(stored)) != sizeof(stored)) return false;
  if (stored.magic != INDEX_MAGIC || stored.sourceSize != cpm::source().size) return false;
  for (const uint32_t count : stored.counts) {
    if (count > 1u << 22) return false;
  }
  uint32_t offset = sizeof(stored);
  bool complete = true;
  eachPart([&](auto& part, int which) {
    const uint32_t bytes = stored.counts[which] * sizeof(*part.data);
    part.reserve(stored.counts[which] + 1);
    part.size = stored.counts[which];
    complete = complete && store->load(store->ctx, offset, part.data, bytes) == bytes;
    offset += bytes;
  });
  if (complete && items.size && mobi::textOffsets.size == mobi::header.textRecords + 1) return true;
  eachPart([](auto& part, int) { part.clear(); });
  return false;
}

void saveIndex() {
  const CpmStore* store = cpm::store();
  if (!store) return;
  StoredIndex stored{};
  stored.magic = INDEX_MAGIC;
  stored.sourceSize = cpm::source().size;
  eachPart([&](auto& part, int which) { stored.counts[which] = part.size; });
  Vec<char> data;
  data.append(reinterpret_cast<const char*>(&stored), sizeof(stored));
  eachPart(
      [&](auto& part, int) { data.append(reinterpret_cast<const char*>(part.data), part.size * sizeof(*part.data)); });
  if (!store->save(store->ctx, data.data, data.size)) cpm::logf("Could not store the MOBI index");
  data.release();
}

uint32_t attributeNumber(const html::Tag& tag, const char* name) {
  const html::Attribute* value = tag.find(name);
  if (!value || !value->valueLength || !isdigit(static_cast<unsigned char>(*value->value))) return NONE;
  uint32_t number = 0;
  for (uint32_t i = 0; i < value->valueLength && isdigit(static_cast<unsigned char>(value->value[i])); i++) {
    number = number * 10 + (value->value[i] - '0');
  }
  return number;
}

// Plain text of some HTML, with white space collapsed. Returns an offset in `strings`.
uint32_t addPlainText(const char* at, const char* end) {
  auto* tag = cpm::create<html::Tag>();
  Text text;
  while (at < end) {
    const auto* open = static_cast<const char*>(memchr(at, '<', end - at));
    html::decode(at, (open ? open : end) - at, mobi::header.encoding, text);
    if (!open) break;
    const char* next = html::parseTag(open, end, *tag);
    at = next ? next : open + 1;
    text.add(' ');
  }
  const uint32_t start = strings.size;
  for (const char c : text) {
    if (!isspace(static_cast<unsigned char>(c))) {
      strings.add(c);
    } else if (strings.size > start && strings.back() != ' ') {
      strings.add(' ');
    }
  }
  if (strings.size > start && strings.back() == ' ') --strings.size;
  strings.add('\0');
  free(tag);
  text.release();
  return start;
}

// The navigation table lists all entries of a level before the next level, with links to the children.
struct NavigationEntry {
  TocEntry entry;
  uint32_t firstChild;
  uint32_t lastChild;
};
Vec<NavigationEntry> navigation;

void addNavigation(uint32_t index, uint32_t level) {
  if (index >= navigation.size || level > MAX_TOC_DEPTH || toc.size > navigation.size) return;
  navigation[index].entry.level = level;
  toc.push(navigation[index].entry);
  const uint32_t first = navigation[index].firstChild;
  const uint32_t last = navigation[index].lastChild;
  if (first == NONE || last == NONE || first <= index) return;
  for (uint32_t child = first; child <= last && child < navigation.size; child++) addNavigation(child, level + 1);
}

void readNavigation() {
  mobi::readIndex(mobi::header.navigation, [](const mobi::IndexEntry& entry) {
    NavigationEntry item{};
    item.entry.title = strings.size;
    if (entry.value(3) != NONE) mobi::readIndexString(mobi::header.navigation, entry.value(3), strings);
    strings.add('\0');
    item.entry.position = isKf8() ? entry.value(6, 0) : entry.value(1);
    item.entry.offset = isKf8() ? entry.value(6, 1) : 0;
    item.entry.level = entry.value(4) == NONE ? 0 : entry.value(4);
    item.firstChild = entry.value(22);
    item.lastChild = entry.value(23);
    navigation.push(item);
  });
  for (uint32_t i = 0; i < navigation.size; i++) {
    if (navigation[i].entry.level == 0) addNavigation(i, 1);
  }
  navigation.release();
}

// Links on the book's own contents page.
void readContentsPage(const char* begin, const char* end) {
  auto* tag = cpm::create<html::Tag>();
  for (const char* at = begin; at < end;) {
    const auto* open = static_cast<const char*>(memchr(at, '<', end - at));
    const char* next = open ? html::parseTag(open, end, *tag) : nullptr;
    if (!open) break;
    at = next ? next : open + 1;
    if (!next || tag->closing) continue;
    if (tag->is("mbp:pagebreak") && toc.size) break;
    if (!tag->is("a")) continue;
    const uint32_t position = attributeNumber(*tag, "filepos");
    const auto* close = static_cast<const char*>(memmem(at, end - at, "</a", 3));
    if (position == NONE || !close) continue;
    const uint32_t title = addPlainText(at, close);
    if (strings[title]) toc.push({title, position, 0, 1});
    at = close;
  }
  free(tag);
}

int comparePositions(const void* a, const void* b) {
  const uint32_t left = *static_cast<const uint32_t*>(a);
  const uint32_t right = *static_cast<const uint32_t*>(b);
  return left < right ? -1 : left > right;
}

// Finds chapters, link targets and the table of contents in one pass over the text.
void indexMobi6() {
  Text text;
  mobi::readText(0, mobi::textSize(), text);
  const char* begin = text.begin();
  const char* end = text.end();
  auto* tag = cpm::create<html::Tag>();
  Vec<TocEntry> headings;
  uint32_t contentsPage = NONE;
  uint32_t start = 0;
  bool hasContent = false;
  const auto cut = [&](uint32_t position) {
    if (!hasContent) return;
    items.push({start, position, 0, 0});
    start = position;
    hasContent = false;
  };
  for (const char* at = begin; at < end;) {
    const auto* open = static_cast<const char*>(memchr(at, '<', end - at));
    for (const char* c = at; !hasContent && c < (open ? open : end); ++c) {
      hasContent = !isspace(static_cast<unsigned char>(*c));
    }
    if (!open) break;
    const char* next = html::parseTag(open, end, *tag);
    at = next ? next : open + 1;
    if (!next || tag->closing) continue;
    const uint32_t position = open - begin;
    const bool heading =
        tag->nameLength == 2 && (*tag->name == 'h' || *tag->name == 'H') && tag->name[1] >= '1' && tag->name[1] <= '3';
    if (tag->is("mbp:pagebreak")) {
      cut(position);
    } else if (tag->is("img")) {
      hasContent = true;
    } else if (tag->is("a")) {
      const uint32_t target = attributeNumber(*tag, "filepos");
      if (target != NONE) anchors.push(target);
    } else if (tag->is("reference")) {
      const html::Attribute* type = tag->find("type");
      if (type && type->valueLength == 3 && !strncasecmp(type->value, "toc", 3)) {
        contentsPage = attributeNumber(*tag, "filepos");
      }
    } else if (heading || tag->is("p") || tag->is("div")) {
      if (position - start > MAX_CHAPTER_BYTES) cut(position);
      if (heading) {
        const char closing[] = {'<', '/', *tag->name, tag->name[1]};
        const auto* close = static_cast<const char*>(memmem(at, end - at, closing, sizeof(closing)));
        const uint32_t title = close ? addPlainText(at, close) : 0;
        if (close && strings[title]) headings.push({title, position, 0, static_cast<uint32_t>(tag->name[1] - '0')});
      }
    }
  }
  cut(text.size);
  if (!items.size) cpm::fail(CPM_DAMAGED, "the book has no text");
  items.back().end = text.size;

  readNavigation();
  if (toc.size < 2 && contentsPage < text.size) {
    toc.clear();
    readContentsPage(begin + contentsPage, end);
  }
  if (toc.size < 2 && headings.size > toc.size) {
    toc.clear();
    toc.append(headings.data, headings.size);
  }
  for (const TocEntry& entry : toc) {
    if (entry.position != NONE) anchors.push(entry.position);
  }
  if (anchors.size) qsort(anchors.data, anchors.size, sizeof(uint32_t), comparePositions);
  size_t kept = 0;
  for (const uint32_t anchor : anchors) {
    if (anchor < text.size && (!kept || anchors[kept - 1] != anchor)) anchors[kept++] = anchor;
  }
  anchors.size = kept;
  headings.release();
  free(tag);
  text.release();
}

void indexKf8() {
  if (mobi::header.flowTable != NONE && mobi::header.firstRecord + mobi::header.flowTable < mobi::recordCount()) {
    Vec<uint8_t> table;
    mobi::readRecord(mobi::header.firstRecord + mobi::header.flowTable, table);
    if (table.size >= 12 && !memcmp(table.data, "FDST", 4)) {
      const uint32_t count = mobi::be32(&table[8]);
      for (uint32_t i = 0; i < count && 12 + (i + 1) * 8 <= table.size; i++) {
        const uint32_t start = mobi::be32(&table[12 + i * 8]);
        const uint32_t end = mobi::be32(&table[16 + i * 8]);
        flows.push({start, end < start ? start : end});
      }
    }
    table.release();
  }
  if (!flows.size) flows.push({0, mobi::textSize()});

  mobi::readIndex(mobi::header.skeletons, [](const mobi::IndexEntry& entry) {
    const uint32_t start = entry.value(6, 0);
    const uint32_t length = entry.value(6, 1);
    const uint32_t count = entry.value(1);
    if (start == NONE || length == NONE || length > mobi::textSize()) cpm::fail(CPM_DAMAGED, "bad skeleton table");
    items.push({start, start + length, 0, count == NONE ? 0 : count});
  });
  mobi::readIndex(mobi::header.fragments, [](const mobi::IndexEntry& entry) {
    const uint32_t length = entry.value(6, 1);
    if (length == NONE || length > mobi::textSize()) cpm::fail(CPM_DAMAGED, "bad fragment table");
    fragments.push({static_cast<uint32_t>(strtoul(entry.name, nullptr, 10)), 0, length});
  });
  uint32_t next = 0;
  for (Item& item : items) {
    item.firstFragment = next;
    if (item.fragmentCount > fragments.size - next) item.fragmentCount = fragments.size - next;
    uint32_t start = item.end;
    for (; next < item.firstFragment + item.fragmentCount; next++) {
      fragments[next].start = start;
      start += fragments[next].length;
    }
  }
  if (!items.size) items.push({flows[0].start, flows[0].end, 0, 0});
  readNavigation();
}

void itemName(char (&name)[24], uint32_t index) { snprintf(name, sizeof(name), "part%u.xhtml", unsigned(index)); }

// "part3.xhtml" and an anchor in it, or nothing if the target does not exist.
void resolve(uint32_t position, uint32_t offset, Text& href, Text& anchor) {
  uint32_t index = NONE;
  if (isKf8()) {
    for (uint32_t i = 0; i < items.size && position < fragments.size; i++) {
      if (position - items[i].firstFragment < items[i].fragmentCount) index = i;
    }
    if (index == NONE) return;
    // The link points at an element; its id is the anchor.
    const Fragment& fragment = fragments[position];
    if (offset < fragment.length) {
      const uint32_t left = fragment.length - offset;
      Text text;
      mobi::readText(fragment.start + offset, fragment.start + offset + (left < 512 ? left : 512), text);
      auto* tag = cpm::create<html::Tag>();
      if (text.size && text[0] == '<' && html::parseTag(text.begin(), text.end(), *tag)) {
        const html::Attribute* id = tag->find("id");
        if (!id) id = tag->find("name");
        if (id) anchor.append(id->value, id->valueLength);
      }
      free(tag);
      text.release();
    }
  } else {
    for (uint32_t i = 0; i < items.size; i++) {
      if (position >= items[i].start && position < items[i].end) index = i;
    }
    if (index == NONE) return;
    if (position > items[index].start) {
      anchor.add('p');
      anchor.addNumber(position);
    }
  }
  char name[24];
  itemName(name, index);
  href.add(name);
}

uint32_t base32(const char*& at, const char* end) {
  uint32_t value = 0;
  for (; at < end; ++at) {
    const char c = static_cast<char>(toupper(static_cast<unsigned char>(*at)));
    if (c >= '0' && c <= '9') {
      value = value * 32 + (c - '0');
    } else if (c >= 'A' && c <= 'V') {
      value = value * 32 + (c - 'A' + 10);
    } else {
      break;
    }
  }
  return value;
}

bool skipPrefix(const char*& at, const char* end, const char* prefix) {
  const size_t length = strlen(prefix);
  if (static_cast<size_t>(end - at) < length || strncasecmp(at, prefix, length)) return false;
  at += length;
  return true;
}

void writeLink(const html::Tag& tag, Text& out) {
  uint32_t position = attributeNumber(tag, "filepos");
  uint32_t offset = 0;
  if (position == NONE) {
    const html::Attribute* href = tag.find("href");
    if (!href) return;
    const char* at = href->value;
    const char* end = at + href->valueLength;
    if (!skipPrefix(at, end, "kindle:pos:fid:")) {
      if (!skipPrefix(at, end, "kindle:")) html::decode(href->value, href->valueLength, mobi::header.encoding, out);
      return;
    }
    position = base32(at, end);
    if (skipPrefix(at, end, ":off:")) offset = base32(at, end);
  }
  Text anchor;
  resolve(position, offset, out, anchor);
  if (out.size && anchor.size) {
    out.add('#');
    out.append(anchor.data, anchor.size);
  }
  anchor.release();
}

// The image file type, or null for a record that is not an image the firmware can draw.
const char* imageExtension(uint32_t image) {
  if (mobi::firstImage == NONE || image > 0xFFFF) return nullptr;
  const uint32_t record = mobi::firstImage + image;
  uint8_t data[4];
  if (mobi::recordSize(record) < sizeof(data)) return nullptr;
  mobi::readRecordStart(record, data, sizeof(data));
  if (data[0] == 0xFF && data[1] == 0xD8) return "jpg";
  if (!memcmp(data, "\x89PNG", 4)) return "png";
  if (!memcmp(data, "GIF8", 4)) return "gif";
  if (!memcmp(data, "BM", 2)) return "bmp";
  return nullptr;
}

void imageName(uint32_t image, Text& out) {
  const char* extension = imageExtension(image);
  if (!extension) return;
  out.add("image");
  out.addNumber(image);
  out.add('.');
  out.add(extension);
}

void writeImageName(const html::Tag& tag, Text& out) {
  uint32_t number = attributeNumber(tag, "recindex");
  for (const char* name : {"src", "xlink:href", "href"}) {
    const html::Attribute* source = tag.find(name);
    if (number != NONE || !source) continue;
    const char* at = source->value;
    const char* end = at + source->valueLength;
    if (skipPrefix(at, end, "kindle:embed:")) number = base32(at, end);
  }
  if (number != NONE && number > 0) imageName(number - 1, out);
}

CpmStatus open() {
  mobi::openFile();
  if (loadIndex()) return CPM_OK;
  mobi::measureText();
  if (isKf8()) {
    indexKf8();
  } else {
    indexMobi6();
  }
  saveIndex();
  return CPM_OK;
}

CpmStatus describe(const CpmBookSink& sink) {
  const char* title = mobi::title.size ? mobi::title.str() : cpm::source().title;
  sink.metadata(sink.ctx, CPM_TITLE, title);
  if (mobi::author.size) sink.metadata(sink.ctx, CPM_AUTHOR, mobi::author.str());
  if (mobi::language.size) sink.metadata(sink.ctx, CPM_LANGUAGE, mobi::language.str());
  Text name;
  if (mobi::coverImage != NONE) imageName(mobi::coverImage, name);
  if (name.size) sink.metadata(sink.ctx, CPM_COVER_HREF, name.str());
  for (uint32_t i = 1; i < flows.size; i++) {
    name.clear();
    mobi::readText(flows[i].start, flows[i].end < flows[i].start + 64 ? flows[i].end : flows[i].start + 64, name);
    size_t first = 0;
    while (first < name.size && isspace(static_cast<unsigned char>(name[first]))) ++first;
    if (first == name.size || name[first] == '<') continue;  // a drawing
    name.clear();
    name.add("flow");
    name.addNumber(i);
    name.add(".css");
    sink.metadata(sink.ctx, CPM_STYLESHEET_HREF, name.str());
  }
  for (uint32_t i = 0; i < items.size; i++) {
    char item[24];
    itemName(item, i);
    uint32_t bytes = items[i].end - items[i].start;
    for (uint32_t f = 0; f < items[i].fragmentCount; f++) bytes += fragments[items[i].firstFragment + f].length;
    sink.spine(sink.ctx, item, bytes);
  }
  bool listed = false;
  Text anchor;
  for (const TocEntry& entry : toc) {
    name.clear();
    anchor.clear();
    if (entry.position != NONE) resolve(entry.position, entry.offset, name, anchor);
    if (!name.size || !strings[entry.title]) continue;
    sink.toc(sink.ctx, &strings[entry.title], name.str(), anchor.str(), entry.level);
    listed = true;
  }
  if (!listed) sink.toc(sink.ctx, title, "part0.xhtml", "", 1);
  name.release();
  anchor.release();
  return CPM_OK;
}

// Puts the fragments of a KF8 chapter into its skeleton.
void assemble(const Item& item, Text& out) {
  mobi::readText(item.start, item.end, out);
  Text piece;
  for (uint32_t i = 0; i < item.fragmentCount; i++) {
    const Fragment& fragment = fragments[item.firstFragment + i];
    piece.clear();
    mobi::readText(fragment.start, fragment.start + fragment.length, piece);
    size_t at = fragment.insertAt - item.start;
    if (fragment.insertAt < item.start || at > out.size) at = out.size;
    out.reserve(out.size + piece.size + 1);
    memmove(out.data + at + piece.size, out.data + at, out.size - at);
    if (piece.size) memcpy(out.data + at, piece.data, piece.size);
    out.size += piece.size;
  }
  piece.release();
}

CpmStatus readItem(const char* href) {
  unsigned index;
  if (sscanf(href, "image%u.", &index) == 1) {
    if (!imageExtension(index)) return CPM_NOT_FOUND;
    uint32_t at, end;
    mobi::recordRange(mobi::firstImage + index, at, end);
    char part[2048];
    while (at < end && !cpm::stopped()) {
      const uint32_t bytes = end - at < sizeof(part) ? end - at : sizeof(part);
      cpm::readSource(at, part, bytes);
      cpm::put(part, bytes);
      at += bytes;
    }
    return CPM_OK;
  }
  Text text;
  if (sscanf(href, "flow%u.css", &index) == 1) {
    if (index >= flows.size) return CPM_NOT_FOUND;
    mobi::readText(flows[index].start, flows[index].end, text);
    cpm::put(text.data, text.size);
    text.release();
    return CPM_OK;
  }
  if (sscanf(href, "part%u.xhtml", &index) != 1 || index >= items.size) return CPM_NOT_FOUND;
  const Item& item = items[index];
  html::Options options{};
  options.encoding = mobi::header.encoding;
  options.link = writeLink;
  options.image = writeImageName;
  if (isKf8()) {
    assemble(item, text);
  } else {
    mobi::readText(item.start, item.end, text);
    options.position = item.start;
    const uint32_t* at = anchors.begin();
    while (at < anchors.end() && *at <= item.start) ++at;
    options.anchors = at;
    while (at < anchors.end() && *at < item.end) ++at;
    options.anchorCount = at - options.anchors;
  }
  cpm::put(XML_HEADER);
  html::write(text.begin(), text.end(), options);
  cpm::put("\n</body></html>\n");
  text.release();
  return CPM_OK;
}

}  // namespace

const CpmFormat cpmFormat = {open, describe, readItem, nullptr, nullptr, nullptr};
