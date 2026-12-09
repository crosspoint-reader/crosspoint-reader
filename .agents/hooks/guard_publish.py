#!/usr/bin/env python3
"""Antigravity PreToolUse hook (run_command): publishing needs the owner, history loss is blocked.

Reads the hook payload (JSON) on stdin and prints a JSON decision on stdout:
  {}                                   allow
  {"decision": "ask", "reason": ...}   ask the owner first (push, tag, release, PR)
  {"decision": "deny", "reason": ...}  block (force push, hard reset to remote, deleting branches, rm -rf of / or ~)
The payload shape is not relied on: every string in it is scanned.
"""

import json
import re
import sys

DENY = [
    (r"\bgit\b[^;&|\n]*\bpush\b[^;&|\n]*(--force\b|--force-with-lease\b|\s-f\b)", "Force push bị cấm trong dự án DCNA."),
    (r"\bgit\b[^;&|\n]*\breset\s+--hard\s+(origin|upstream)/", "Reset --hard về remote bị cấm; dùng nhánh mới."),
    (r"\bgit\b[^;&|\n]*\bbranch\s+-D\b", "Xóa nhánh bắt buộc (-D) bị cấm."),
    (r"\brm\s+-[a-zA-Z]*r[a-zA-Z]*f?[a-zA-Z]*\s+(/|~/?)(\s|$)", "Xóa thư mục gốc hoặc thư mục nhà bị cấm."),
]
ASK = [
    (r"\bgit\b[^;&|\n]*\bpush\b(?![-\w.])", "Đẩy code lên GitHub cần chủ dự án đồng ý (QUY-TAC-CHUNG mục 2)."),
    (r"\bgit\b[^;&|\n]*\btag\b(?![-\w.])", "Tạo tag cần chủ dự án đồng ý."),
    (r"\bgh\s+(release|pr)\b", "Tạo release hoặc PR cần chủ dự án đồng ý."),
]


def _strings(node):
    if isinstance(node, str):
        yield node
    elif isinstance(node, dict):
        for value in node.values():
            yield from _strings(value)
    elif isinstance(node, list):
        for value in node:
            yield from _strings(value)


def decide(payload: str) -> dict:
    try:
        data = json.loads(payload)
    except (json.JSONDecodeError, TypeError):
        return {}
    text = "\n".join(_strings(data))
    for pattern, reason in DENY:
        if re.search(pattern, text):
            return {"decision": "deny", "reason": reason}
    for pattern, reason in ASK:
        if re.search(pattern, text):
            return {"decision": "ask", "reason": reason}
    return {}


if __name__ == "__main__":
    print(json.dumps(decide(sys.stdin.read()), ensure_ascii=False))
