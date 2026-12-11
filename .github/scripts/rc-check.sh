#!/usr/bin/env bash
# Decide whether upstream has brought enough changes for a new Picco
# release candidate, and write its release notes.
#
# Counts upstream (non-merge) commits that are not in the last
# automatic RC tag and touch the paths in .github/upstream-rc-paths.txt.
# Without an earlier RC tag, counting starts at the commit given in
# START (the branch before this sync).
#
# Env: UPSTREAM_REF, START, RC_THRESHOLD, FORCE_RC, RC_NOTES,
#      GITHUB_OUTPUT.
set -euo pipefail

: "${UPSTREAM_REF:?}" "${START:?}"
threshold=${RC_THRESHOLD:-5}
notes=${RC_NOTES:-rc-notes.md}
out=${GITHUB_OUTPUT:-/dev/null}

last=$(git tag --list 'v*-rc.*' --sort=-creatordate | head -n 1)
since=${last:-$START}
mapfile -t paths < <(grep -v '^[[:space:]]*\(#\|$\)' .github/upstream-rc-paths.txt)

log=$(git log --no-merges --format='%h%x09%s' "$UPSTREAM_REF" "^$since" -- "${paths[@]}")
count=0
[ -z "$log" ] || count=$(printf '%s\n' "$log" | wc -l)
echo "count=$count" >> "$out"
echo "last=$last" >> "$out"
echo "$count relevant upstream commit(s) since ${last:-${START:0:9}} (threshold $threshold)."

if [ "$count" -lt "$threshold" ] && [ "${FORCE_RC:-false}" != true ]; then
  echo "due=false" >> "$out"
  exit 0
fi
echo "due=true" >> "$out"

formats='\b(epub|fb2|txt|xtc|pdf|font|glyph|render|hyphen|css|image|bmp|png|jpe?g|gif|chapter|toc|page|layout|text|book|reader)'
picco='\b(perf|picco|esp32-s3|s3|psram|memory|heap|cache|speed|refresh|touch|gt911|ssd1677|ssd2677|frontlight|battery|sleep|wake|sdmmc)\b'
section() {
  local title=$1 lines=$2
  [ -n "$lines" ] || return 0
  echo "### $title"
  printf '%s\n' "$lines" | awk -F'\t' '{ print "- `" $1 "` " $2 }'
  echo
}
fmt=$(printf '%s\n' "$log" | grep -iE "$formats" || true)
rest=$(printf '%s\n' "$log" | grep -viE "$formats" || true)
dev=$(printf '%s\n' "$rest" | grep -iE "$picco" || true)
other=$(printf '%s\n' "$rest" | grep -viE "$picco" || true)
{
  echo "Automatic release candidate for the Picco, built from \`develop\`"
  echo "after merging upstream. $count upstream change(s) since"
  echo "${last:+the last candidate, \`$last\`}${last:-the previous sync}."
  echo
  section "Reading and formats" "$fmt"
  section "Picco and performance" "$dev"
  section "Other" "$other"
  echo "Flash it with the stock web flasher's OTA update mode, or"
  echo "\`pio run -e picco -t upload\`. Test it on the device before"
  echo "promoting it to a release."
} > "$notes"
