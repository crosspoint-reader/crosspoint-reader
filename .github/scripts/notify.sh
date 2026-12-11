#!/usr/bin/env bash
# Tell the owner something needs a look: add the body to the run
# summary, then open or update an issue with the given title. Issues
# are off in many forks, so without them the step fails instead, which
# marks the run red and sends GitHub's failed-run notification.
#
# Usage: notify.sh TITLE BODY_FILE   (needs GH_TOKEN, issues: write)
# NOTIFY_MODE=edit replaces an open issue's body instead of commenting.
set -euo pipefail

title=$1
body=$2
cat "$body" >> "${GITHUB_STEP_SUMMARY:-/dev/null}"

if [ "$(gh api "repos/$GITHUB_REPOSITORY" --jq .has_issues)" != true ]; then
  echo "::error title=$title::Issues are off in this repository, so the details are in this run's summary."
  exit 1
fi

number=$(gh issue list --state open --search "\"$title\" in:title" \
  --json number --jq '.[0].number // empty')
if [ -n "$number" ] && [ "${NOTIFY_MODE:-comment}" = edit ]; then
  gh issue edit "$number" --body-file "$body"
  echo "Updated issue #$number"
elif [ -n "$number" ]; then
  gh issue comment "$number" --body-file "$body"
  echo "Commented on issue #$number"
else
  gh issue create --title "$title" --body-file "$body"
fi
