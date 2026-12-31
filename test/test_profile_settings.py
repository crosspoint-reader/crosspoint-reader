"""Exercise per-profile and device settings using ArduinoJson and in-memory SD files."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
store = (ROOT / "src/CrossPointSettings.cpp").read_text()
persistence = (ROOT / "lib/Serialization/PersistableStore.cpp").read_text()
lookup = persistence[persistence.index("bool PersistableStoreBase::hasSavedFile("):
                     persistence.index("bool PersistableStoreBase::readDocFromFile(")]
# Font fallback can save settings. A failed migration or recovery boot must only use built-in fonts.
startup = (ROOT / "src/main.cpp").read_text()
assert startup.count("sdFontSystem.begin(") == 1
assert startup.index("if (recoveryRequested)") < startup.index("ReaderProfile::loadAtBoot(")
assert startup.index("ReaderProfile::setInitialName(") < startup.index("sdFontSystem.begin(")
methods = store[store.index("bool CrossPointSettings::loadAtBoot("):store.index("bool CrossPointSettings::fromJson")]

program = r"""
#define CROSSPOINT_DESSEN_APPS 1
#include "DeviceSettings.h"
#include "PersistableStore.h"
#include <Memory.h>
#include <strings.h>
#include <cassert>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

""" + lookup + r"""
void checkMissingStore() {
  const char* folder = "/.crosspoint/profiles/1";
  const char* settings = "/.crosspoint/profiles/1/settings.json";
  for (const char* suffix : {"", ".bak"}) {
    fake::reset();
    const auto file = std::string(settings) + suffix;
    fake::add(file, "existing");
    fake::failExistsPath = file;
    assert(!PersistableStoreBase::hasSavedFile(settings));
    assert(!PersistableStoreBase::confirmMissing(settings));
  }
  fake::reset();
  assert(!PersistableStoreBase::confirmMissing(settings));
  fake::add(std::string(settings) + ".tmp", "partial");
  assert(PersistableStoreBase::confirmMissing(settings));
  fake::failAlloc = 0;
  assert(!PersistableStoreBase::confirmMissing(settings));
  fake::directoryErrorPath = folder;
  assert(!PersistableStoreBase::confirmMissing(settings));
  fake::directoryErrorPath.clear();
  fake::add(std::string(folder) + "/SETTINGS.JSON.BAK", "backup");
  assert(!PersistableStoreBase::confirmMissing(settings));
}

std::map<std::string,std::string> files;
const char* path = "profile0";
std::string fail;
struct CrossPointSettings {
  mutable std::mutex storeMutex;
  bool resaveRequested = false;
  JsonDocument state;
  static const char* getFilePath() { return path; }
  static bool hasSavedFile(const char* p) { return files.count(p); }
  static bool confirmMissing(const char* p) { return !files.count(p); }
  static bool readDocFromFile(const char* p, JsonDocument& doc) {
    return hasSavedFile(p) && !deserializeJson(doc, files.at(p));
  }
  static bool writeDocToFile(const char* p, const JsonDocument& doc) {
    if (doc.overflowed() || p == fail) return false;
    files[p].clear();
    serializeJson(doc, files[p]);
    return true;
  }
  void toJson(JsonDocument& doc) const {
    doc.set(state);
    if (!doc["fontSize"].is<int>()) doc["fontSize"] = 16;
    if (!doc["frontButtonConfirm"].is<int>()) doc["frontButtonConfirm"] = 1;
  }
  bool fromJson(JsonVariantConst doc) { return state.set(doc); }
  bool loadAtBoot();
  bool saveToFile() const;
  bool saveForNewProfile(const char*) const;
};
""" + methods + r"""
int main() {
  checkMissingStore();
  const auto root = device_settings::PATH;
  files[root] = R"({"language":"DE","clockFormat":0,"opdsDownloadFolder":"/Books","opdsFilenameFormat":1})";
  files[path] = "{}";
  CrossPointSettings first;
  assert(first.loadAtBoot());
  assert(first.state["fontSize"]==16 && first.state["frontButtonConfirm"]==1);
  first.state["fontSize"]=20;
  first.state["tapZones"][0]=2;
  first.state["sideButtonLayout"]=3;
  first.state["pluginsEnabled"]=1;
  assert(first.saveToFile() && first.saveForNewProfile("profile1"));
  assert(files["profile1"].find("opdsDownloadFolder")==std::string::npos);

  path = "profile1";
  CrossPointSettings second;
  assert(second.loadAtBoot());
  assert(second.state["fontSize"]==20 && second.state["tapZones"][0]==2);
  assert(second.state["sideButtonLayout"]==3 && second.state["pluginsEnabled"]==0);
  assert(second.state["opdsDownloadFolder"]=="/Books" && second.state["opdsFilenameFormat"]==1);
  second.state["fontSize"]=12;
  second.state["sideButtonLayout"]=1;
  second.state["tapZones"][0]=0;
  second.state["opdsDownloadFolder"]="/Shared";
  second.state["opdsFilenameFormat"]=0;
  second.state["libraryUseMetadata"]=0;
  second.state["clockFormat"]=1;
  second.state["uiTheme"]=2;
  const auto before=files[path];
  fail=root;
  assert(!second.saveToFile() && files[path]==before);
  fail.clear();
  assert(second.saveToFile());

  path = "profile0";
  CrossPointSettings restored;
  assert(restored.loadAtBoot());
  assert(restored.state["fontSize"]==20 && restored.state["tapZones"][0]==2);
  assert(restored.state["sideButtonLayout"]==3 && restored.state["pluginsEnabled"]==1);
  assert(restored.state["opdsDownloadFolder"]=="/Shared" && restored.state["opdsFilenameFormat"]==0);
  assert(restored.state["libraryUseMetadata"]==0 && restored.state["clockFormat"]==1 && restored.state["uiTheme"]==2);
  path = "profile1";
  assert(second.loadAtBoot() && second.state["fontSize"]==12 && second.state["sideButtonLayout"]==1);
  files[path] = "[]";
  assert(!second.loadAtBoot() && files[path]=="[]");
  files[path] = "{";
  assert(!second.loadAtBoot() && files[path]=="{");
}
"""

with tempfile.TemporaryDirectory() as directory:
    cpp = Path(directory) / "settings.cpp"
    binary = Path(directory) / "settings"
    cpp.write_text(program)
    json_include = os.environ.get("ARDUINOJSON_DIR", ROOT / ".pio/libdeps/eego_a4/ArduinoJson/src")
    subprocess.run(["c++", "-std=c++20", "-I", str(json_include), "-I", str(ROOT / "src"),
                    "-I", str(ROOT / "test/library_builder/stubs"), "-I", str(ROOT / "lib/Serialization"),
                    str(cpp), "-o", str(binary)], check=True)
    subprocess.run([str(binary)], stdin=subprocess.DEVNULL, check=True)
