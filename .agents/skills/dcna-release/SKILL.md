---
name: dcna-release
description: Prepares and (after the owner says "push") publishes a DCNA firmware release through GitHub Actions — CHANGELOG entry, user guide update, merge to m4p-custom, push, watching the workflow and checking the web flasher. Use at the end of a phase. Don't use to push work in progress.
---

# DCNA release

## Prepare (no approval needed)
1. Skill `dcna-verify` passes with `DCNA_VERSION=X.Y.Z`.
2. Add `## X.Y.Z` at the top of `docs/dcna/CHANGELOG.md` (below the intro), Vietnamese bullets written for the owner (what changed on the device, not code names). Version must be newer than the latest on the flasher.
3. Say in the entry whether the owner must use **Cập nhật** (normal) or **Cài đầy đủ** (when bootloader or partitions changed; the flasher blocks Cập nhật then).
4. Update `docs/dcna/HUONG_DAN.md` for any new or changed feature (where the setting is, what to expect).
5. Commit `docs(dcna): release X.Y.Z notes`.

## Publish (only after the owner writes "push")
1. `git switch m4p-custom && git pull --ff-only && git merge --no-ff dcna/phase-N -m "Merge phase N (X.Y.Z)"`.
2. `git push origin m4p-custom` (the hook will ask the owner to confirm).
3. Watch: `gh run list --workflow dcna-release.yml -L 3`, `gh run watch <id>`. On failure: `gh run view <id> --log-failed`, fix with TDD on the phase branch, ask again before pushing.
4. Check: release `dcna-vX.Y.Z` exists with 2 assets; `https://tuongsupra.github.io/crosspoint-reader/` lists X.Y.Z first; SHA-256 of `firmware.bin` in the release equals `firmware/X.Y.Z/manifest.json`.
5. Tell the owner in Vietnamese: the flasher link, which button to use, and point to the phase `KIEM-TRA.md` section B.
