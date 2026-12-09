---
name: dcna-verify
description: Runs every DCNA check (UI strings, host tests, flasher tests, clang-format, ctest, both firmware builds, app size) and returns the results table for the report. Use before saying a task or phase is done, and after merging upstream. Don't use for a single quick test while coding.
---

# DCNA verify

1. Activate the PlatformIO venv in WSL: `source ~/.venv-pio/bin/activate` (see `docs/dcna/antigravity/MOI-TRUONG.md`).
2. Set the version if a release is being prepared: `export DCNA_VERSION=X.Y.Z` (otherwise `0.0.0-dev`).
3. Run `scripts/dcna/verify.sh`. While iterating you may use `scripts/dcna/verify.sh --quick` (skips ctest and builds), but the final run must be the full one.
4. Paste the printed table into the report unchanged. For every FAIL, open the log under `build/dcna-verify/`, fix the cause (TDD for code bugs), and run again.
5. Also record from `build/dcna-verify/pio_custom.log`: the `DCNA build version` line and the `Flash:` line. Compare the app size with the previous release (Releases page or `firmware/<ver>/manifest.json`) and report the difference in KB.

Expected: every row `PASS`, app ≤ 6 553 600 bytes, exit code 0.
