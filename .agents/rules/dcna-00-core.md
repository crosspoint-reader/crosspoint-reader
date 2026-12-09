---
trigger: always_on
description: "DCNA fork core rules: language, scope, branches, TDD, verification and owner approval for the Metalio E-Ink4-Plus custom firmware."
---

# DCNA fork — core rules (always on)

This repository is the DCNA fork of CrossPoint (`tuongsupra/crosspoint-reader`, branch `m4p-custom`) for one Metalio E-Ink4-Plus (ESP32-S31). The owner is not a professional programmer.

## Language
- Talk to the owner, write plans, reports and user docs in **Vietnamese**. Follow `docs/dcna/THUAT-NGU.md` for every Vietnamese word shown to users.
- Write code, code comments, commit messages and key names in **English**.
- User-facing text on the device goes through I18n only (`lib/I18n/translations/english.yaml` + `vietnamese.yaml`, keys `STR_DCNA_*`). Use skill `dcna-ui-string`.

## Source of truth
1. Approved design: `docs/superpowers/specs/2026-12-09-crosspoint-m4p-custom-design.md`.
2. Phase pack in `docs/dcna/antigravity/` (QUY-TAC-CHUNG.md, BOI-CANH.md, the phase folder).
3. CrossPoint's own guide `AGENTS.md`. Its topic rules in `.agents/rules/*.md` (architecture-hal, coding-standards, environment, generated-files-cache, git-workflow, hardware-resources, testing-debugging, ui-activities) have **no frontmatter**, so Antigravity does not load them by itself: open the file the AGENTS.md table points to before changing that kind of code.

## Scope and code placement
- Do only what the current phase asks. Report other problems; do not fix them.
- New code in new files (`src/dcna/`, `src/activities/tuya/`, `lib/Epub/Epub/LineGuide.*`, `scripts/dcna/`). Upstream files get short hooks only (≤ 30 lines per file), behaviour changes inside `#if CUSTOM_DCNA_FEATURES`.
- Build env `metalio_eink4_plus_custom` is ours; `metalio_eink4_plus` must keep building and behaving as upstream.
- Justify every new heap allocation (size, lifetime, failure path). Never log Wi-Fi passwords, tokens or Tuya secrets.

## Workflow
- Branch `dcna/phase-N` from `origin/m4p-custom`. Small commits, English messages (`feat(dcna): …`).
- TDD: write the test, run it and see it fail for the right reason, then code. Logic that touches hardware or drawing is split into pure functions that are tested.
- Before saying "done": run skill `dcna-verify` (`scripts/dcna/verify.sh`) and paste its table. Then ask subagent `dcna-reviewer` to review the diff, and `dcna-vi-editor` if Vietnamese text changed.
- Finish every phase with skill `dcna-report`.

## Machine limits (WSL on the owner's PC)
- Run heavy commands **one at a time**, never in parallel: `pio run`, `pio pkg install`, `cmake --build`, `ctest`, `npm ci`. Wait for one to finish before starting the next.
- Always cap parallel jobs: `pio run ... -j2`, `cmake --build build/test -j2`, `ctest -j2`. Unbounded `-j` runs WSL out of memory and kills the Antigravity server ("Lost connection to the language server").
- If the connection drops: stop, ask the owner to check `docs/dcna/antigravity/MOI-TRUONG.md` section 9, then resume from the last finished step.

## Owner approval (never on your own)
- `git push`, tags, GitHub releases, PRs, repo settings, flashing the device. A hook (`.agents/hooks.json`) asks the owner on push/tag/release and blocks force push, hard reset to remote and branch deletion.
- Stop and ask when the next step cannot be undone, or when every option is a guess.
