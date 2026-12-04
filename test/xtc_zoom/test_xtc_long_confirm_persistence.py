"""Compile the production XTC preference persistence statements with ArduinoJson.

This extracts the field and its toJson/fromJson statements rather than
reimplementing their JSON/defaulting policy in a test fixture.
"""

from pathlib import Path
import os
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SETTINGS_H = (ROOT / "src/CrossPointSettings.h").read_text()
SETTINGS_CPP = (ROOT / "src/CrossPointSettings.cpp").read_text()
ARDUINOJSON = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / ".pio/libdeps/default/ArduinoJson/src"


def statement_with(text: str, needle: str) -> str:
    return next(line.strip() for line in text.splitlines() if needle in line)


field = statement_with(SETTINGS_H, "uint8_t xtcLongConfirmAction")
to_json = statement_with(SETTINGS_CPP, 'doc["xtcLongConfirmAction"]')
from_json_start = SETTINGS_CPP.find("const auto savedXtcLongConfirmAction = doc[")
assert from_json_start >= 0, "production fromJson preference statement not found"
from_json_guard = SETTINGS_CPP.rfind("#if XTC_ZOOM_SUPPORTED", 0, from_json_start)
assert from_json_guard >= 0, "production preference deserialization is not XTC-gated"
from_json_end = SETTINGS_CPP.find("#endif", from_json_start)
assert from_json_end >= 0, "production preference deserialization gate is not closed"
from_json_region = SETTINGS_CPP[from_json_guard : from_json_end + len("#endif")]

program = f"""
#include <ArduinoJson.h>
#include "XtcZoomBuild.h"
#include <cassert>
#include <cstdint>
#include <string>

struct CrossPointSettings {{
  {field}

  void toJson(JsonDocument& doc) const {{
    {to_json}
  }}

  bool fromJson(JsonVariantConst doc) {{
    CrossPointSettings& s = *this;
    bool needsResave = false;
    {from_json_region}
    return needsResave;
  }}
}};

void serializePreference(const CrossPointSettings& s, JsonDocument& doc) {{ s.toJson(doc); }}
bool deserializePreference(CrossPointSettings& s, JsonVariantConst doc) {{ return s.fromJson(doc); }}

int main() {{
  CrossPointSettings defaults;
  assert(defaults.xtcLongConfirmAction == 0);

  JsonDocument missing;
  CrossPointSettings absent;
  absent.xtcLongConfirmAction = 1;
  assert(!deserializePreference(absent, missing.as<JsonVariantConst>()));
  assert(absent.xtcLongConfirmAction == 0);

  CrossPointSettings selected;
  selected.xtcLongConfirmAction = 1;
  JsonDocument saved;
  serializePreference(selected, saved);
  std::string json;
  serializeJson(saved, json);
  assert(json == R"({{"xtcLongConfirmAction":1}})");
  JsonDocument reloadedJson;
  assert(deserializeJson(reloadedJson, json) == DeserializationError::Ok);
  CrossPointSettings reloaded;
  assert(!deserializePreference(reloaded, reloadedJson.as<JsonVariantConst>()));
  assert(reloaded.xtcLongConfirmAction == 1);

  JsonDocument invalid;
  invalid["xtcLongConfirmAction"] = 2;
  CrossPointSettings invalidReload;
  invalidReload.xtcLongConfirmAction = 1;
  assert(deserializePreference(invalidReload, invalid.as<JsonVariantConst>()));
  assert(invalidReload.xtcLongConfirmAction == 0);

  JsonDocument invalidType;
  invalidType["xtcLongConfirmAction"] = "rotation";
  CrossPointSettings invalidTypeReload;
  assert(deserializePreference(invalidTypeReload, invalidType.as<JsonVariantConst>()));
  assert(invalidTypeReload.xtcLongConfirmAction == 0);
  return 0;
}}
"""

with tempfile.TemporaryDirectory(prefix="xtc-long-confirm-persistence-") as directory:
    source = Path(directory) / "test.cpp"
    executable = Path(directory) / "test"
    source.write_text(program)
    subprocess.run(
        [
            os.environ.get("CXX", "c++"),
            "-std=c++20",
            "-Wall",
            "-Wextra",
            "-DFREEINK_DEVICE_X3=1",
            f"-I{ARDUINOJSON}",
            f"-I{ROOT / 'src'}",
            str(source),
            "-o",
            str(executable),
        ],
        check=True,
    )
    subprocess.run([str(executable)], check=True)
