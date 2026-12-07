"""Generate the public CA bundle header for private tailnet HTTPS."""
from pathlib import Path

Import("env")

project = Path(env.subst("$PROJECT_DIR"))
tailtiny = project / "third_party/tailtiny/components/tailtiny"
if not (tailtiny / "include/tailtiny.h").is_file():
    raise RuntimeError("Initialize the TailTiny submodule before building with Tailnet support")

generated = Path(env.subst("$BUILD_DIR")).resolve() / "tailtiny-generated"
generated.mkdir(parents=True, exist_ok=True)
roots = (project / "lib/Tailnet/public-roots.pem").read_text(encoding="ascii")
header = generated / "TailnetPublicRoots.h"
source = 'inline constexpr char tailnetPublicRoots[] = R"certifi(' + roots + ')certifi";\n'
if not header.exists() or header.read_text(encoding="ascii") != source:
    header.write_text(source, encoding="ascii")

env.AppendUnique(CPPPATH=[str(tailtiny / "include"), str(generated)])
