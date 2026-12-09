#!/usr/bin/env bash
# Runs every DCNA check and prints a summary table for the phase report.
# Usage: scripts/dcna/verify.sh [--quick]   (--quick skips the two firmware builds and ctest)
set -u
cd "$(dirname "$0")/../.."

QUICK=0
[ "${1:-}" = "--quick" ] && QUICK=1
LOG_DIR=build/dcna-verify
mkdir -p "$LOG_DIR"
declare -a NAMES RESULTS

run() {
  local name="$1"; shift
  local log="$LOG_DIR/$(echo "$name" | tr ' /' '__').log"
  if "$@" >"$log" 2>&1; then RESULTS+=("PASS"); else RESULTS+=("FAIL (xem $log)"); fi
  NAMES+=("$name")
  echo "[$name] $(tail -n 1 "$log")"
}

run "check_i18n" python3 scripts/dcna/check_i18n.py
run "pytest test/dcna" python3 -m pytest test/dcna -q
run "node flasher" node --test flasher/core.test.mjs
if command -v clang-format >/dev/null; then
  run "clang-format" bash -c 'git diff --name-only origin/m4p-custom -- "*.cpp" "*.h" | xargs -r clang-format --dry-run --Werror'
fi
if [ "$QUICK" = 0 ]; then
  run "ctest" bash -c 'cmake -S test -B build/test >/dev/null && cmake --build build/test -j2 >/dev/null && ctest --test-dir build/test -j2 --output-on-failure | tail -n 3'
  run "pio custom" bash -c 'DCNA_VERSION=${DCNA_VERSION:-0.0.0-dev} pio run -e metalio_eink4_plus_custom -j2 | grep -E "DCNA build version|Flash:|SUCCESS|FAILED|Error"'
  run "pio upstream" bash -c 'pio run -e metalio_eink4_plus -j2 | grep -E "Flash:|SUCCESS|FAILED|Error"'
  if [ -f .pio/build/metalio_eink4_plus_custom/firmware.bin ]; then
    size=$(stat -c %s .pio/build/metalio_eink4_plus_custom/firmware.bin)
    echo "firmware.bin: $size / 6553600 byte"
    [ "$size" -le 6553600 ] && { NAMES+=("app size $size B"); RESULTS+=("PASS"); } || { NAMES+=("app size $size B"); RESULTS+=("FAIL"); }
  fi
fi

echo
echo "| Kiểm tra | Kết quả |"
echo "|---|---|"
fail=0
for i in "${!NAMES[@]}"; do
  echo "| ${NAMES[$i]} | ${RESULTS[$i]} |"
  [[ "${RESULTS[$i]}" == PASS ]] || fail=1
done
exit $fail
