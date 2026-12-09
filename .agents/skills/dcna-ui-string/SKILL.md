---
name: dcna-ui-string
description: Adds or changes a user-facing string for a DCNA feature on the device (English + Vietnamese I18n keys, glossary, length and style checks). Use whenever DCNA C++ code needs text on screen. Don't use for upstream CrossPoint strings or for the web flasher text.
---

# Add a DCNA UI string

1. Search first: `grep -n '"<meaning>"' lib/I18n/translations/vietnamese.yaml`. If an existing key already says it (`STR_STATE_ON`, `STR_STATE_OFF`, `STR_CONFIRM`, `STR_CANCEL`, `STR_BACK`, `STR_RETRY`, `STR_LOADING`, `STR_CONNECTING`, `STR_SYNC_PROGRESS`, `STR_LINE_SPACING`, ...), reuse it.
2. Name the key `STR_DCNA_<AREA>_<THING>` in upper snake case, e.g. `STR_DCNA_MARGIN_H`, `STR_DCNA_LIGHTS_TITLE`. Messages longer than a label end in `_MSG`, `_HINT` or `_HELP`.
3. Write the Vietnamese text following `docs/dcna/THUAT-NGU.md`: sentence case, label ≤ 24 characters if possible (hard limit 40), `...` not `…`, errors say what happened and what to do.
4. Write a natural English equivalent (not a word-by-word translation).
5. Add the key to `lib/I18n/translations/english.yaml` and `vietnamese.yaml` in the place the file's own ordering convention expects (read `.agents/rules/generated-files-cache.md#translation-workflow`). Do not touch other languages: CrossPoint falls back to English.
6. Run `python3 scripts/dcna/check_i18n.py` → `0 lỗi`. Build once so `scripts/gen_i18n.py` regenerates the string table.
7. In code use `tr(STR_DCNA_...)` / `I18N.get(StrId::STR_DCNA_...)` like the surrounding code; never a string literal.
8. If unsure about the wording, ask subagent `dcna-vi-editor` with the key, both texts and where it appears on screen.
