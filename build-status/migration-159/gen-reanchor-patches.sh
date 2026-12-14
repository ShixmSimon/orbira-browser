#!/usr/bin/env bash
# gen-reanchor-patches.sh - generate reanchor patches for the 14 files that
# carry real local customisation (B class: clean 3-way, C class: conflicts).
#
#   base  = 158 tree index (158 upstream + upstream migration patch)
#   ours  = overlay/<file>            (local 158 customisation)
#   theirs= 159 tree <file>           (159 upstream + migration-159 patch)
#   merged= 3-way merge, --theirs resolves any conflict in favour of 159
#
# Reanchor patch = diff(theirs -> merged): applying to the 159 tree yields
# BOTH 159 upstream evolution AND our local customisation. For C class
# conflicts --theirs means 159 wins, so no stale 158 API code is reintroduced.
#
# Output: build-status/migration-159/reanchor-patches/<NN>-<basename>.patch
#         + combined 14-files.patch + 00-manifest.txt
# NOTHING is applied to either source tree; patches are for review only.
set -uo pipefail

repo="D:/WorkBuddy/鸿蒙Chrome/chromium-hmos-158"
G158="//wsl$/Ubuntu/home/administrator/chromium-158/src/.git"
O="$repo/overlay"
T="//wsl$/Ubuntu/home/administrator/chromium-159/src"
analysis="$repo/build-status/migration-159/clobber-analysis.txt"
outdir="$repo/build-status/migration-159/reanchor-patches"
tmp="$repo/build-status/migration-159/.analysis"

mkdir -p "$outdir" "$tmp"
rm -f "$outdir"/*.patch "$outdir/00-manifest.txt"
: > "$outdir/00-manifest.txt"
: > "$outdir/14-files.patch"

# clobber-analysis.txt columns: FILE OURS TREE BASE CONFL OADD  (6 cols, 2 header rows)
i=0
while read -r f ol tl bl conf oadd; do
  case "$f" in ""|FILE|----) continue;; esac
  if [ "$conf" = "0" ]; then
    [ "$oadd" = "0/0" ] && continue          # A class: no local change
    cls=B
  else
    cls=C
  fi
  i=$((i+1))
  n=$(printf '%02d' "$i")
  cp "$O/$f" "$tmp/ours" 2>/dev/null || { echo "MISSING overlay $f"; continue; }
  cp "$T/$f" "$tmp/theirs" 2>/dev/null || { echo "MISSING 159tree $f"; continue; }
  git --git-dir="$G158" show ":$f" > "$tmp/base" 2>/dev/null || { echo "MISSING base $f"; continue; }
  sed -i 's/\r$//' "$tmp/ours" "$tmp/theirs" "$tmp/base" 2>/dev/null

  cp "$tmp/ours" "$tmp/merged"
  git merge-file --theirs "$tmp/merged" "$tmp/base" "$tmp/theirs" 2>/dev/null
  mrc=$?

  # git diff --no-index has no --label in this build; rewrite the two path
  # header lines so the patch applies with -p1 against the real repo path.
  git -c core.autocrlf=false diff --no-index "$tmp/theirs" "$tmp/merged" 2>/dev/null \
    | sed -e "1,2s|.*diff --git.*|diff --git a/$f b/$f|" \
          -e "s|^--- .*|--- a/$f|" \
          -e "s|^+++ .*|+++ b/$f|" > "$outdir/$n-$(basename "$f").patch"
  dlines=$(wc -l < "$outdir/$n-$(basename "$f").patch")
  echo "$n [$cls] conf=$conf local_add_del=$oadd merge_rc=$mrc patch_lines=$dlines  $f" >> "$outdir/00-manifest.txt"
  cat "$outdir/$n-$(basename "$f").patch" >> "$outdir/14-files.patch"
done < "$analysis"

echo "generated $i patches in $outdir"
