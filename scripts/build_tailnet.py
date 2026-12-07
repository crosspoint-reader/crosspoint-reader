"""Build the Wi-Fi-only TailTiny sources with the Arduino toolchain."""
from pathlib import Path

Import("env")

project = Path(env.subst("$PROJECT_DIR"))
tailtiny = project / "third_party/tailtiny/components/tailtiny"
wireguard = tailtiny / "components/wireguard_lwip/src"
if not (tailtiny / "include/tailtiny.h").is_file():
    raise RuntimeError("Initialize the TailTiny submodule before building with Tailnet support")

tailtiny_env = env.Clone()
tailtiny_env.AppendUnique(
    CPPPATH=[str(tailtiny / "src"), str(wireguard), str(wireguard / "crypto/refc")],
    CPPDEFINES=[
        ("WIREGUARD_CRYPTO_REFC", 1),
        ("CONFIG_ML_DERP_VERIFY_CERT", 1),
        ("CONFIG_ML_TASK_DERP_CORE", 0),
        ("CONFIG_ML_MAX_PEERS", 16),
        ("CONFIG_ML_NVS_MAX_PEERS", 64),
        ("CONFIG_ML_H2_BUFFER_SIZE_KB", 512),
        ("CONFIG_ML_JSON_BUFFER_SIZE_KB", 512),
        ("CONFIG_ML_PRIORITY_PEER_IP", r'\"\"'),
        ("CONFIG_ML_DEVICE_NAME", r'\"\"'),
    ],
)
tailtiny_lib = tailtiny_env.BuildLibrary("$BUILD_DIR/tailtiny", str(tailtiny / "src"), "+<*.c>")
# Both components include the same reference X25519 implementation.
wireguard_lib = tailtiny_env.BuildLibrary(
    "$BUILD_DIR/tailtiny-wireguard",
    str(wireguard),
    "+<*.c> +<crypto/refc/*.c> -<crypto/refc/x25519.c>",
)
env.Append(LIBS=[tailtiny_lib, wireguard_lib])

# Scope TLS allocations without changing the allocator for unrelated connections.
env.AppendUnique(
    LINKFLAGS=["-Wl,--wrap=esp_mbedtls_mem_calloc", "-Wl,--wrap=wolfSSL_Malloc", "-Wl,--wrap=wolfSSL_Realloc"],
)
