"""Check Section::findAnchorDuringBuild() page-emission boundaries (requires a C++20 compiler)."""

from pathlib import Path
import subprocess
import tempfile

source = (Path(__file__).resolve().parents[1] / "lib/Epub/Epub/Section.cpp").read_text()
start = source.index("std::optional<uint16_t> Section::findAnchorDuringBuild(")
end = source.index("\n}\n", start) + 2
method = source[start:end].replace("Section::", "")

harness = f"""
#include <cassert>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct Parser {{
  std::vector<std::pair<std::string, uint16_t>> anchors;
  const auto& getAnchors() const {{ return anchors; }}
}};
struct BuildContext {{ std::unique_ptr<Parser> parser; }};
struct Section {{
  std::unique_ptr<BuildContext> build_;
  uint16_t builtPageCount_ = 0;
  {method}
}};

int main() {{
  Section s;
  assert(!s.findAnchorDuringBuild("mid"));
  s.build_ = std::make_unique<BuildContext>();
  assert(!s.findAnchorDuringBuild("mid"));
  s.build_->parser = std::make_unique<Parser>();
  s.build_->parser->anchors = {{{{"mid", 1}}, {{"last", 2}}}};

  assert(!s.findAnchorDuringBuild("mid"));
  s.builtPageCount_ = 1;
  assert(!s.findAnchorDuringBuild("mid"));
  s.builtPageCount_ = 2;
  assert(s.findAnchorDuringBuild("mid") == 1);
  assert(!s.findAnchorDuringBuild("last"));
  s.builtPageCount_ = 3;
  assert(s.findAnchorDuringBuild("last") == 2);
  assert(!s.findAnchorDuringBuild("missing"));
  s.build_.reset();
  assert(!s.findAnchorDuringBuild("last"));
}}
"""

with tempfile.TemporaryDirectory() as tmp:
    cpp, exe = Path(tmp) / "t.cpp", Path(tmp) / "t"
    cpp.write_text(harness)
    subprocess.run(["c++", "-std=c++20", "-Wall", "-Wextra", "-Werror", str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("findAnchorDuringBuild boundary checks passed")
