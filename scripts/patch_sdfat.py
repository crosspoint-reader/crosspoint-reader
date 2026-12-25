"""
PlatformIO post: script: apply CrossPoint's SdFat patches via `git apply`.

The patches in `scripts/sdfat_patches/` make USE_SEPARATE_FAT_CACHE
overridable, invalidate the sector cache after a failed read, write the
FAT cache before the data cache on sync, and keep FAT32 cluster
allocation fast with FSINFO next-free seeding/persistence and a small
recently-freed cluster cache (see the file headers). They target SdFat
2.3.1 only.

Unlike JPEGDEC, SdFat is a registry dependency of the SDK, so the script
patches only the copy that the current environment actually builds:
  * the target must live under this project's `.pio/libdeps/<env>/`
  * `library.properties` must say version 2.3.1
  * each target file must hash to a reviewed upstream or patched state
Any mismatch fails the build instead of compiling an unreviewed cache.
Upgrading SdFat therefore requires re-reviewing the patches and hashes.

All patches are checked before any file is changed, and already-patched
files are left untouched so incremental builds do not recompile SdFat.
"""

import hashlib
import os
from pathlib import Path
import subprocess
import tempfile


# Reviewed upstream and patched bytes with LF endings. Multiple patches may
# target the same file in order; each entry's before-hash must match the
# previous entry's after-hash. A dependency upgrade requires re-review.
PATCHES = (
    ("0001-invalidate-failed-cache-fill.patch", "src/common/FsCache.cpp",
     "ba4f99dd660c7c6a747b20abcf11354379aa689115d1ee1ad1cf9577706a67bb",
     "f46a551f97c674ab00c9c25385af7c370a776725f17e14502fcc357858f583da"),
    ("0002-allow-separate-fat-cache-override.patch", "src/SdFatConfig.h",
     "7889975cad262158e1623c873730210c41c55c2198830d668952b82e588ff7cc",
     "32104db82acc857b70c7fe20740afbffa9f7dee0a7c685c106febfa989fdbe77"),
    ("0003-sync-fat-before-data-cache.patch", "src/FatLib/FatPartition.h",
     "fb91c81beac2779a0d4b08e886a5fefdf8062b8ad422ccec4e178ae4e88b72e5",
     "10d66a5d2424ed9c6919a9dc65305ebd5854170bdeea29f4b7c70f57bee929af"),
    ("0004-fat32-fsinfo-and-recent-free-cache-header.patch", "src/FatLib/FatPartition.h",
     "10d66a5d2424ed9c6919a9dc65305ebd5854170bdeea29f4b7c70f57bee929af",
     "fc197619f72b40ea48f8b7c1be460dfd22a6a69c32f5154daf7c502b7ca824db"),
    ("0005-fat32-fsinfo-and-recent-free-cache.patch", "src/FatLib/FatPartition.cpp",
     "36163b3dc4ee985da9a6c6fb99b635fb5b63255d35fa5b3ccc1778db1534c0fe",
     "23a2890076e9d76275b57fdb779f0ad60e6690982dd7e8528ee3042b34eee25a"),
)


def lf_bytes(path):
    return path.read_bytes().replace(b"\r\n", b"\n")


def digest_bytes(data):
    return hashlib.sha256(data).hexdigest()


def is_within(path, root):
    # Path.is_relative_to() needs Python 3.9; the documented minimum is 3.8.
    try:
        path.relative_to(root)
        return True
    except ValueError:
        return False


def _group_patches(patches):
    grouped = {}
    for name, relative, before, after in patches:
        chain = grouped.setdefault(relative, [])
        if chain and chain[-1][2] != before:
            raise RuntimeError("Discontinuous SdFat patch chain: " + relative)
        chain.append((name, before, after))
    return grouped


def _run_git_apply(work, patch_path, process_env, reverse=False):
    command = ["git", "apply", "--no-index"]
    if reverse:
        command.append("--reverse")
    result = subprocess.run(command, cwd=work, input=lf_bytes(patch_path),
                            env=process_env, capture_output=True)
    if result.returncode:
        raise RuntimeError(
            "SdFat patch does not apply: " + patch_path.name + "\n"
            + result.stderr.decode(errors="replace")
        )


def apply_patches(project_dir, dependency_dir):
    project = Path(project_dir).resolve()
    dependency = Path(dependency_dir).resolve()
    local_root = project / ".pio" / "libdeps"
    if not is_within(dependency, local_root):
        raise RuntimeError("SdFat must be inside this project's .pio/libdeps")
    grouped = _group_patches(PATCHES)
    properties = dependency / "library.properties"
    targets = [properties] + [dependency / relative for relative in grouped]
    for target in targets:
        if not is_within(target.resolve(), dependency) or not target.is_file():
            raise RuntimeError("Missing or escaping SdFat patch target: " + target.name)
    if "version=2.3.1" not in properties.read_text().splitlines():
        raise RuntimeError("SdFat patches require version 2.3.1")

    # Git checkouts and registry archives can use different line endings.
    # Verify both directions on temporary LF copies before touching the dependency.
    process_env = {
        key: os.environ[key]
        for key in ("HOME", "PATH", "TMPDIR", "LANG", "SYSTEMROOT", "TEMP", "TMP")
        if key in os.environ
    }
    process_env.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")
    patch_dir = project / "scripts" / "sdfat_patches"
    pending = []
    with tempfile.TemporaryDirectory(prefix="sdfat-check-") as work:
        process_env["GIT_CEILING_DIRECTORIES"] = str(Path(work).parent)
        for relative, chain in grouped.items():
            target = dependency / relative
            source = lf_bytes(target)
            current = digest_bytes(source)
            states = [chain[0][1]] + [after for _, _, after in chain]
            if current not in states:
                raise RuntimeError("Unrecognized SdFat source: " + relative)
            state_index = states.index(current)
            copy = Path(work) / relative
            copy.parent.mkdir(parents=True, exist_ok=True)
            # Verify any already-applied prefix reverses cleanly back to upstream.
            if state_index > 0:
                copy.write_bytes(source)
                for name, before, _ in reversed(chain[:state_index]):
                    _run_git_apply(work, patch_dir / name, process_env, reverse=True)
                    if digest_bytes(copy.read_bytes()) != before:
                        raise RuntimeError("Unexpected SdFat reverse patch result: " + relative)
            # Apply any remaining patches forward and verify every intermediate hash.
            if state_index < len(chain):
                copy.write_bytes(source)
                applied_names = []
                for name, _, after in chain[state_index:]:
                    _run_git_apply(work, patch_dir / name, process_env, reverse=False)
                    output = copy.read_bytes()
                    if digest_bytes(output) != after:
                        raise RuntimeError("Unexpected SdFat patch result: " + relative)
                    applied_names.append(name)
                pending.append((applied_names, target, output))
    for applied_names, target, output in pending:
        target.write_bytes(output)
        for name in applied_names:
            print("Applied SdFat patch: " + name)


def patch_selected_dependency(env):
    # PioArduino's SDK-only pass clears lib_deps; the later app pass resolves them.
    if env.get("ARDUINO_LIB_COMPILE_FLAG") == "Build":
        return
    # A post: script sees the resolved library builders on the first build too.
    selected = [builder for builder in env.GetLibBuilders()
                if builder.name == "SdFat" and builder.is_dependent]
    if len(selected) != 1:
        raise RuntimeError("Expected exactly one selected SdFat dependency")
    dependency = Path(selected[0].path).resolve()
    environment_root = Path(env.subst("$PROJECT_LIBDEPS_DIR")) / env["PIOENV"]
    if not is_within(dependency, environment_root.resolve()):
        raise RuntimeError("SdFat is outside the selected environment's dependencies")
    apply_patches(env["PROJECT_DIR"], dependency)


if "Import" in globals():
    Import("env")  # noqa: F821 -- supplied by SCons
    patch_selected_dependency(env)  # noqa: F821
