#!/usr/bin/env bash
# Full 159 engine build inside WSL, modelled on build-158-now.sh.
#
# Scope: compile only (gn gen + ninja for the 3 engine targets). Staging and
# HAP packaging are deliberately NOT here yet: the 26 clobber files must be
# re-anchored and the ArkTS shell aligned to the 159 engine contract first.
# A separate build-stage-159.sh / package-159-hap.cmd will be added then.
#
# Prereqs:
#   - prepare-local-159.sh has produced /home/administrator/chromium-159/src
#     at the pinned revision with migration + incremental patches applied.
#   - reanchor patches (if any) have been applied by the operator.
#
# NOTE: keep ALL comments and echo text ASCII. WSL bash under a non-UTF-8
# locale has been observed to mis-parse multi-byte chars in scripts.
set -uo pipefail

export PATH="${CHROMIUM_159_ROOT:-/home/administrator/chromium-159}/depot_tools:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:/usr/games"
export DEPOT_TOOLS_METRICS=0
SRC_ROOT="${CHROMIUM_159_ROOT:-/home/administrator/chromium-159}/src"
if [[ ! -d "$SRC_ROOT" ]]; then
  echo "ERROR: 159 source tree not found: $SRC_ROOT" >&2
  echo "       Run the one-click prepare .cmd first." >&2
  exit 3
fi
cd "$SRC_ROOT" || exit 3

# Fail fast if the tree is not pinned. A stale 158/foreign tree would
# otherwise build a wrong-version .so for 25 minutes before dying at link.
EXPECTED_REV=ae6123d9913418135bb46a44cb8ceaea1f626601
ACTUAL_REV="$(git rev-parse HEAD 2>/dev/null)"
if [[ "$ACTUAL_REV" != "$EXPECTED_REV" ]]; then
  echo "ERROR: src HEAD=$ACTUAL_REV, expected $EXPECTED_REV." >&2
  echo "       Run scripts/prepare-local-159.sh first." >&2
  exit 3
fi

# overlay/ohos_nweb, ohos_build, ohos_glue are git symlinks (mode 120000),
# but core.symlinks=false degrades them to plain text files holding the link
# target. GN needs //ohos_nweb/src/aura_shell/BUILD.gn, so heal them here.
for link in ohos_nweb:arkweb/ohos_nweb ohos_build:arkweb/build ohos_glue:arkweb/glue; do
  name=${link%%:*}
  target=${link#*:}
  if [[ -L "$name" ]]; then
    continue
  fi
  if [[ -f "$name" && ! -d "$name" && "$(cat "$name")" == "$target" ]]; then
    echo "=== [build-159-now] heal symlink: $name -> $target ==="
    rm -f "$name" || exit 6
    ln -s "$target" "$name" || exit 6
  elif [[ -e "$name" ]]; then
    echo "WARNING: $name exists but is not the expected link-target text; check manually" >&2
  else
    echo "=== [build-159-now] create symlink: $name -> $target ==="
    ln -s "$target" "$name" || exit 6
  fi
done

# Use in-tree ELF binaries directly, bypassing depot_tools wrappers (same as
# 158: this depot_tools was never bootstrapped, wrappers fail immediately).
GN_BIN=buildtools/linux64/gn
NINJA_BIN=third_party/ninja/ninja
for bin in "$GN_BIN" "$NINJA_BIN"; do
  if [[ ! -f "$bin" ]]; then
    echo "Missing binary: $bin (run prepare-local-159.sh runhooks first)" >&2
    exit 5
  fi
  [[ -x "$bin" ]] || chmod +x "$bin"
done

out=out/plan_kirin_pc
[[ -f "$out/args.gn" ]] || { echo "ERROR: no $out/args.gn" >&2; exit 4; }

# gn gen when build.ninja is absent or args.gn changed.
if [[ ! -f "$out/build.ninja" || "$out/args.gn" -nt "$out/build.ninja" ]]; then
  if [[ -f "$out/build.ninja" ]]; then
    echo "=== [build-159-now] args.gn changed, re-running gn gen $out ==="
  else
    echo "=== [build-159-now] build.ninja missing, running gn gen $out ==="
  fi
  "./$GN_BIN" gen "$out" > "$out/gn-gen.log" 2>&1
  gn_rc=$?
  cat "$out/gn-gen.log"
  if [[ $gn_rc -ne 0 ]]; then
    echo "gn gen failed (see $out/gn-gen.log), aborting build" >&2
    echo "EXIT=$gn_rc"
    exit $gn_rc
  fi
  echo "=== gn gen done, starting build ==="
fi

# Rotate previous build log.
if [[ -s "$out/build.log" ]]; then
  stamp=$(date +%Y%m%d-%H%M%S)
  mv "$out/build.log" "$out/build.log.$stamp" || exit 7
  echo "=== [build-159-now] previous log saved as $out/build.log.$stamp ==="
fi

export NINJA_STATUS='[%f/%t] '
echo "=== [build-159-now] Build starting (log: $out/build.log) ==="
set -o pipefail
"./$NINJA_BIN" -j 8 -C "$out" libweb_engine web_render libnweb_render 2>&1 | tee "$out/build.log"
rc=${PIPESTATUS[0]}
echo
echo "=== [build-159-now] Build finished, exit $rc (full log: $out/build.log) ==="
if [[ $rc -ne 0 ]]; then
  echo "--- Error summary (FAILED / error lines, max 40) ---"
  grep -nE "FAILED:|error:|fatal error:|ninja: error" "$out/build.log" 2>/dev/null | head -40
fi
echo "EXIT=$rc"
exit $rc
