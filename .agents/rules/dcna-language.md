---
trigger: glob
globs: "lib/I18n/translations/*.yaml, flasher/*.html, flasher/*.js, docs/dcna/**/*.md"
description: "Vietnamese wording, glossary and UI copy style for DCNA strings, the web flasher and user docs."
---

# DCNA language rules

Apply when editing translations, the web flasher or `docs/dcna/`.

@[Thuật ngữ và văn phong](../../docs/dcna/THUAT-NGU.md)

## Checks
- After changing `english.yaml` or `vietnamese.yaml`, run `python3 scripts/dcna/check_i18n.py`. It must print `0 lỗi`.
- Add only `STR_DCNA_*` keys. Never edit or reword upstream keys (they belong to CrossPoint's translators).
- Reuse existing keys where the meaning is the same: `STR_STATE_ON`, `STR_STATE_OFF`, `STR_CONFIRM`, `STR_CANCEL`, `STR_BACK`, `STR_RETRY`, `STR_LOADING`, `STR_CONNECTING`.
- Every Vietnamese string must read naturally to a Vietnamese reader. Do not translate word by word from English; ask subagent `dcna-vi-editor` when unsure.
