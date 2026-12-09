---
trigger: glob
globs: "flasher/**"
description: "Style and safety rules for the DCNA web flasher page."
---

# DCNA web flasher rules

- Keep the existing look: tokens in `flasher/style.css` (`--ink`, `--muted`, `--line`, `--paper`, `--card`, `--accent`, `--ok`, `--fail`), cards with 10 px radius, system font. No new colours, fonts or frameworks.
- All text in Vietnamese, following `docs/dcna/THUAT-NGU.md`. Every error says what happened and what to do next.
- Safety order must not change: check chip → download and verify every file (SHA-256) → erase (full install only) → write with MD5 check. Any new action adds a test in `flasher/core.test.mjs` first.
- Pure logic stays in `flasher/core.js` (no DOM, no Web Serial). `app.js` only wires UI and esptool-js.
- No CDN at runtime: libraries are bundled into `flasher/vendor/` by `npm run vendor`.
- Build text with DOM APIs (`textContent`), not `innerHTML`, for anything that comes from release data.
- Check the page in Chrome at 900 px and 400 px wide, and in a browser without Web Serial (it must show the "not supported" card).
