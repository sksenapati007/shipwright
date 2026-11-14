#!/usr/bin/env bash
# Copy Harbor, the Dock and their docs into a checkout of the public repo sksenapati007/shipwright-harbor, commit,
# and (with --push) push it. GitHub Pages then publishes https://sksenapati007.github.io/shipwright-harbor/.
#   scripts/publish_harbor.sh [--push] [DEST]     DEST defaults to ../shipwright-harbor (cloned when missing)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PUSH=0
if [ "${1:-}" = "--push" ]; then PUSH=1; shift; fi
DEST="${1:-$ROOT/../shipwright-harbor}"
REPO="https://github.com/sksenapati007/shipwright-harbor.git"

if [ ! -d "$DEST/.git" ]; then git clone "$REPO" "$DEST"; fi
cd "$DEST"
# Replace everything except .git with a fresh copy.
find . -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +
mkdir -p .github/workflows docs
rsync -a --exclude node_modules --exclude dist --exclude test-results --exclude playwright-report \
  "$ROOT/harbor/" harbor/
rsync -a --exclude __pycache__ --exclude .pytest_cache "$ROOT/dock/" dock/
rsync -a "$ROOT/docs/protocol/" docs/protocol/
rsync -a "$ROOT/docs/guides/" docs/guides/
cp "$ROOT/LICENSE" LICENSE
cp "$ROOT/publish/harbor-repo/NOTICE" NOTICE
cp "$ROOT/publish/harbor-repo/README.md" README.md
cp "$ROOT/publish/harbor-repo/pages.yml" .github/workflows/pages.yml
printf 'node_modules/\ndist/\ntest-results/\nplaywright-report/\n__pycache__/\n.pytest_cache/\n.DS_Store\n' > .gitignore

SRC="$(git -C "$ROOT" rev-parse --short HEAD)"
git add -A
if git diff --cached --quiet; then
  echo "publish_harbor: no change"
else
  git commit -q -m "Sync Harbor and Dock from Shipwright $SRC"
  echo "publish_harbor: committed $(git rev-parse --short HEAD) (from $SRC)"
fi
if [ "$PUSH" = 1 ]; then git push -u origin HEAD:main; fi
