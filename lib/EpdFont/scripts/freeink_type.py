"""Use the same pinned FreeInkType source for firmware, card packs and host tests."""

import argparse
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

if "Import" in globals():
    Import("env")
    root = Path(env["PROJECT_DIR"])
else:
    root = Path(__file__).resolve().parents[3]

source = root / "freeink-type/src"
if not (source / "freeinktype/crosspoint/library.py").is_file():
    raise SystemExit("Missing FreeInkType. Run git submodule update --init --recursive")
sys.path.insert(0, str(source))
from freeinktype.crosspoint import library, neural_pack  # noqa: E402

if not Path(library.__file__).resolve().is_relative_to(source.resolve()):
    raise SystemExit("Expected FreeInkType from the reader submodule")


def export(directory):
    # Stage the full export so a failed checksum never leaves a partial library.
    directory.mkdir(parents=True, exist_ok=True)
    target = directory / "FreeInkNeural"
    with TemporaryDirectory(dir=directory) as tmp:
        generated = Path(tmp) / "new"
        report = library.build("regional", generated, quiet=True, hinted_ui=True)
        if target.exists():
            if target.is_symlink() or not (target / "freeinktype.json").is_file():
                raise SystemExit(f"Unexpected directory at {target}")
            files = {p.relative_to(target).as_posix() for p in target.rglob("*") if p.is_file()}
            expected = set(report["files"]) | {"freeinktype.json"}
            if files == expected and all(
                (target / name).read_bytes() == (generated / name).read_bytes() for name in files
            ):
                return
            previous = Path(tmp) / "previous"
            target.rename(previous)
            try:
                generated.rename(target)
            except OSError:
                previous.rename(target)
                raise
        else:
            generated.rename(target)


def write_fixtures(directory):
    from freeinktype.crosspoint.fixture import family

    for name, bold in (("regular", False), ("pair", True)):
        (directory / f"{name}.inkpack").write_bytes(family(bold))


if "Import" in globals():
    folder = Path(env.subst("$BUILD_DIR")) / "freeink-type"
    export(folder)
    env.Prepend(LIBSOURCE_DIRS=[str(folder)])
elif __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("action", choices=["build", "fixtures"])
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    if args.action == "build":
        export(args.directory)
    else:
        write_fixtures(args.directory)
