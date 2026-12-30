"""Exercise the settings store and section routing using ArduinoJson and in-memory SD files."""

import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
store = (ROOT / "src/CrossPointSettings.cpp").read_text()
table = (ROOT / "src/SettingsList.cpp").read_text()
persistence = (ROOT / "lib/Serialization/PersistableStore.cpp").read_text()
lookup = persistence[persistence.index("bool PersistableStoreBase::hasSavedFile("):
                     persistence.index("bool PersistableStoreBase::readDocFromFile(")]
# Font fallback can save settings. A failed migration or recovery boot must only use built-in fonts.
startup = (ROOT / "src/main.cpp").read_text()
assert startup.count("sdFontSystem.begin(") == 1
assert startup.index("if (recoveryRequested)") < startup.index("ReaderProfile::loadAtBoot(")
assert startup.index("ReaderProfile::setInitialName(") < startup.index("sdFontSystem.begin(")
methods = store[store.index("namespace {\nconstexpr SettingsGroup GROUPS"):store.index("bool CrossPointSettings::fromJson")]
transfer = table[table.index("bool copySettingsGroup("):]
transfer = transfer[:transfer.index("\n}\n") + 3]

copy_field = store[store.index("void copyToField("):store.index("}  // namespace")]
save_names = store[store.index("  if (sdFontFamilyName[0]"):store.index("  // The displayed option list")]
load_names = store[store.index("  copyToField(sdFontFamilyName, doc"):store.index("  if (sdFontFamilyName[0] ==")]
load_dictionary = next(line for line in store.splitlines() if "copyToField(dictionaryName," in line)

program = r"""
#define CROSSPOINT_DESSEN_APPS 1
#include "DeviceSettings.h"
#include "PersistableStore.h"
#include <Memory.h>
#include <strings.h>
#include <algorithm>
#include <cassert>
#include <cstring>
#include <iostream>
#include <map>
#include <mutex>
#include <string>
#include <string_view>

""" + lookup + r"""
void checkMissingStore() {
  const char* folder = "/.crosspoint/profiles/1";
  const char* wifi = "/.crosspoint/profiles/1/wifi.json";
  for (const char* suffix : {"", ".bak"}) {
    fake::reset();
    const auto file = std::string(wifi) + suffix;
    fake::add(file, "existing");
    fake::failExistsPath = file;
    assert(!PersistableStoreBase::hasSavedFile(wifi));
    assert(!PersistableStoreBase::confirmMissing(wifi));
  }
  fake::reset();
  assert(!PersistableStoreBase::confirmMissing(wifi));
  fake::add(std::string(wifi) + ".tmp", "partial");
  assert(PersistableStoreBase::confirmMissing(wifi));
  fake::failAlloc = 0;
  assert(!PersistableStoreBase::confirmMissing(wifi));
  fake::directoryErrorPath = folder;
  assert(!PersistableStoreBase::confirmMissing(wifi));
  fake::directoryErrorPath.clear();
  fake::add(std::string(folder) + "/WIFI.JSON.BAK", "backup");
  assert(!PersistableStoreBase::confirmMissing(wifi));
}

enum class SettingsGroup { Reader, Controls };
enum class StrId { STR_CAT_READER, STR_CAT_CONTROLS, STR_CUSTOMISE_STATUS_BAR, Other };
struct SettingDef { const char* key; StrId category; };
bool isOnBoard(const SettingDef&) { return true; }
constexpr SettingDef SETTINGS_TABLE[] = {
  {"fontSize", StrId::STR_CAT_READER}, {"orientation", StrId::STR_CAT_READER},
  {"statusBarTitle", StrId::STR_CUSTOMISE_STATUS_BAR}, {"clockFormat", StrId::STR_CUSTOMISE_STATUS_BAR},
  {"sideButtonLayout", StrId::STR_CAT_CONTROLS}, {"nextPageSwipe", StrId::STR_CAT_CONTROLS},
  {"opdsDownloadFolder", StrId::Other}, {"pluginsEnabled", StrId::Other}
};
""" + transfer + copy_field + r"""
struct Names {
  char sdFontFamilyName[32] = "Reading";
  char uiFontFamilyName[32] = "Menus";
  char customHomeApp[256] = "/plugins/home/app.bin";
  char dictionaryName[128] = "Dictionary";
  void save(JsonDocument& doc) const {
""" + save_names + r"""
  }
  void load(JsonVariantConst doc) {
""" + load_names + load_dictionary + r"""
  }
};

std::map<std::string,std::string> files;
const char* path = "profile0";
std::string fail;
int untilFailure = 0;
struct CrossPointSettings {
  mutable std::mutex storeMutex;
  bool useDeviceReader = false, useDeviceControls = false;
  bool useDeviceWifi = false, useDeviceOpds = false, resaveRequested = false;
  JsonDocument state;
  static const char* getFilePath() { return path; }
  static bool hasSavedFile(const char* p) { return files.count(p); }
  static bool confirmMissing(const char* p) { return !files.count(p); }
  static bool readDocFromFile(const char* p, JsonDocument& doc) {
    return hasSavedFile(p) && !deserializeJson(doc, files.at(p));
  }
  static bool writeDocToFile(const char* p, const JsonDocument& doc) {
    if (doc.overflowed() || (p == fail && !untilFailure--)) return false;
    files[p].clear();
    serializeJson(doc, files[p]);
    return true;
  }
  void toJson(JsonDocument& doc) const {
    doc.set(state);
    // Model the legacy 30-minute option being serialized under its modern device key.
    if (doc["sleepTimeout"]==4 && doc["sleepTimeoutMinutes"].isNull()) doc["sleepTimeoutMinutes"]=30;
    doc.remove("sleepTimeout");
    if (!doc["fontSize"].is<int>()) doc["fontSize"] = 16;
    if (!doc["frontButtonConfirm"].is<int>()) doc["frontButtonConfirm"] = 1;
    doc["useDeviceWifi"] = useDeviceWifi;
    doc["useDeviceOpds"] = useDeviceOpds;
    doc["useDeviceReader"] = useDeviceReader;
    doc["useDeviceControls"] = useDeviceControls;
  }
  bool fromJson(JsonVariantConst doc) {
    useDeviceWifi = doc["useDeviceWifi"] | false;
    useDeviceOpds = doc["useDeviceOpds"] | false;
    useDeviceReader = doc["useDeviceReader"] | false;
    useDeviceControls = doc["useDeviceControls"] | false;
    return state.set(doc);
  }
  bool loadAtBoot();
  bool saveUnlocked() const;
  bool saveToFile() const;
  bool saveForNewProfile(const char*) const;
  bool setGroupSource(SettingsGroup, bool);
};
""" + methods + r"""
int main() {
  checkMissingStore();
  using enum SettingsGroup;
  Names names;
  JsonDocument linked;
  names.save(linked);
  names.load(linked.as<JsonVariantConst>());
  assert(!strcmp(names.sdFontFamilyName, "Reading") && !strcmp(names.uiFontFamilyName, "Menus"));
  assert(!strcmp(names.dictionaryName, "Dictionary"));
  assert(!strcmp(names.customHomeApp, "/plugins/home/app.bin"));
  linked.remove("sdFontFamilyName");
  linked["dictionaryName"]="Other";
  names.load(linked.as<JsonVariantConst>());
  assert(!names.sdFontFamilyName[0] && !strcmp(names.dictionaryName, "Other"));
  const auto root = device_settings::PATH;
  files[root] = R"({"language":"DE","clockFormat":0,"customHomeApp":"/plugins/home/app.bin"})";
  files[path] = R"({"initializeDeviceGroups":true,"useDeviceWifi":true,"useDeviceOpds":true})";
  CrossPointSettings blank;
  assert(blank.loadAtBoot() && blank.useDeviceReader && blank.useDeviceControls);
  assert(blank.state["fontSize"]==16 && blank.state["frontButtonConfirm"]==1);
  assert(blank.useDeviceWifi && blank.useDeviceOpds);
  assert(files[path].find("initializeDeviceGroups")==std::string::npos);

  files[root] = R"({"language":"DE","clockFormat":0,"customHomeApp":"/plugins/home/app.bin"})";
  files[path] = R"({"initializeDeviceGroups":true,"useDeviceWifi":true,"useDeviceOpds":true,
                    "sdFontFamilyName":"Unavailable","fontSize":19,"sideButtonLayout":2,"tapZones":[2,1],"pluginsEnabled":1,"sleepTimeout":4})";
  const auto pending = files[path];
  CrossPointSettings migrating;
  fail = root;
  assert(!migrating.loadAtBoot() && files[path]==pending);
  fail = path;
  untilFailure = 0;
  assert(!migrating.loadAtBoot() && files[path]==pending);
  assert(migrating.state["sdFontFamilyName"]=="Unavailable");
  fail.clear();
  const auto seeded = files[root];
  CrossPointSettings migrated;
  assert(migrated.loadAtBoot() && migrated.useDeviceReader && migrated.useDeviceControls);
  assert(files[root]==seeded && files[path].find("initializeDeviceGroups")==std::string::npos);
  assert(migrated.state["fontSize"]==19 && migrated.state["sideButtonLayout"]==2);
  assert(migrated.state["pluginsEnabled"]==1 && migrated.state["language"]=="DE");
  CrossPointSettings coldBoot;
  assert(coldBoot.loadAtBoot() && coldBoot.state["sleepTimeoutMinutes"]==30);
  assert(coldBoot.useDeviceReader && coldBoot.useDeviceControls);
  assert(migrated.setGroupSource(Reader,false) && migrated.setGroupSource(Controls,false));
  migrated.state["fontSize"]=31;
  migrated.state["sideButtonLayout"]=4;
  assert(migrated.saveToFile());
  const auto personal = files[path];
  assert(migrated.saveForNewProfile("child"));
  assert(files[path]==personal && files[root]==seeded);
  path = "child";
  CrossPointSettings child;
  assert(child.loadAtBoot() && child.useDeviceReader && child.useDeviceControls);
  assert(child.state["customHomeApp"]=="/plugins/home/app.bin");
  assert(files[path].find("customHomeApp")==std::string::npos);
  assert(child.state["fontSize"]==19 && child.state["sideButtonLayout"]==2);
  assert(child.setGroupSource(Reader,false) && child.state["fontSize"]==31 && child.useDeviceControls);
  assert(child.setGroupSource(Controls,false) && child.state["sideButtonLayout"]==4);
  path = "profile0";
  CrossPointSettings existing;
  assert(existing.loadAtBoot() && !existing.useDeviceReader && !existing.useDeviceControls);
  assert(existing.state["fontSize"]==31 && existing.state["sideButtonLayout"]==4);

  files[root] = R"({"language":"DE","reader":{"fontSize":25}})";
  fail = root;
  untilFailure = 0;
  assert(!existing.saveForNewProfile("partial") && !files.count("partial"));
  fail.clear();
  assert(existing.saveForNewProfile("partial"));
  path = "partial";
  CrossPointSettings partial;
  assert(partial.loadAtBoot() && partial.useDeviceReader && partial.useDeviceControls);
  assert(partial.state["fontSize"]==25 && partial.state["sideButtonLayout"]==4);
  files[root] = R"({"language":"DE","controls":{"frontButtonConfirm":"broken"}})";
  assert(!existing.saveForNewProfile("broken") && !files.count("broken"));

  path = "profile0";
  files[root] = R"({"language":"DE","clockFormat":0,"customHomeApp":"/plugins/home/app.bin"})";
  files[path] = R"({"useDeviceWifi":false,"useDeviceOpds":true,"fontSize":18,"sdFontFamilyName":"Private",
                    "frontButtonConfirm":1,"sideButtonLayout":0,"tapZones":[1,2],"statusBarTitle":1,
                    "opdsDownloadFolder":"A","pluginsEnabled":1})";
  files["profile1"] = R"({"useDeviceWifi":true,"useDeviceOpds":false,"fontSize":12,"frontButtonConfirm":1,
                           "sideButtonLayout":2,"opdsDownloadFolder":"B","pluginsEnabled":0})";
  CrossPointSettings a;
  assert(a.loadAtBoot() && !a.useDeviceReader && !a.useDeviceControls);
  fail = root;
  untilFailure = 0;
  assert(!a.setGroupSource(Reader, true) && !a.useDeviceReader);
  fail.clear();
  assert(a.setGroupSource(Reader, true));
  a.state["fontSize"]=22;
  a.state.remove("sdFontFamilyName");
  a.state["statusBarTitle"]=2;
  a.state["clockFormat"]=1;
  assert(a.saveToFile());
  assert(a.setGroupSource(Controls, true));
  a.state["sideButtonLayout"]=3;
  a.state.remove("tapZones");
  assert(a.saveToFile());
  JsonDocument device;
  assert(a.readDocFromFile(root, device));
  assert(device["reader"]["fontSize"]==22 && device["controls"]["sideButtonLayout"]==3);
  assert(device["reader"]["clockFormat"].isNull() && device["clockFormat"]==1);
  assert(device["reader"]["opdsDownloadFolder"].isNull() && device["controls"]["pluginsEnabled"].isNull());
  assert(a.saveForNewProfile("new"));
  path = "new";
  CrossPointSettings fresh;
  assert(fresh.loadAtBoot() && fresh.useDeviceReader && fresh.useDeviceControls);
  assert(fresh.state["fontSize"]==22 && fresh.state["sideButtonLayout"]==3 && fresh.state["pluginsEnabled"]==0);
  path = "profile1";
  CrossPointSettings b;
  assert(b.loadAtBoot() && b.state["fontSize"]==12 && b.state["sideButtonLayout"]==2);
  assert(b.setGroupSource(Controls,true) && b.state["fontSize"]==12 && b.state["sideButtonLayout"]==3);
  assert(b.setGroupSource(Reader,true) && b.state["fontSize"]==22 && b.state["statusBarTitle"]==2);
  assert(b.state["opdsDownloadFolder"]=="B" && b.state["useDeviceOpds"]==false);
  b.state["fontSize"]=24;
  b.state["sideButtonLayout"]=1;
  assert(b.saveToFile());
  assert(b.setGroupSource(Reader,false) && b.state["fontSize"]==12 && b.useDeviceControls);
  path = "profile0";
  CrossPointSettings reboot;
  assert(reboot.loadAtBoot() && reboot.useDeviceReader && reboot.useDeviceControls);
  assert(reboot.state["fontSize"]==24 && reboot.state["sideButtonLayout"]==1);
  assert(reboot.state["sdFontFamilyName"].isNull() && reboot.state["tapZones"].isNull());
  fail = path;
  untilFailure = 1;
  assert(!reboot.setGroupSource(Reader,false) && reboot.useDeviceReader && reboot.state["fontSize"]==24);
  fail.clear();
  assert(reboot.setGroupSource(Reader,false) && reboot.state["fontSize"]==18 && reboot.useDeviceControls);
  assert(reboot.state["sdFontFamilyName"]=="Private" && reboot.state["statusBarTitle"]==1);
  assert(reboot.setGroupSource(Controls,false) && reboot.state["sideButtonLayout"]==0);
  assert(reboot.state["tapZones"][0]==1 && reboot.state["opdsDownloadFolder"]=="A");
  assert(reboot.setGroupSource(Reader,true));
  files[root]=R"({"language":"DE"})";
  assert(reboot.loadAtBoot() && !reboot.useDeviceReader && reboot.state["fontSize"]==18);
  files[root]=R"({"language":"DE","reader":{"fontSize":"invalid"}})";
  assert(!reboot.setGroupSource(Reader,true) && !reboot.useDeviceReader && reboot.state["fontSize"]==18);
  std::cout << "Profile settings persistence passed\n";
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
