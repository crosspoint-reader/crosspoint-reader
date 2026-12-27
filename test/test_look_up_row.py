"""Check that Hold on text > Look Up is hidden without its dictionary, but still saved.

Run: python3 test/test_look_up_row.py (requires a C++20 compiler).
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
settings_list = (ROOT / "src/SettingsList.h").read_text()
server = (ROOT / "src/network/CrossPointWebServer.cpp").read_text()
device = (ROOT / "src/activities/settings/SettingsActivity.cpp").read_text()


def body(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}\n", start) + 3]


CHECK = "isHiddenWithoutDictionary("
hidden = body(settings_list, "inline bool " + CHECK)

# Both lists hide the row. The shared walk and the save must not: a page opened before the
# dictionary changed still sends Look Up, and the save answers that it worked.
assert CHECK in body(server, "void CrossPointWebServer::handleGetSettings(")
assert CHECK in body(device, "void SettingsActivity::rebuildSettings(")
for source, name in ((server, "void CrossPointWebServer::handlePostSettings("), (settings_list, "void forEachSetting(")):
    assert CHECK not in body(source, name) and "longPressLookupAction" not in body(source, name), name

program = r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>
struct CrossPointSettings {
  char dictionaryName[16] = "";
  uint8_t longPressLookupAction = 1;
  uint8_t longPressClipAction = 1;
} SETTINGS;
struct SettingInfo { uint8_t CrossPointSettings::* valuePtr; };
struct DictionaryEntry { std::string name; };
""" + hidden + r"""
int main() {
  const SettingInfo lookUp{&CrossPointSettings::longPressLookupAction};
  const SettingInfo clip{&CrossPointSettings::longPressClipAction};
  assert(isHiddenWithoutDictionary(lookUp, {}));
  assert(isHiddenWithoutDictionary(lookUp, {{"english"}}));  // none selected
  SETTINGS = {.dictionaryName = "english"};
  assert(!isHiddenWithoutDictionary(lookUp, {{"french"}, {"english"}}));
  assert(isHiddenWithoutDictionary(lookUp, {{"french"}}));  // its folder is gone
  assert(!isHiddenWithoutDictionary(clip, {}));
}
"""

with tempfile.TemporaryDirectory(prefix="look-up-row-") as directory:
    path = Path(directory) / "test.cpp"
    executable = Path(directory) / "test"
    path.write_text(program)
    subprocess.run([os.environ.get("CXX", "c++"), "-std=c++20", str(path), "-o", str(executable)], check=True)
    subprocess.run([str(executable)], check=True)
print("Look Up row checks passed")
