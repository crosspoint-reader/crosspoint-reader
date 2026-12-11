#!/usr/bin/env bash
# Merge the upstream branch into the checked-out branch, keeping this
# fork's changes wherever the two sides collide:
#   - conflicting hunks keep our lines (git merge -X ours),
#   - a file this fork deleted stays deleted,
#   - any other conflicted file keeps our version whole.
# Non-conflicting upstream changes come in as usual.
#
# Upstream changes to paths in .github/upstream-ignore.txt are dropped,
# so parts this fork removed stay removed. Without
# KEEP_UPSTREAM_WORKFLOWS=true, .github/workflows is dropped too: the
# default GITHUB_TOKEN may not push workflow changes, and this fork
# keeps its own CI. Dropped paths are listed in the report.
#
# Env: UPSTREAM_URL, UPSTREAM_BRANCH, SYNC_REPORT (Markdown output),
#      GITHUB_OUTPUT (step outputs), KEEP_UPSTREAM_WORKFLOWS.
set -euo pipefail

: "${UPSTREAM_URL:?}" "${UPSTREAM_BRANCH:?}"
report=${SYNC_REPORT:-sync-report.md}
out=${GITHUB_OUTPUT:-/dev/null}
theirs="upstream/$UPSTREAM_BRANCH"

git remote get-url upstream >/dev/null 2>&1 || git remote add upstream "$UPSTREAM_URL"
git fetch --quiet --no-tags upstream "$UPSTREAM_BRANCH"
base=$(git rev-parse HEAD)
head=$(git rev-parse "$theirs")
{
  echo "base=$base"
  echo "upstream=$head"
} >> "$out"

count=$(git rev-list --count --no-merges "HEAD..$theirs")
if [ "$count" -eq 0 ]; then
  echo "changed=false" >> "$out"
  echo "Already in step with $theirs (${head:0:9})."
  exit 0
fi

git merge --no-ff --no-commit -X ours "$theirs" >/dev/null 2>&1 || true

resolved=()
while IFS= read -r path; do
  [ -n "$path" ] || continue
  ours=$(git ls-files --stage -- "$path" | awk '$3 == 2 { print $1 " " $2 }')
  if [ -n "$ours" ]; then
    read -r mode sha <<< "$ours"
    git update-index --cacheinfo "$mode,$sha,$path"
    [ "$mode" = 160000 ] || git checkout -- "$path"
    resolved+=("$path: kept ours")
  else
    git rm --quiet --cached --ignore-unmatch -- "$path"
    rm -rf -- "$path"
    resolved+=("$path: kept deleted")
  fi
done < <(git diff --name-only --diff-filter=U)

if [ -n "$(git diff --name-only --diff-filter=U)" ]; then
  echo "::error::Unresolved conflicts remain after keeping our side"
  git diff --name-only --diff-filter=U
  exit 1
fi

# Paths this fork never takes from upstream: .github/upstream-ignore.txt
# (git pathspecs, one per line) and, without KEEP_UPSTREAM_WORKFLOWS,
# .github/workflows.
ignore=()
if [ -f .github/upstream-ignore.txt ]; then
  mapfile -t ignore < <(grep -v '^[[:space:]]*\(#\|$\)' .github/upstream-ignore.txt)
fi
[ "${KEEP_UPSTREAM_WORKFLOWS:-false}" = true ] || ignore+=(.github/workflows)

skipped=()
if [ ${#ignore[@]} -gt 0 ]; then
  while IFS= read -r path; do
    [ -n "$path" ] || continue
    if git cat-file -e "$base:$path" 2>/dev/null; then
      git checkout "$base" -- "$path"
    else
      git rm --quiet --force -- "$path"
    fi
    skipped+=("$path")
  done < <(git diff --cached --name-only "$base" -- "${ignore[@]}")
fi

message=$(mktemp)
{
  echo "chore: Merge upstream $UPSTREAM_BRANCH"
  echo
  echo "Brings in $count upstream commit(s) up to ${head:0:9}."
  if [ ${#resolved[@]} -gt 0 ]; then
    echo
    echo "Conflicts resolved in favour of this fork:"
    printf -- '- %s\n' "${resolved[@]}"
  fi
  if [ ${#skipped[@]} -gt 0 ]; then
    echo
    echo "Upstream changes left out (ignored paths):"
    printf -- '- %s\n' "${skipped[@]}"
  fi
} > "$message"
git commit --quiet --no-verify -F "$message"
rm -f "$message"

{
  echo "changed=true"
  echo "count=$count"
  echo "merged=$(git rev-parse HEAD)"
} >> "$out"

{
  echo "Merged **$count** upstream commit(s) from \`$UPSTREAM_URL\` up to \`${head:0:9}\`."
  echo
  echo "### Upstream commits"
  # shellcheck disable=SC2016
  git log --no-merges --format='- `%h` %s (%an)' "$base..$head"
  if [ ${#resolved[@]} -gt 0 ]; then
    echo
    echo "### Conflicts resolved in favour of this fork"
    printf -- '- %s\n' "${resolved[@]}"
  fi
  if [ ${#skipped[@]} -gt 0 ]; then
    echo
    echo "### Upstream changes left out (ignored paths)"
    printf -- '- %s\n' "${skipped[@]}"
  fi
} > "$report"
