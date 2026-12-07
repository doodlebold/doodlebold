#!/usr/bin/env bash
# Writes a published release's version to VERSION and opens a pull request with it, so builds that aren't releases name it
# without asking git. The default branch takes changes only through pull requests (its ruleset), and the workflow's token can't
# bypass that on a repository a user owns, so the change waits there to be merged.
# Usage: ci/record-release-version.sh <tag>, run in a checkout of the branch to write to, with GH_TOKEN set.
set -euo pipefail
cd "$(dirname "$0")/.."

version="${1#v}"
current="$(head -n 1 VERSION)"
# Only forward: a fix released for an older version mustn't make newer work look older.
if [ "$(printf '%s\n%s\n' "$current" "$version" | sort -V | tail -n 1)" = "$current" ]; then
  echo "VERSION is $current already, not older than $version"
  exit 0
fi

base="$(git rev-parse --abbrev-ref HEAD)"
branch="record-version-$version"
# [skip ci] in the title, which a merge or squash commit takes as its message: only VERSION changes, which needs no full checks.
title="Set VERSION to $version, released as $1 [skip ci]"

echo "$version" > VERSION
git config user.name "github-actions[bot]"
git config user.email "41898282+github-actions[bot]@users.noreply.github.com"
git switch -c "$branch"
git commit -m "$title" VERSION
git push --force origin "$branch"  # the branch is this script's own: a re-run replaces it

if [ -n "$(gh pr list --head "$branch" --base "$base" --state open --json number --jq '.[].number')" ]; then
  echo "A pull request from $branch is open already"
  exit 0
fi
if ! gh pr create --base "$base" --head "$branch" --title "$title" \
  --body "Release $1 is published. Builds that aren't releases take their version from VERSION (cmake/Version.cmake)."; then
  echo "::error::$branch is pushed, but no pull request could be opened. Settings › Actions › General must allow GitHub Actions to create pull requests; or open one from $branch by hand."
  exit 1
fi
