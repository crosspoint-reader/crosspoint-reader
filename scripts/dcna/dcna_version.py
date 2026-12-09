"""
PlatformIO pre-build script for the DCNA custom build (metalio_eink4_plus_custom).

Sets CROSSPOINT_VERSION to "<crosspoint.version>-dcna.<DCNA_VERSION>". The release
workflow sets DCNA_VERSION; local builds without it get "0.0.0-dev".
The inherited "-metalio_eink4_plus" define is removed so only one definition remains.
"""

import configparser
import os
import re

FALLBACK = "0.0.0-dev"
_SAFE = re.compile(r"^[0-9A-Za-z.+-]+$")


def version_string(base_version, environ):
    value = (environ.get("DCNA_VERSION") or "").strip() or FALLBACK
    if not _SAFE.match(value):
        raise ValueError(f"DCNA_VERSION has characters that are not allowed: {value!r}")
    return f"{base_version}-dcna.{value}"


def _is_version_define(entry):
    if isinstance(entry, (tuple, list)):
        return bool(entry) and entry[0] == "CROSSPOINT_VERSION"
    return str(entry).split("=", 1)[0] == "CROSSPOINT_VERSION"


def replace_version_define(defines, version):
    kept = [d for d in defines if not _is_version_define(d)]
    kept.append(("CROSSPOINT_VERSION", f'\\"{version}\\"'))
    return kept


def _base_version(project_dir):
    config = configparser.ConfigParser()
    config.read(os.path.join(project_dir, "platformio.ini"), encoding="utf-8")
    return config.get("crosspoint", "version", fallback="0.0.0")


def apply(env):
    version = version_string(_base_version(env["PROJECT_DIR"]), os.environ)

    # Same pattern as scripts/git_branch.py: build_flags are parsed after pre-scripts,
    # so swap the define per object, only where the source uses it.
    def with_version(build_env, node):
        if b"CROSSPOINT_VERSION" not in node.srcnode().get_contents():
            return node
        version_env = build_env.Clone()
        version_env.Replace(CPPDEFINES=replace_version_define(list(version_env.get("CPPDEFINES", [])), version))
        return version_env.Object(node)

    env.AddBuildMiddleware(with_version)
    print(f"DCNA build version: {version}")


try:
    Import("env")  # noqa: F821  # type: ignore[name-defined]
    apply(env)  # noqa: F821  # type: ignore[name-defined]
except NameError:
    pass
