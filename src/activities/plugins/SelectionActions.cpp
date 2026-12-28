#if CROSSPOINT_DESSEN_APPS
#include "SelectionActions.h"

#include <ArduinoJson.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <Logging.h>
#include <Memory.h>
#include <sdk/dessen_abi.h>
#include <strings.h>

#include <algorithm>
#include <cstring>

#include "util/PluginLocations.h"

namespace {
constexpr size_t MAX_MANIFEST_SIZE = 8 * 1024;
constexpr size_t DISCOVERY_HEADROOM = 4 * 1024;

void readMetadata(const std::string& path, JsonDocument& meta) {
  std::string raw;
  // The reader supplies the open book's path. The manifest supplies only a field name.
  if (!Storage.readFileToString("CLIP", path, 2 * 1024, raw)) return;
  if (deserializeJson(meta, raw)) meta.clear();
}

const char* field(JsonVariantConst value, size_t limit) {
  const auto s = value.as<JsonString>();
  if (!s || !s.size() || s.size() > limit) return nullptr;
  bool visible = false;
  for (size_t i = 0; i < s.size(); ++i) {
    const auto c = static_cast<unsigned char>(s.c_str()[i]);
    if (c < 32 || c == 127) return nullptr;
    visible |= c != ' ';
  }
  return visible ? s.c_str() : nullptr;
}

struct Discovery {
  SelectionActions& list;
  const std::string& book;
  JsonDocument meta;
  bool loaded = false;

  // Read the directory entry directly. Reopening by path would rescan the root on FAT.
  bool addManifest(HalFile& file, const char* root, const char* name) {
    const size_t size = file.fileSize();
    if (!size || size > MAX_MANIFEST_SIZE) return true;
    if (HalMemory::getDefaultHeap().largestBlockBytes < size + DISCOVERY_HEADROOM) return false;
    JsonDocument manifest;
    {
      auto raw = makeUniqueNoThrow<char[]>(size);
      if (!raw) {
        LOG_ERR("CLIP", "OOM: plugin manifest (%u bytes)", static_cast<unsigned>(size));
        return false;
      }
      if (file.read(raw.get(), size) != static_cast<int>(size)) return true;
      JsonDocument filter;
      auto fields = filter["selection_actions"][0];
      fields["id"] = true;
      fields["label"] = true;
      fields["app"] = true;
      fields["require_meta"] = true;
      if (filter.overflowed() || deserializeJson(manifest, raw.get(), size, DeserializationOption::Filter(filter)))
        return true;
    }
    const auto entries = manifest["selection_actions"].as<JsonArrayConst>();
    if (!entries.size()) return true;
    const std::string dir = std::string(root) + "/" + name;
    if (PluginLocations::findPluginDir(name) != dir) return true;
    for (JsonVariantConst value : entries) {
      const auto item = value.as<JsonObjectConst>();
      const char* id = field(item["id"], 32);
      const char* label = field(item["label"], 40);
      const char* app = field(item["app"], 39);
      if (!id || !label || !app || strpbrk(app, "/\\:") || !strcmp(app, ".") || !strcmp(app, "..")) continue;
      if (!item["require_meta"].isUnbound()) {
        const char* key = field(item["require_meta"], 64);
        if (!key) continue;
        if (!loaded) {
          readMetadata(book + ".meta.json", meta);
          loaded = true;
        }
        const JsonVariantConst tag = meta[key];
        if (!tag.is<long long>() && !tag.as<JsonString>().size()) continue;
      }
      std::string path = dir + "/" + app;
      HalFile binary;
      if (!Storage.openFileForRead("CLIP", path, binary) || binary.isDirectory()) continue;
      if (std::any_of(list.items, list.items + list.count, [label](const auto& a) { return a->label == label; }))
        continue;
      auto action = makeUniqueNoThrow<SelectionActions::Action>();
      if (!action) {
        LOG_ERR("CLIP", "OOM: selection action (%u bytes)", static_cast<unsigned>(sizeof(SelectionActions::Action)));
        return false;
      }
      action->id = id;
      action->label = label;
      action->path = std::move(path);
      list.items[list.count++] = std::move(action);
      if (list.count == SelectionActions::MAX_ACTIONS) return false;
    }
    return true;
  }
};
}  // namespace

void SelectionActions::discover() {
  if (HalMemory::getDefaultHeap().largestBlockBytes < MAX_MANIFEST_SIZE + DISCOVERY_HEADROOM ||
      book.size() > DSN_BOOK_PATH_MAX)
    return;
  Discovery scan{*this, book, JsonDocument{}};
  for (const auto* rootPath : PluginLocations::ROOTS) {
    HalFile root = Storage.open(rootPath);
    if (!root || !root.isDirectory()) continue;
    for (HalFile entry = root.openNextFile(); entry; entry = root.openNextFile()) {
      if (!entry.isDirectory()) continue;
      char name[128];
      if (!entry.getName(name, sizeof(name)) || name[0] == '.') continue;
      for (auto file = entry.openNextFile(); file; file = entry.openNextFile()) {
        char filename[sizeof("device.json") + 1];
        if (file.isDirectory() || !file.getName(filename, sizeof(filename)) || strcasecmp(filename, "device.json"))
          continue;
        if (!scan.addManifest(file, rootPath, name)) return;
        break;
      }
    }
  }
}

int SelectionContext::read(uint8_t* out, const uint32_t capacity) const {
  // Borrow the strings until serialization finishes. Measure before touching guest memory.
  JsonDocument doc;
  doc["action"] = JsonString(action.c_str(), true);
  doc["book"] = JsonString(book.c_str(), true);
  doc["spine"] = spine;
  if (start != UINT32_MAX && end != UINT32_MAX) {
    doc["start"] = start;
    doc["end"] = end;
  }
  doc["text"] = JsonString(text.c_str(), true);
  if (doc.overflowed()) return DSN_ERR_IO;
  const auto size = measureJson(doc);
  if (size > capacity) return DSN_ERR_TOO_BIG;
  return static_cast<int>(serializeJson(doc, out, size));
}
#endif
