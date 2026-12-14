#!/usr/bin/env bash
# analyze-clobber.sh - read-only three-way conflict analysis for the 26 files
# that prepare-local-159.sh deliberately skipped.
#
#   base  = 158 tree index/revision (158 upstream + upstream migration patch)
#   ours  = overlay/<file>            (our local 158 customisation)
#   theirs= 159 tree <file>           (159 upstream + migration-159 patch)
#
# git merge-file computes what happens when our local customisation is
# replayed onto the 159 tree. Exit code = conflict count (0 = clean).
# Nothing in either source tree is modified; scratch files live under
# build-status/migration-159/.analysis.
set -uo pipefail

repo="D:/WorkBuddy/鸿蒙Chrome/chromium-hmos-158"
G158="//wsl$/Ubuntu/home/administrator/chromium-158/src/.git"
O="$repo/overlay"
T="//wsl$/Ubuntu/home/administrator/chromium-159/src"
list="$repo/build-status/migration-159/clobber-skipped.txt"
out="$repo/build-status/migration-159/clobber-analysis.txt"
tmp="$repo/build-status/migration-159/.analysis"
base_ref="03768130ff041b65ae5b9ec12e4f1902756ffb44"

mkdir -p "$tmp"
: > "$out"
printf '%-82s %6s %6s %6s %8s %8s %s\n' FILE OURS TREE BASE CONFL OADD 'DEL+ADD' >> "$out"
printf '%-82s %6s %6s %6s %8s %8s %s\n' ---- ---- ---- ---- ----- ---- ------- >> "$out"

while IFS= read -r f; do
  [ -z "$f" ] && continue
  cp "$O/$f" "$tmp/ours" 2>/dev/null || { printf '%-82s MISSING-OVERLAY\n' "$f" >> "$out"; continue; }
  cp "$T/$f" "$tmp/theirs" 2>/dev/null || { printf '%-82s MISSING-159TREE\n' "$f" >> "$out"; continue; }
  # Prefer index (158 upstream + migration patch), fall back to HEAD revision.
  if ! git --git-dir="$G158" show ":$f" > "$tmp/base" 2>/dev/null || [ ! -s "$tmp/base" ]; then
    git --git-dir="$G158" show "$base_ref:$f" > "$tmp/base" 2>/dev/null || { printf '%-82s MISSING-BASE\n' "$f" >> "$out"; continue; }
  fi
  sed -i 's/\r$//' "$tmp/ours" "$tmp/theirs" "$tmp/base" 2>/dev/null

  cp "$tmp/ours" "$tmp/merged"
  git merge-file -p "$tmp/merged" "$tmp/base" "$tmp/theirs" > "$tmp/result" 2>/dev/null
  conf=$?

  ol=$(wc -l < "$tmp/ours"); tl=$(wc -l < "$tmp/theirs"); bl=$(wc -l < "$tmp/base")
  oadd=$(git diff --no-index --numstat "$tmp/base" "$tmp/ours" 2>/dev/null | awk '{a+=$1;d+=$2} END{printf "%d/%d",a,d}')
  printf '%-82s %6s %6s %6s %8s %8s\n' "$f" "$ol" "$tl" "$bl" "$conf" "$oadd" >> "$out"
done < "$list"

echo "wrote $out"
