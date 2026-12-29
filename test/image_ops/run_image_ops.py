#!/usr/bin/env python3
"""Exercise the portable and vector-kernel paths without Arduino or a device."""
from pathlib import Path
import os
import re
import shlex
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
LIB = HERE.parents[1] / "lib/ImageOps"
SRC = LIB / "src"
INCLUDE = LIB / "include"
CXX = [os.environ.get("CXX", "c++"), *shlex.split(os.environ.get("CXX_COMPILER_ARG1", ""))]
with tempfile.TemporaryDirectory(prefix="crosspoint-image-ops-") as directory:
    s3, s31 = "-DCONFIG_IDF_TARGET_ESP32S3=1", "-DCONFIG_IDF_TARGET_ESP32S31=1"
    # The P4 has a PIE too, but no kernels here.
    p4 = ["-DCONFIG_IDF_TARGET_ESP32P4=1", "-DCONFIG_SOC_SIMD_INSTRUCTION_SUPPORTED=1", "-D__riscv=1"]
    kernels = {}
    for mode, enabled, defines in (
        ("portable", False, []),
        ("p4", False, p4),
        ("p4-enabled", True, [*p4, "-DCROSSPOINT_ACCELERATED_IMAGES=1"]),
        ("s3-model", True, [s3]),
        # LOG_LEVEL 2, as in development builds, turns on the check of the task's core.
        ("s31-model", True, [s31, "-DLOG_LEVEL=2"]),
        ("s3-disabled", False, [s3, "-DCROSSPOINT_ACCELERATED_IMAGES=0"]),
        ("s31-disabled", False, [s31, "-DCROSSPOINT_ACCELERATED_IMAGES=0"]),
    ):
        pie = mode.endswith("-model")
        subprocess.run(
            [*CXX, "-E", "-P", "-x", "c++", *defines, "-I" + str(INCLUDE), "-"],
            input=('#include "ImageOpsConfig.h"\n'
                   f'#if CROSSPOINT_ACCELERATED_IMAGES != {int(enabled)} || IMAGE_OPS_USE_SIMD != {int(pie)}\n'
                   '#error "Unexpected image kernel configuration"\n#endif\n'),
            text=True, check=True,
        )
        sources = [SRC / "BayerDither.cpp", SRC / "TilePlanes.cpp", SRC / "Rgb24.cpp",
                   SRC / "Indexed.cpp"]
        if enabled:
            sources.extend(HERE / name for name in ("test_image_ops.cpp", "test_tile_planes.cpp",
                                                    "test_rgb24.cpp", "test_indexed.cpp"))
            if pie:
                sources.extend(HERE / name for name in ("image_ops_model.cpp", "tile_planes_model.cpp",
                                                        "rgb24_model.cpp", "indexed_model.cpp"))
            includes = ["-I" + str(INCLUDE)]
            if mode == "s31-model":
                sources.append(HERE / "test_lp_ram.cpp")
                includes.append("-I" + str(HERE / "esp32s31"))
            binary = Path(directory) / mode
            subprocess.run(
                [*CXX, "-std=c++17", "-Os", "-g", "-Wall", "-Wextra", "-Werror", "-pedantic",
                 "-fsanitize=address,undefined", "-fno-sanitize-recover=undefined", *defines, *includes,
                 *map(str, sources), "-o", str(binary)],
                check=True,
            )
            subprocess.run([str(binary)], check=True)
        else:
            for source in sources:
                code = subprocess.check_output(
                    [*CXX, "-E", "-P", *defines, "-I" + str(INCLUDE), str(source)], text=True,
                )
                if code.strip():
                    raise RuntimeError(f"{mode}: {source.name} must be empty before compilation")
        for chip in ("s3", "s31"):
            assembly = "".join(subprocess.check_output(
                [*CXX, "-E", "-P", "-x", "assembler-with-cpp", *defines, "-I" + str(INCLUDE), str(source)], text=True,
            ) for source in sorted((SRC / f"arch/esp32{chip}").glob("*.S")))
            if mode == f"{chip}-model":
                kernels[chip] = set(re.findall(r"\bimageOps\w+", assembly))
            elif assembly.strip():
                raise RuntimeError(f"{mode}: the ESP32-{chip.upper()} kernels must be empty before assembly")
        print(f"PASS: {mode}", flush=True)
    if not kernels["s3"] or kernels["s3"] != kernels["s31"]:
        raise RuntimeError(f"The chips have different kernels: {kernels}")
