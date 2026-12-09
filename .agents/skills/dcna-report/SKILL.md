---
name: dcna-report
description: Writes the end-of-phase report for the DCNA owner in Vietnamese, with real command output as evidence, the decisions taken, the self-review and the device test script. Use when a phase (or a fix round) is finished. Don't use for progress chatter between tasks.
---

# DCNA phase report

1. Use the template `docs/dcna/antigravity/MAU-BAO-CAO.md` exactly; write in Vietnamese following `docs/dcna/THUAT-NGU.md`.
2. Section 2 (evidence) is the table printed by skill `dcna-verify`, plus for every new test: its name, the failing output seen before the code, and the passing run.
3. Section 3 lists every decision you took that the plan or the design did not fix: decision, reason, cost if wrong. Do not hide deviations.
4. Section 4 is the self-review in 4 angles (correctness, memory/embedded, architecture/upstream merge, strings/docs) and the result of subagent `dcna-reviewer` (and `dcna-vi-editor` when text changed): each finding and what you did about it.
5. Section 5 tells the owner exactly what to do next, numbered, with expected results. Copy section B of the phase `KIEM-TRA.md` and add any checks your changes need (new setting names, new messages).
6. Never write "should work" or "probably": state only what a command output proves; say plainly what can only be checked on the device.
7. Numbers with units (KB, ms, s, %).
