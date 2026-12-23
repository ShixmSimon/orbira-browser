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

# Bottom-crop engine fix (carried from 155/158). Upstream's
# GetOhosReservedHeight() returns { DoBrowserControlsShrinkRendererSize() ?
# controls : 0, true }: while browser controls are shown the renderer still
# shrinks, so the page jumps and a bottom strip appears/disappears. We force
# {0, true} so the page always lays out at full height. prepare-local-159.sh
# and any re-anchor restore the upstream version, so reapply idempotently
# before EVERY build (same as build-158-now.sh).
RWHV=content/browser/renderer_host/render_widget_host_view_aura.cc
UPSTREAM_RET='return {view->DoBrowserControlsShrinkRendererSize() ? controls : 0, true};'
FIXED_RET='return {0, true};  // [155 port] keep renderer full height, no bottom reserved strip'
if [[ -f "$RWHV" ]] && grep -qF "$UPSTREAM_RET" "$RWHV"; then
  echo "=== [build-159-now] apply bottom-crop reserved-height fix ==="
  sed -i "s|$UPSTREAM_RET|$FIXED_RET|" "$RWHV" || exit 8
  grep -qF "$FIXED_RET" "$RWHV" || { echo "bottom-crop fix did not apply" >&2; exit 8; }
elif [[ -f "$RWHV" ]] && ! grep -qF "$FIXED_RET" "$RWHV"; then
  echo "WARNING: $RWHV has an unexpected GetOhosReservedHeight; check manually" >&2
fi

# Pin DoBrowserControlsShrinkRendererSize to SHRINK_RENDERER (false = known
# baseline; true was tried on 12-23 for 100vh bottom clipping and failed:
# CSS innerHeight follows viewH - bottom + top, not this delegate, and true
# made the probe see scrollable=1 and unpin). Idempotent and re-prepare safe.
SHRINK_RENDERER=false
DEL=chrome/browser/ui/browser_web_contents_delegate/browser_web_contents_delegate.cc
UPSTREAM_RET='return !chrome::ohos::AreAuraShellBrowserControlsHidden(contents);'
if [[ -f "$DEL" ]]; then
  if grep -qF "$UPSTREAM_RET" "$DEL"; then
    echo "=== [build-159-now] pin DoBrowserControlsShrinkRendererSize to $SHRINK_RENDERER ==="
    sed -i "s|$UPSTREAM_RET|return $SHRINK_RENDERER;|" "$DEL" || exit 9
  fi
  python3 - "$DEL" "$SHRINK_RENDERER" <<'PY' || exit 9
import re, sys
p, want = sys.argv[1], sys.argv[2]
s = open(p, encoding='utf-8').read()
pat = re.compile(
    r'(if \(chrome::ohos::GetAuraShellTopControlsHeight\(\s*'
    r'window_->GetNativeWindow\(\)\) > 0\) \{\s*)return (true|false);(\s*\})')
changed = [False]
def repl(m):
    changed[0] = (m.group(2) != want)
    return m.group(1) + 'return ' + want + ';' + m.group(3)
t, n = pat.subn(repl, s, count=1)
if n and changed[0]:
    open(p, 'w', encoding='utf-8', newline='\n').write(t)
    print('=== [build-159-now] pin DoBrowserControlsShrinkRendererSize to ' + want + ' ===')
PY
fi

# Count inner overflow containers in the scrollable probe (idempotent).
POS=chrome/browser/ui/ohos/shell_page_position_ohos.cc
OLD_SCROLL='        return (h - v > 24) ? 1 : 0;'
if [[ -f "$POS" ]] && grep -qF "$OLD_SCROLL" "$POS"; then
  echo "=== [build-159-now] extend scrollable probe to inner containers ==="
  python3 - "$POS" <<'PY' || exit 10
import sys
p=sys.argv[1]
s=open(p,encoding='utf-8').read()
old="""        var h = Math.max(de ? de.scrollHeight : 0, b ? b.scrollHeight : 0);
        var v = window.innerHeight || (de ? de.clientHeight : 0);
        return (h - v > 24) ? 1 : 0;"""
new="""        var h = Math.max(de ? de.scrollHeight : 0, b ? b.scrollHeight : 0);
        var v = window.innerHeight || (de ? de.clientHeight : 0);
        if (h - v > 24) { return 1; }
        var cr = continuationScrollRoot();
        if (cr && cr !== de && cr !== b &&
            cr.scrollHeight - cr.clientHeight > 24) { return 1; }
        return 0;"""
assert s.count(old)==1, "scrollable probe anchor count != 1"
open(p,'w',encoding='utf-8',newline='\n').write(s.replace(old,new))
PY
  grep -qF "$OLD_SCROLL" "$POS" && { echo "spa scrollable fix did not apply" >&2; exit 10; }
fi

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

# v8 builtins PGO profile. Upstream enables v8_enable_builtins_optimization,
# whose gen/v8/embedded.S needs v8/tools/builtins-pgo/profiles/x64.profile.
# prepare-local-159.sh runs gclient with --nohooks, so that file was never
# downloaded and ninja fails with "x64.profile missing and no known rule".
# Fetch it on demand (through the local proxy if present); if that fails,
# fall back to disabling the optimization instead of dying.
PGO_PROFILE=v8/tools/builtins-pgo/profiles/x64.profile
if [[ ! -s "$PGO_PROFILE" ]] && grep -q '^v8_enable_builtins_optimization = true' "$out/args.gn" 2>/dev/null; then
  if [[ -z "${http_proxy:-}" && -z "${https_proxy:-}" ]]; then
    if (exec 3<>/dev/tcp/127.0.0.1/7890) 2>/dev/null; then
      exec 3>&- 2>/dev/null || true
      export http_proxy=http://127.0.0.1:7890 https_proxy=http://127.0.0.1:7890
    fi
  fi
  v8_ver=$(sed -n 's/^#define V8_MAJOR_VERSION //p;s/^#define V8_MINOR_VERSION //p;s/^#define V8_BUILD_NUMBER //p;s/^#define V8_PATCH_LEVEL //p' v8/include/v8-version.h 2>/dev/null | paste -sd.)
  echo "=== [build-159-now] v8 builtins PGO profile missing; fetching $v8_ver ==="
  if command -v curl >/dev/null 2>&1 && [[ -n "$v8_ver" ]]; then
    curl -sS --max-time 120 -o "$PGO_PROFILE" \
      "https://storage.googleapis.com/chromium-v8-builtins-pgo/by-version/$v8_ver/x64.profile" || true
  fi
  if [[ ! -s "$PGO_PROFILE" ]]; then
    rm -f "$PGO_PROFILE"
    echo "WARNING: could not fetch PGO profile; disabling v8_enable_builtins_optimization" >&2
    sed -i 's/^v8_enable_builtins_optimization = true/v8_enable_builtins_optimization = false/' "$out/args.gn"
  else
    echo "=== [build-159-now] PGO profile fetched ($(wc -c < "$PGO_PROFILE") bytes) ==="
  fi
fi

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
